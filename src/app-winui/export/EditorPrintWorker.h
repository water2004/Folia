#pragma once

#include "export/EditorPrintSettings.h"
#include "media/MediaDisplaySettings.h"
#include "windows/printing/PrintPage.h"

import folia.core.render_model;

namespace winrt::Folia
{
    struct EditorPrintSource
    {
        folia::RenderModel model;
        std::wstring baseDirectory;
        std::wstring name;
        MediaDisplaySettings media;
        std::uint64_t revision;
    };

    struct PrintPreviewPage
    {
        folia::platform::PrintPagePixels pixels;
        std::size_t index;
        std::optional<std::size_t> count;
        std::size_t estimatedCount;
    };

    struct PrintExportProgress { std::size_t savedPages; };
    struct PrintExportSaved { std::size_t pageCount; };
    struct PrintWorkCancelled {};
    struct PrintWorkFailed { hstring message; };
    using PrintWorkResult = std::variant<PrintPreviewPage, PrintExportProgress, PrintExportSaved,
        PrintWorkCancelled, PrintWorkFailed>;

    // The render model belongs to the request. D2D and its retained layouts
    // stay on a single worker thread across preview navigation and export.
    class EditorPrintWorker
    {
    public:
        using Publish = std::function<void(std::uint64_t, PrintWorkResult)>;
        explicit EditorPrintWorker(Publish publish);
        ~EditorPrintWorker();
        EditorPrintWorker(EditorPrintWorker const&) = delete;
        EditorPrintWorker& operator=(EditorPrintWorker const&) = delete;

        void Preview(std::uint64_t ticket, std::shared_ptr<EditorPrintSource const> source,
            EditorPrintSettings settings, std::size_t index, float dpi);
        void Export(std::uint64_t ticket, std::shared_ptr<EditorPrintSource const> source,
            EditorPrintSettings settings, std::filesystem::path destination);
        void Cancel() noexcept;

    private:
        struct Request;
        struct State;
        void Submit(Request request);
        std::shared_ptr<State> state_;
    };
}
