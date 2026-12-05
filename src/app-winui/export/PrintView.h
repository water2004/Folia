#pragma once

#include "export/EditorPrintWorker.h"

namespace winrt::Folia
{
    class PrintView : public std::enable_shared_from_this<PrintView>
    {
    public:
        using RefreshSource = std::function<std::shared_ptr<EditorPrintSource const>()>;
        static std::shared_ptr<PrintView> Create(HWND window, std::shared_ptr<EditorPrintSource const> source,
            TextLayoutOptions typography, RefreshSource refresh);
        Microsoft::UI::Xaml::FrameworkElement Element() const { return root_; }
        void Rehost(HWND window, RefreshSource refresh);
        void UpdateSource(std::shared_ptr<EditorPrintSource const> source);
        void EnableRefresh(bool enabled);

    private:
        using Grid = Microsoft::UI::Xaml::Controls::Grid;
        using Canvas = Microsoft::UI::Xaml::Controls::Canvas;
        using Border = Microsoft::UI::Xaml::Controls::Border;
        using Image = Microsoft::UI::Xaml::Controls::Image;
        using Button = Microsoft::UI::Xaml::Controls::Button;
        using ComboBox = Microsoft::UI::Xaml::Controls::ComboBox;
        using NumberBox = Microsoft::UI::Xaml::Controls::NumberBox;
        using TextBlock = Microsoft::UI::Xaml::Controls::TextBlock;
        using TextBox = Microsoft::UI::Xaml::Controls::TextBox;
        using ScrollViewer = Microsoft::UI::Xaml::Controls::ScrollViewer;

        struct Tile { Border paper; Image image; float dpi = 0; };

        PrintView(HWND window, std::shared_ptr<EditorPrintSource const> source,
            TextLayoutOptions typography, RefreshSource refresh);
        void Build();
        void Connect();
        void Resize();
        void UpdateColors();
        void UpdateSettings();
        void InvalidatePreview();
        void UpdateViewport();
        void QueuePreview();
        void RequestVisiblePage();
        void ShowResult(std::uint64_t ticket, PrintWorkResult result);
        void JumpTo(std::size_t page);
        void UpdateActions();
        void Save();
        static fire_and_forget PickDestination(std::weak_ptr<PrintView> view, HWND window, hstring name);

        HWND window_;
        std::shared_ptr<EditorPrintSource const> source_;
        RefreshSource refresh_;
        EditorPrintSettings settings_;
        std::unique_ptr<EditorPrintWorker> worker_;
        Microsoft::UI::Dispatching::DispatcherQueueTimer timer_{nullptr};
        std::uint64_t ticket_ = 0;
        std::size_t estimate_ = 1;
        std::optional<std::size_t> count_;
        std::map<std::size_t, Tile> tiles_;
        std::optional<std::size_t> requestedPage_;
        std::size_t firstVisible_ = 0, lastVisible_ = 0, currentPage_ = 0;
        std::size_t columns_ = 1;
        double pageWidth_ = 0, pageHeight_ = 0;
        float dpi_ = 96;
        bool narrow_ = false, showOptions_ = false, refreshAvailable_ = true;
        bool picking_ = false, saving_ = false, previewFailed_ = false, layingOut_ = false;

        Grid root_, body_, previewPanel_;
        ScrollViewer scroller_, options_;
        Canvas pages_;
        Button save_, cancel_, refreshButton_, optionsButton_, retry_;
        TextBlock documentName_, status_, pageCount_;
        TextBox pageNumber_, title_, subtitle_, author_;
        ComboBox zoom_, arrangement_, paper_, orientation_, paragraphs_, numbering_;
        NumberBox margin_, font_, lineSpacing_, paragraphSpacing_, mathSpacing_, startNumber_;
        Microsoft::UI::Xaml::Controls::ToggleSwitch cover_;
        Microsoft::UI::Xaml::Controls::StackPanel coverFields_;
        Microsoft::UI::Xaml::Controls::StackPanel navigation_;
    };
}
