#pragma once

namespace winrt::Folia::chat {
    struct ChatPalette;
    struct EditProposal;

    // Recorded tool calls retain their read-only patch viewer.
    Microsoft::UI::Xaml::Controls::ListView MakeChatDiff(hstring const& preview);

    enum class ReviewAction { Reveal, Rewrite, Keep, Revert };

    class ChatEditReview {
    public:
        ChatEditReview();
        ChatEditReview(ChatEditReview const&) = delete;
        ChatEditReview& operator=(ChatEditReview const&) = delete;

        Microsoft::UI::Xaml::FrameworkElement Element() const;
        void SetTheme(ChatPalette const&);
        void SetMaxHeight(double available);
        bool Pending() const;
        void Refresh(std::span<EditProposal const> proposals, std::size_t file, std::size_t change, bool busy);

        // Indices belong to the latest Refresh. A missing change means the
        // whole file, and a missing file means all proposals (std::string::npos).
        std::function<void(ReviewAction, std::size_t file, std::size_t change)> act;

    private:
        struct List;
        std::shared_ptr<List> list_;
    };
}
