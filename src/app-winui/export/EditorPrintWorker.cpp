#include "pch.h"

import std;
import folia.pdf;

#include "export/EditorPrintWorker.h"
#include "editor/rendering/EditorSurfaceRenderer.h"
#include "windows/printing/PrintPdf.h"

namespace winrt::Folia
{
    namespace
    {
        void CheckCancelled(std::stop_token stop)
        {
            if (stop.stop_requested()) throw hresult_canceled();
        }

        class StagedPdf
        {
        public:
            explicit StagedPdf(std::filesystem::path destination) : destination_(std::move(destination))
            {
                GUID id{};
                check_hresult(CoCreateGuid(&id));
                wchar_t name[40]{};
                StringFromGUID2(id, name, static_cast<int>(std::size(name)));
                temporary_ = destination_.parent_path() / (std::wstring(L".folia-print-") + name + L".tmp");
            }

            ~StagedPdf()
            {
                std::error_code ignored;
                std::filesystem::remove(temporary_, ignored);
            }

            std::filesystem::path const& Path() const noexcept { return temporary_; }

            void Publish(std::stop_token stop)
            {
                CheckCancelled(stop);
                check_bool(MoveFileExW(temporary_.c_str(), destination_.c_str(),
                    MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH));
            }

        private:
            std::filesystem::path destination_;
            std::filesystem::path temporary_;
        };

        void PreparePage(EditorSurfaceRenderer& renderer, detail::EditorRenderFrame const& frame,
            std::size_t index, std::stop_token stop)
        {
            for (;;)
            {
                CheckCancelled(stop);
                auto before = renderer.PreparedPrintPages();
                if (renderer.PreparePrintPage(frame, index)) return;
                // Media loaders publish their resources independently of the
                // preview thread. Poll only the page currently being prepared.
                if (before == renderer.PreparedPrintPages())
                    std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
        }
    }

    struct EditorPrintWorker::Request
    {
        struct PreviewPage { std::size_t index; float dpi; };
        std::uint64_t ticket;
        std::shared_ptr<EditorPrintSource const> source;
        EditorPrintSettings settings;
        std::variant<PreviewPage, std::filesystem::path> action;
    };

    struct EditorPrintWorker::State
    {
        explicit State(Publish value) : publish(std::move(value)) {}

        Publish publish;
        std::mutex mutex;
        std::condition_variable ready;
        std::optional<Request> pending;
        std::stop_source active;
        bool closed = false;

        void Run()
        {
            struct Apartment
            {
                Apartment() { init_apartment(apartment_type::multi_threaded); }
                ~Apartment() { uninit_apartment(); }
            };
            std::optional<Apartment> apartment;
            std::unique_ptr<EditorSurfaceRenderer> renderer;
            std::shared_ptr<EditorPrintSource const> renderedSource;
            EditorPrintSettings renderedSettings;
            for (;;)
            {
                std::unique_lock lock(mutex);
                ready.wait(lock, [&] { return closed || pending.has_value(); });
                if (closed) return;
                auto request = std::move(*pending);
                pending.reset();
                active = std::stop_source{};
                auto stop = active.get_token();
                lock.unlock();

                auto report = [&](PrintWorkResult result) { publish(request.ticket, std::move(result)); };
                try
                {
                    if (!apartment) apartment.emplace();
                    if (!renderer || renderedSource != request.source || renderedSettings != request.settings)
                    {
                        renderer = std::make_unique<EditorSurfaceRenderer>();
                        renderer->SetTheme(folia::default_theme_profile(folia::Theme::Light));
                        renderer->SetMediaDisplaySettings(request.source->media);
                        renderer->InitializeForPrint(request.settings);
                        renderedSource = request.source;
                        renderedSettings = request.settings;
                    }
                    renderer->SetLayoutPreparationStopToken(stop);
                    detail::EditorRenderFrame frame{request.source->model, {}, {}, request.source->baseDirectory};
                    frame.readOnlyPresentation = true;
                    if (auto preview = std::get_if<Request::PreviewPage>(&request.action))
                    {
                        PreparePage(*renderer, frame, preview->index, stop);
                        auto pages = renderer->PreparedPrintPages();
                        auto index = (std::min)(preview->index, pages - 1);
                        auto page = renderer->RecordPrintPage(frame, index);
                        auto pixels = folia::platform::RasterizePrintPage(renderer->PrintDeviceContext(), page, preview->dpi);
                        CheckCancelled(stop);
                        report(PrintPreviewPage{std::move(pixels), index,
                            renderer->HasMorePrintPages() ? std::nullopt : std::optional{pages},
                            renderer->EstimatedPrintPages()});
                    }
                    else
                    {
                        Export(*renderer, frame, request, stop, report);
                        report(PrintExportSaved{renderer->PreparedPrintPages()});
                    }
                }
                catch (hresult_canceled const&)
                {
                    renderer.reset();
                    report(PrintWorkCancelled{});
                }
                catch (hresult_error const& error)
                {
                    renderer.reset();
                    report(PrintWorkFailed{error.message()});
                }
                catch (std::exception const& error)
                {
                    renderer.reset();
                    report(PrintWorkFailed{to_hstring(error.what())});
                }
            }
        }

