#include "pch.h"

import std;

#include "editor/reading/ReadingView.h"
#include "localization/Localization.h"
#include "storage/AssetPaths.h"
#include "ui/ControlHelpers.h"

#include <winrt/Microsoft.UI.Xaml.Automation.h>
#include <winrt/Microsoft.UI.Xaml.Media.Animation.h>
#include <winrt/Microsoft.UI.Xaml.Media.Imaging.h>
#include <winrt/Windows.UI.ViewManagement.h>

namespace winrt::Folia
{
    using namespace Microsoft::UI::Xaml;
    using namespace Microsoft::UI::Xaml::Controls;
    using namespace Microsoft::UI::Xaml::Media;
    using namespace Microsoft::UI::Xaml::Media::Animation;
    using namespace std::chrono_literals;

    namespace
    {
        SolidColorBrush PaperColor(folia::Color color)
        {
            return SolidColorBrush(Windows::UI::Color{255, color.r, color.g, color.b});
        }

        void Accessible(DependencyObject const& object, wchar_t const* key)
        {
            Automation::AutomationProperties::SetName(object, Localize(key));
        }
    }

    struct ReadingView::JobResult
    {
        std::unique_ptr<EditorLayoutPreparation> layout;
        hstring error;
    };

    std::shared_ptr<ReadingView> ReadingView::Create(WorkspaceViewport viewport, Callbacks callbacks)
    {
        auto view = std::shared_ptr<ReadingView>(new ReadingView(std::move(viewport), std::move(callbacks)));
        view->Build();
        view->BindEvents();
        view->BindInput();
        return view;
    }

    ReadingView::ReadingView(WorkspaceViewport viewport, Callbacks callbacks)
        : callbacks_(std::move(callbacks)), anchor_(std::move(viewport)) {}

    ReadingView::~ReadingView()
    {
        stop_.request_stop();
        if (timer_) timer_.Stop();
        animation_.Detach();
        scroll_.Detach();
    }

    void ReadingView::Build()
    {
        Accessible(root_, L"ReadingMode");
        root_.IsTabStop(true);
        surface_.Name(L"ReadingDocumentSurface");
        surface_.Background(SolidColorBrush(Microsoft::UI::Colors::Transparent()));
        scrollbar_.HorizontalAlignment(HorizontalAlignment::Right);
        scrollbar_.Orientation(Orientation::Vertical);
        scrollbar_.IndicatorMode(Primitives::ScrollingIndicatorMode::MouseIndicator);
        scrollbar_.SmallChange(48);
        scrollbar_.IsTabStop(false);
        scrollbar_.Visibility(Visibility::Collapsed);
        root_.Children().Append(surface_);
        root_.Children().Append(scrollbar_);
        veil_.Name(L"ReadingReflowOverlay");

        progress_.Style(ui::ResourceStyle(L"FoliaProgressRingStyle"));
        progress_.Name(L"ReadingLayoutProgress");
        progress_.Width(78);
        progress_.Height(78);
        progress_.HorizontalAlignment(HorizontalAlignment::Center);
        Accessible(progress_, L"ReadingReflowing");

        auto file = AssetPath(std::filesystem::path(L"branding") / L"Folia.png");
        logo_.Name(L"ReadingWaitingLogo");
        logo_.Source(Imaging::BitmapImage(Windows::Foundation::Uri(L"file:///" + hstring(file.generic_wstring()))));
        logo_.Width(54);
        logo_.Height(54);
        logo_.HorizontalAlignment(HorizontalAlignment::Center);
        logo_.VerticalAlignment(VerticalAlignment::Center);
        logo_.IsHitTestVisible(false);
        veil_.Children().Append(logo_);

        status_.TextAlignment(TextAlignment::Center);
        status_.FontSize(12);
        status_.TextTrimming(TextTrimming::CharacterEllipsis);
        status_.MaxWidth(270);
        status_.HorizontalAlignment(HorizontalAlignment::Center);
        retry_.Content(box_value(Localize(L"ReadingRetry")));
        retry_.HorizontalAlignment(HorizontalAlignment::Center);
        retry_.Visibility(Visibility::Collapsed);
        statusPanel_.Spacing(7);
        statusPanel_.HorizontalAlignment(HorizontalAlignment::Center);
        statusPanel_.VerticalAlignment(VerticalAlignment::Center);
        statusPanel_.Children().Append(progress_);
        statusPanel_.Children().Append(status_);
        statusPanel_.Children().Append(retry_);
        veil_.Children().Append(statusPanel_);
        root_.Children().Append(veil_);
        UpdateOverlayContent();
    }

