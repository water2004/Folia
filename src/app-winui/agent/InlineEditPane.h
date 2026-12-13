#pragma once

namespace winrt::Folia::chat {
    struct ChatMarkdownAppearance;
    struct ChatPalette;

    enum class InlineAction { Send, Stop, Close, Transfer, Keep, Revert, Previous, Next, Compare };

    // The host owns the document, selection and revisions. This pane only
    // presents the supplied Markdown slices. The current index is zero-based.
    class InlineEditPane {
    public:
        InlineEditPane();
        InlineEditPane(InlineEditPane const&) = delete;
        InlineEditPane& operator=(InlineEditPane const&) = delete;

        Microsoft::UI::Xaml::FrameworkElement Element() const;
        void SetAppearance(std::shared_ptr<ChatMarkdownAppearance const>, ChatPalette const&);
        void Display(hstring const& label, std::string const& before, std::string const& after,
            bool reviewing, bool compare, std::size_t index, std::size_t count);
        void SetBusy(bool busy);
        void Report(hstring const& message);
        hstring Prompt() const;
        void Prompt(hstring const& text);
        void Focus();
        std::function<void(InlineAction)> act;

    private:
        struct View;
        std::shared_ptr<View> view_;
    };
}