        static void Export(EditorSurfaceRenderer& renderer, detail::EditorRenderFrame const& frame,
            Request const& request, std::stop_token stop, auto const& report)
        {
            StagedPdf staged(std::get<std::filesystem::path>(request.action));
            std::ofstream file(staged.Path(), std::ios::binary | std::ios::trunc);
            if (!file) throw std::ios_base::failure("Could not create PDF output");
            auto title = request.settings.cover ? request.settings.title : request.source->name;
            folia::pdf::Writer writer(file, {to_string(title), to_string(request.settings.author)});
            folia::platform::PrintPdf pdf(writer, renderer.PrintDeviceContext());
            auto lastUpdate = std::chrono::steady_clock::now();
            for (std::size_t index = 0;; ++index)
            {
                PreparePage(renderer, frame, index, stop);
                if (index == renderer.PreparedPrintPages()) break;
                auto page = renderer.RecordPrintPage(frame, index);
                pdf.Append(page);
                CheckCancelled(stop);
                auto now = std::chrono::steady_clock::now();
                if (now - lastUpdate >= std::chrono::milliseconds(120))
                {
                    report(PrintExportProgress{index + 1});
                    lastUpdate = now;
                }
            }
            writer.finish();
            file.close();
            if (!file) throw std::ios_base::failure("Could not finish PDF output");
            staged.Publish(stop);
        }
    };

    EditorPrintWorker::EditorPrintWorker(Publish publish) : state_(std::make_shared<State>(std::move(publish)))
    {
        std::thread([state = state_] { state->Run(); }).detach();
    }

    EditorPrintWorker::~EditorPrintWorker()
    {
        std::scoped_lock lock(state_->mutex);
        state_->closed = true;
        state_->pending.reset();
        state_->active.request_stop();
        state_->ready.notify_one();
    }

    void EditorPrintWorker::Submit(Request request)
    {
        std::scoped_lock lock(state_->mutex);
        state_->active.request_stop();
        state_->pending = std::move(request);
        state_->ready.notify_one();
    }

    void EditorPrintWorker::Preview(std::uint64_t ticket, std::shared_ptr<EditorPrintSource const> source,
        EditorPrintSettings settings, std::size_t index, float dpi)
    {
        Submit({ticket, std::move(source), std::move(settings), Request::PreviewPage{index, dpi}});
    }

    void EditorPrintWorker::Export(std::uint64_t ticket, std::shared_ptr<EditorPrintSource const> source,
        EditorPrintSettings settings, std::filesystem::path destination)
    {
        Submit({ticket, std::move(source), std::move(settings), std::move(destination)});
    }

    void EditorPrintWorker::Cancel() noexcept
    {
        std::scoped_lock lock(state_->mutex);
        // A pending export is still consumed and acknowledges cancellation
        // through the ordinary result path.
        if (state_->pending)
        {
            auto ticket = state_->pending->ticket;
            state_->pending.reset();
            state_->publish(ticket, PrintWorkCancelled{});
        }
        state_->active.request_stop();
    }
}