    void ReadingView::BindEvents()
    {
        auto weak = weak_from_this();
        timer_ = root_.DispatcherQueue().CreateTimer();
        timer_.IsRepeating(false);
        timer_.Interval(240ms);
        timer_.Tick([weak](auto const&, auto const&) { if (auto self = weak.lock()) self->Begin(); });
        root_.Loaded([weak](auto const&, auto const&) {
            if (auto self = weak.lock())
            {
                if (auto xamlRoot = self->root_.XamlRoot())
                    self->rootChanged_ = xamlRoot.Changed(auto_revoke, [weak](auto const&, auto const&) {
                        if (auto view = weak.lock()) view->QueueViewportUpdate();
                    });
                self->QueueViewportUpdate();
            }
        });
        root_.SizeChanged([weak](auto const&, auto const&) {
            if (auto self = weak.lock()) self->QueueViewportUpdate();
        });
        retry_.Click([weak](auto const&, auto const&) { if (auto self = weak.lock()) self->Schedule(true); });
    }

    void ReadingView::Update(std::uint64_t sourceRevision, std::wstring_view directory, std::uint64_t themeRevision,
        folia::ThemeProfile const& theme, TextLayoutOptions const& text, MediaDisplaySettings const& media)
    {
        if (desired_.source == sourceRevision && desired_.theme == themeRevision
            && desired_.directory == directory && desired_.text == text && desired_.media == media) return;
        if (desired_.theme != themeRevision)
        {
            theme_ = theme;
            veil_.Background(PaperColor(theme.colors.bg));
            status_.Foreground(PaperColor(theme.colors.muted_fg));
        }
        // Discard the previous document's targets now. A new selection can
        // arrive while layout is pending and must survive snapshot capture.
        if (desired_.source != sourceRevision)
        {
            selection_ = {};
            jump_.reset();
        }
        desired_ = {sourceRevision, themeRevision, std::wstring(directory), text, media};
        Schedule(true);
    }

    WorkspaceViewport ReadingView::Viewport() const
    {
        if (phase_ != Phase::Ready || !renderer_) return anchor_;
        WorkspaceViewport viewport{renderer_->ViewportPosition(), renderer_->ScrollOffset()};
        if (viewport.position)
            if (auto rect = renderer_->CaretBounds(*viewport.position))
                viewport.inset = rect->top;
        return viewport;
    }

    void ReadingView::SetAdjusting(bool value)
    {
        if (std::exchange(adjusting_, value) == value || phase_ != Phase::Settling) return;
        timer_.Stop();
        if (!adjusting_ && root_.IsLoaded()) timer_.Start();
    }

    void ReadingView::QueueViewportUpdate()
    {
        if (viewportUpdatePending_) return;
        // A focus swap rehosts the same visual. Measure once the receiving
        // pane has arranged it, after the temporary detach and size events.
        viewportUpdatePending_ = root_.DispatcherQueue().TryEnqueue([weak = weak_from_this()] {
            if (auto self = weak.lock())
            {
                self->viewportUpdatePending_ = false;
                self->Schedule();
            }
        });
    }

    void ReadingView::Schedule(bool settingsChanged)
    {
        auto xamlRoot = root_.XamlRoot();
        auto width = root_.ActualWidth(), height = root_.ActualHeight();
        bool attached = xamlRoot && root_.IsLoaded() && width >= 2 && height >= 2;
        auto size = attached ? Size{width, height, xamlRoot.RasterizationScale()} : target_;
        if (!settingsChanged && size.width == target_.width && size.scale == target_.scale)
        {
            if (size.height != target_.height)
            {
                target_ = size;
                Render(true);
            }
            // Resume a pending layout once the receiving pane is arranged.
            if (attached && phase_ == Phase::Settling && !adjusting_ && !timer_.IsRunning()) timer_.Start();
            return;
        }
        anchor_ = Viewport();
        target_ = size;
        ++ticket_;
        stop_.request_stop();
        phase_ = Phase::Settling;
        pressed_.reset();
        if (pointer_) surface_.ReleasePointerCaptures();
        pointer_ = 0;
        scroll_.Stop();
        animation_.SetPaused(true);
        UpdateOverlayContent();
        ShowVeil(true);
        timer_.Stop();
        if (attached && !adjusting_) timer_.Start();
    }

