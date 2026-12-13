#pragma once

import folia.app.text_layout_options;
import folia.ai.agent;

namespace winrt::Folia::chat {
    // One disclosure covers an uninterrupted run of activity between Markdown passages.
    class ChatActivityView : public std::enable_shared_from_this<ChatActivityView> {
    public:
        static std::shared_ptr<ChatActivityView> Create(std::function<void(std::string const&)> openDocument);
        Microsoft::UI::Xaml::Controls::StackPanel Element() const { return root_; }
        void StartStep() { currentReason_.reset(); }
        void Reason(hstring const&);
        void Summary(hstring const&);
        std::size_t StartTool(std::string const&);
        void UpdateTool(std::size_t index, std::string const& description, bool done, bool failed, hstring const& detail,
            std::optional<folia::ai::agent::EditReceipt> const& edit = {});
        void EndTool(std::string const&, bool failed, hstring const&, std::optional<folia::ai::agent::EditReceipt> const&);
        void Status(hstring const& live, hstring const& finished);
        void Complete();
        void SetTextLayout(TextLayoutOptions const&);
    private:
        enum class Kind { Reasoning, Tool, Status };
        struct Item {
            hstring title, finished, detail;
            Kind kind;
            std::string action;
            hstring group;
            std::string link;
            bool hasDiff = false, expanded = false;
            Microsoft::UI::Xaml::Controls::TextBlock caption{nullptr}, body{nullptr};
        };
        hstring Caption() const;
        void Refresh();
        void AppendDetails(Item&);
        void Toggle(std::optional<std::size_t>);
        Microsoft::UI::Xaml::Controls::Button Header(std::optional<std::size_t>, hstring const&, bool);
        Microsoft::UI::Xaml::Controls::StackPanel root_, details_;
        std::vector<Item> items_;
        std::function<void(std::string const&)> openDocument_;
        std::optional<std::size_t> currentReason_, currentTool_;
        Microsoft::UI::Xaml::Controls::TextBlock summary_{nullptr};
        Microsoft::UI::Xaml::Controls::Button summaryButton_{nullptr};
        TextLayoutOptions textLayout_;
        bool expanded_ = false, complete_ = false;
    };
}
