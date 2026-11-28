#pragma once
#include "windows/completion/CompletionService.h"
#include "editor/session/EditorSession.h"

namespace winrt::Folia {
using folia::platform::completion::CompletionConfig;
using folia::platform::completion::CompletionResult;
using folia::platform::completion::CompletionService;

enum class CompletionState { Idle, Requesting, Ready, Empty, BudgetExhausted, Failed };
class InlineCompletionController : public std::enable_shared_from_this<InlineCompletionController> {
public:
    using Execute = std::function<bool(folia::Command const&)>;
    using References = std::function<void(folia::completion::Context&)>;
    InlineCompletionController(EditorSession&, CompletionConfig,
        Microsoft::UI::Dispatching::DispatcherQueue, Execute, std::function<void()> render,
        std::function<void(CompletionState, std::string const&)> status, CompletionService::Transport transport = {},
        References references = {});
    ~InlineCompletionController();
    void Edited(folia::TextSelection before, folia::Command const&);
    void Validate();
    void Cancel();
    void SetFocused(bool);
    void CompositionChanged(bool);
    bool Accept(bool word);
    bool Active() const { return proposal_.active(); }
    void Decorate(detail::EditorRenderFrame&) const;
private:
    struct RequestState {
        folia::completion::Context original;
        folia::TextPosition anchor;
        bool multiline = false;
        bool offered = false, accepted = false, finished = false;
        std::u32string remainder;
    };
    void Schedule(std::chrono::milliseconds delay = std::chrono::milliseconds(300));
    void Request();
    void Deliver(std::uint64_t, CompletionResult, bool finished);
    std::optional<folia::completion::Context> Snapshot() const;
    bool Present(folia::completion::Context const&, folia::completion::Edit);
    void ContinueAccepted();
    void SetState(CompletionState, std::string const& error = {});
    EditorSession& session_;
    CompletionConfig config_;
    folia::completion::Budget budget_;
    Microsoft::UI::Dispatching::DispatcherQueue queue_;
    Microsoft::UI::Dispatching::DispatcherQueueTimer timer_{nullptr};
    std::unique_ptr<CompletionService> service_;
    Execute execute_;
    std::function<void()> render_;
    std::function<void(CompletionState, std::string const&)> status_;
    References references_;
    CompletionState state_ = CompletionState::Idle;
    folia::completion::Proposal proposal_;
    folia::completion::Cache cache_;
    std::optional<folia::completion::Context> shownContext_;
    std::optional<RequestState> request_;
    folia::TextPosition position_{};
    std::uint64_t content_ = 0, generation_ = 0;
    bool focused_ = false, accepting_ = false, composing_ = false;
    std::chrono::steady_clock::time_point nextRequest_{};
};
}