    void ReadingView::Begin()
    {
        if (workerActive_ || adjusting_ || !root_.IsLoaded() || phase_ != Phase::Settling) return;
        try
        {
            if (!renderer_)
            {
                renderer_ = std::make_unique<EditorSurfaceRenderer>();
                renderer_->SetParagraphLayout(folia::ParagraphLayout::Optimal);
                renderer_->Initialize(surface_);
                auto weak = weak_from_this();
                auto render = [weak] { if (auto self = weak.lock()) self->Render(); };
                renderer_->SetInvalidateCallback(render);
                scroll_.Attach(*renderer_, scrollbar_, [weak] {
                    if (auto self = weak.lock()) self->animation_.RequestFrame();
                });
                animation_.Attach(*renderer_, scroll_, root_.DispatcherQueue(), std::move(render));
                animation_.SetPaused(true);
            }
            if (applied_.theme != desired_.theme)
            {
                renderer_->SetTheme(theme_);
                scroll_.SetWidth(theme_.layout.scrollbar_width);
            }
            renderer_->SetMediaDisplaySettings(desired_.media);
            renderer_->SetTextLayout(desired_.text);
            renderer_->Resize(surface_, target_.width, target_.height);
            auto context = renderer_->CaptureLayoutPreparationContext();
            if (snapshot_ && applied_ == desired_ && measuredWidth_ == context.surfaceWidth)
            {
                Reveal();
                return;
            }
            if (!snapshot_ || snapshotConfig_.source != desired_.source
                || snapshotConfig_.theme != desired_.theme || snapshotConfig_.directory != desired_.directory)
            {
                snapshot_ = callbacks_.capture();
                snapshotConfig_ = desired_;
            }
            if (!snapshot_ || !context.ready) throw std::runtime_error("Cannot prepare the reading layout");
            phase_ = Phase::Preparing;
            UpdateOverlayContent();
            stop_ = std::stop_source{};
            workerActive_ = true;
            Prepare(weak_from_this(), root_.DispatcherQueue(), ticket_, snapshot_, std::move(context), stop_.get_token());
        }
        catch (hresult_error const& error) { workerActive_ = false; Fail(error.message()); }
        catch (std::exception const& error) { workerActive_ = false; Fail(to_hstring(error.what())); }
    }

    fire_and_forget ReadingView::Prepare(std::weak_ptr<ReadingView> weak,
        Microsoft::UI::Dispatching::DispatcherQueue queue, std::uint64_t ticket,
        std::shared_ptr<const ReadingDocument> source, EditorLayoutPreparationContext context,
        std::stop_token stop)
    {
        co_await resume_background();
        auto result = std::make_shared<JobResult>();
        try
        {
            detail::EditorRenderFrame frame{source->model, {}, {}, source->baseDirectory};
            frame.readOnlyPresentation = true;
            auto lastProgress = std::chrono::steady_clock::now();
            result->layout = EditorSurfaceRenderer::PrepareDocumentLayout(frame, context, stop,
                [&](std::size_t done, std::size_t total) {
                    auto now = std::chrono::steady_clock::now();
                    if (!total || (done != total && now - lastProgress < 35ms)) return;
                    lastProgress = now;
                    double fraction = static_cast<double>(done) / total;
                    queue.TryEnqueue([weak, ticket, fraction] {
                        if (auto self = weak.lock(); self && self->ticket_ == ticket && self->phase_ == Phase::Preparing)
                            ui::SetProgress(self->progress_, fraction);
                    });
                });
        }
        catch (hresult_canceled const&) {}
        catch (hresult_error const& error) { result->error = error.message(); }
        catch (std::exception const& error) { result->error = to_hstring(error.what()); }
        queue.TryEnqueue([weak, ticket, result = std::move(result)] {
            if (auto self = weak.lock()) self->Finish(ticket, *result);
        });
    }

    void ReadingView::Finish(std::uint64_t ticket, JobResult& result)
    {
        workerActive_ = false;
        if (ticket != ticket_)
        {
            // If the debounce already fired while a cancelled job was still
            // yielding, begin the current request now.
            if (!timer_.IsRunning()) Begin();
            return;
        }
        if (!result.layout)
        {
            Fail(result.error);
            return;
        }
        try
        {
            auto width = result.layout->context.surfaceWidth;
            renderer_->AdoptLayoutPreparation(std::move(result.layout));
            applied_ = desired_;
            measuredWidth_ = width;
            if (root_.IsLoaded()) Reveal();
            else
            {
                phase_ = Phase::Settling;
                UpdateOverlayContent();
            }
        }
        catch (hresult_error const& error) { Fail(error.message()); }
        catch (std::exception const& error) { Fail(to_hstring(error.what())); }
    }

    void ReadingView::Reveal()
    {
        phase_ = Phase::Ready;
        animation_.SetPaused(false);
        auto viewport = anchor_;
        auto update = renderer_->UpdateWithXaml();
        renderer_->Resize(surface_, target_.width, target_.height);
        renderer_->SetScrollOffset(viewport.offset);
        Render();
        if (phase_ != Phase::Ready) return;
        if (auto jump = std::exchange(jump_, std::nullopt))
            ScrollTo(jump->first, jump->second);
        else if (viewport.position)
        {
            ScrollTo(*viewport.position, EditorScrollAlignment::Start);
            if (auto rect = renderer_->CaretBounds(*viewport.position))
            {
                renderer_->ScrollBy(rect->top - viewport.inset);
                Render();
            }
        }
        if (phase_ == Phase::Ready)
        {
            UpdateOverlayContent();
            ShowVeil(false);
        }
    }

    void ReadingView::Fail(hstring const& message)
    {
        phase_ = Phase::Failed;
        animation_.SetPaused(true);
        scroll_.Stop();
        ShowVeil(true);
        UpdateOverlayContent(message);
    }

    void ReadingView::UpdateOverlayContent(hstring const& error)
    {
        auto preparing = phase_ == Phase::Preparing;
        auto failed = phase_ == Phase::Failed;
        if (!preparing) ui::SetProgressRingVisible(progress_, false);
        logo_.Visibility(phase_ == Phase::Settling ? Visibility::Visible : Visibility::Collapsed);
        if (preparing)
        {
            ui::SetProgress(progress_, 0.);
            ui::SetProgressRingVisible(progress_, true);
        }
        if (preparing || failed) status_.Text(Localize(failed ? L"ReadingReflowFailed" : L"ReadingReflowing"));
        statusPanel_.Visibility(preparing || failed ? Visibility::Visible : Visibility::Collapsed);
        ToolTipService::SetToolTip(status_, failed && !error.empty() ? box_value(error) : nullptr);
        retry_.Visibility(failed ? Visibility::Visible : Visibility::Collapsed);
    }

    void ReadingView::ShowVeil(bool show)
    {
        if (veilShown_ == show) return;
        veilShown_ = show;
        auto from = veil_.Opacity();
        if (fade_) fade_.Stop();
        veil_.IsHitTestVisible(show);
        auto to = show ? 1.0 : 0.0;
        veil_.Opacity(to);
        if (!Windows::UI::ViewManagement::UISettings().AnimationsEnabled())
        {
            veil_.Visibility(show ? Visibility::Visible : Visibility::Collapsed);
            return;
        }

        veil_.Visibility(Visibility::Visible);
        fade_ = Storyboard();
        DoubleAnimation opacity;
        opacity.From(from);
        opacity.To(to);
        opacity.Duration(DurationHelper::FromTimeSpan(show ? 155ms : 180ms));
        CubicEase ease;
        ease.EasingMode(EasingMode::EaseOut);
        opacity.EasingFunction(ease);
        Storyboard::SetTarget(opacity, veil_);
        Storyboard::SetTargetProperty(opacity, L"Opacity");
        fade_.Children().Append(opacity);
        if (!show)
            fade_.Completed([weak = weak_from_this()](auto const&, auto const&) {
                if (auto self = weak.lock(); self && !self->veilShown_)
                    self->veil_.Visibility(Visibility::Collapsed);
            });
        fade_.Begin();
    }

    void ReadingView::Render(bool resize)
    {
        if (phase_ != Phase::Ready || !root_.IsLoaded()) return;
        try
        {
            if (resize) renderer_->Resize(surface_, target_.width, target_.height);
            animation_.PrepareRender();
            detail::EditorRenderFrame frame{snapshot_->model, selection_, search_, snapshot_->baseDirectory};
            frame.readOnlyPresentation = true;
            renderer_->Render(frame);
            scroll_.Sync();
            animation_.Rendered();
            if (callbacks_.viewportChanged)
            {
                auto viewport = Viewport();
                auto end = renderer_->MaximumScrollOffset();
                callbacks_.viewportChanged(viewport, snapshot_->model, end > 0.f && viewport.offset >= end);
            }
        }
        catch (hresult_error const& error) { Fail(error.message()); }
        catch (std::exception const& error) { Fail(to_hstring(error.what())); }
    }

    void ReadingView::ScrollTo(folia::TextPosition position, EditorScrollAlignment alignment)
    {
        if (phase_ != Phase::Ready)
        {
            jump_ = {position, alignment};
            return;
        }
        auto update = renderer_->UpdateWithXaml();
        renderer_->ScrollToPosition(position, alignment);
        Render();
        if (renderer_->ScrollToPosition(position, alignment)) Render();
    }

    void ReadingView::RevealSelection(folia::TextSelection const& selection)
    {
        selection_ = selection;
        ScrollTo(selection.anchor, EditorScrollAlignment::Start);
    }

    void ReadingView::SetSearchHighlights(std::span<const detail::EditorSearchHighlight> highlights)
    {
        search_.assign(highlights.begin(), highlights.end());
        Render();
    }

    void ReadingView::Focus() { root_.Focus(FocusState::Programmatic); }
}
