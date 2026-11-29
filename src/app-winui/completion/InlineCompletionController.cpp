#include "pch.h"
#include "completion/InlineCompletionController.h"
#include <unicode/ubrk.h>
#include "editor/rendering/layout/EditorContentPreparation.h"
#include "settings/storage/CompletionPromptSettings.h"
import folia.app.completion_syntax;
import folia.markdown.utf;

namespace winrt::Folia {
namespace {
using namespace folia::completion;

std::size_t nextWord(std::u32string_view text) {
    auto wide = ToWide(text);
    UErrorCode error = U_ZERO_ERROR;
    std::unique_ptr<UBreakIterator, decltype(&ubrk_close)> iterator(
        ubrk_open(UBRK_WORD, "", reinterpret_cast<UChar const*>(wide.data()), static_cast<int32_t>(wide.size()), &error), &ubrk_close);
    if (U_FAILURE(error)) return text.size();
    ubrk_first(iterator.get());
    for (auto boundary = ubrk_next(iterator.get()); boundary != UBRK_DONE; boundary = ubrk_next(iterator.get())) {
        auto chars = folia::utf8_to_cps(winrt::to_string(std::wstring_view(wide).substr(0, boundary)));
        if (std::ranges::any_of(chars, [](char32_t c) { return c != U' ' && c != U'\t'; })) return chars.size();
    }
    return text.size();
}
}

InlineCompletionController::InlineCompletionController(EditorSession& session, CompletionConfig config,
    Microsoft::UI::Dispatching::DispatcherQueue queue, Execute execute, std::function<void()> render,
    std::function<void(CompletionState, std::string const&)> status, CompletionService::Transport transport, References references)
    : session_(session), config_(std::move(config)), queue_(queue), execute_(std::move(execute)),
      render_(std::move(render)), status_(std::move(status)), references_(std::move(references)) {
    position_ = session.Selection().active;
    content_ = session.ContentState();
    if (!config_.enabled || !ValidateCompletionConfig(config_).empty()) return;
    try {
        if (config_.promptError.empty()) {
            if (!config_.prompt) config_.prompt = LoadCompletionPromptSettings();
            if (auto error = validate_prompt_settings(*config_.prompt)) config_.promptError = *error;
        }
    } catch (std::exception const& error) { config_.promptError = error.what(); }
    catch (winrt::hresult_error const& error) { config_.promptError = winrt::to_string(error.message()); }
    budget_ = make_budget(config_.contextKB * 1000, config_.outputTokens);
    service_ = std::make_unique<CompletionService>(std::move(transport));
}

InlineCompletionController::~InlineCompletionController() { Cancel(); }

void InlineCompletionController::SetState(CompletionState state, std::string const& error) {
    if (state_ == state && error.empty()) return;
    state_ = state;
    status_(state, error);
}

void InlineCompletionController::Cancel() {
    ++generation_;
    if (timer_) timer_.Stop();
    if (service_) service_->Cancel();
    proposal_.clear();
    shownContext_.reset();
    request_.reset();
    position_ = session_.Selection().active;
    content_ = session_.ContentState();
    SetState(CompletionState::Idle);
}

void InlineCompletionController::SetFocused(bool value) {
    focused_ = value;
    if (!value) Cancel();
}

void InlineCompletionController::CompositionChanged(bool value) {
    composing_ = value;
    Cancel();
    if (!value) Schedule();
}

void InlineCompletionController::Validate() {
    if (accepting_) return;
    auto selection = session_.Selection();
    if (selection.active != position_ || !selection.is_caret() || content_ != session_.ContentState()) Cancel();
}

std::optional<Context> InlineCompletionController::Snapshot() const {
    auto context = session_.CaptureCompletionContext(budget_);
    if (context && eligible(*context)) {
        if (references_) references_(*context);
        return context;
    }
    return {};
}

bool InlineCompletionController::Present(Context const& context, Edit edit) {
    if (!context.line_tail.starts_with(edit.before)) return false;
    if (timer_) timer_.Stop();
    proposal_.set(position_.container_id.v, position_.source_offset, std::move(edit));
    shownContext_ = context;
    SetState(Active() ? CompletionState::Ready : CompletionState::Empty);
    render_();
    return Active();
}

void InlineCompletionController::Edited(folia::TextSelection before, folia::Command const& command) {
    if (accepting_) return;
    if (timer_) timer_.Stop();
    const auto after = session_.Selection();
    const bool typed = command.typed_input && command.kind == folia::CommandKind::InsertText;
    const bool extending = typed && before.is_caret() && after.is_caret()
        && before.active == position_ && before.active.container_id == after.active.container_id
        && before.active.source_offset + command.text.size() == after.active.source_offset;
    position_ = after.active;
    content_ = session_.ContentState();
    if (!focused_ || composing_ || !service_) { Cancel(); return; }

    std::optional<Context> current;
    if (extending && (Active() || request_ || cache_.size())) current = Snapshot();
    if (current && Active() && shownContext_ && proposal_.text().starts_with(command.text)) {
        const auto consumed = prefix_edit(proposal_.edit(), command.text.size());
        if (current->suffix == shownContext_->suffix &&
            current->line_tail == shownContext_->line_tail.substr(consumed.before.size()) &&
            proposal_.consume(before.active.container_id.v, before.active.source_offset, command.text)) {
            shownContext_ = *current;
            if (Active()) return;
            ContinueAccepted();
            return;
        }
    }
    if (current && request_ && !request_->offered && !request_->finished
        && request_->anchor.container_id == after.active.container_id
        && typed_since(request_->original, *current)) {
        Schedule(std::chrono::milliseconds(200));
        return;
    }

    Cancel();
    if (current) {
        if (auto cached = cache_.get(*current)) {
            Present(*current, std::move(*cached));
            return;
        }
    }
    if (typed || command.kind == folia::CommandKind::InsertNewline
        || command.kind == folia::CommandKind::InsertSoftBreak
        || command.kind == folia::CommandKind::DeleteBackward
        || command.kind == folia::CommandKind::DeleteForward) Schedule();
}

void InlineCompletionController::Schedule(std::chrono::milliseconds delay) {
    if (!focused_ || composing_ || !service_ || !session_.Selection().is_caret()) return;
    if (timer_) timer_.Stop();
    timer_ = queue_.CreateTimer();
    timer_.IsRepeating(false);
    const auto backoff = std::chrono::duration_cast<std::chrono::milliseconds>(nextRequest_ - std::chrono::steady_clock::now());
    timer_.Interval((std::max)(delay, backoff));
    timer_.Tick([weak = weak_from_this()](auto const&, auto const&) { if (auto self = weak.lock()) self->Request(); });
    timer_.Start();
}

void InlineCompletionController::Request() {
    auto validated = generation_;
    Validate();
    if (validated != generation_ || !focused_ || composing_ || !service_) return;
    if (!config_.promptError.empty()) { SetState(CompletionState::Failed, config_.promptError); return; }
    auto current = Snapshot();
    if (!current) return;
    if (auto cached = cache_.get(*current)) { Present(*current, std::move(*cached)); return; }

    Prompt prompt;
    try {
        prompt = make_prompt(*current, *config_.prompt, budget_, config_.eagerness);
    } catch (std::exception const& error) { SetState(CompletionState::Failed, error.what()); return; }
    catch (winrt::hresult_error const& error) { SetState(CompletionState::Failed, winrt::to_string(error.message())); return; }
    const auto id = ++generation_;
    request_ = RequestState{*current, position_, prompt.multiline};
    SetState(CompletionState::Requesting);
    auto post = [weak = weak_from_this(), queue = queue_, id](CompletionResult result, bool finished) {
        queue.TryEnqueue([weak, id, result = std::move(result), finished]() mutable {
            if (auto self = weak.lock()) self->Deliver(id, std::move(result), finished);
        });
    };
    const auto cap = (std::min)(budget_.proposal_characters, std::size_t{512});
    const auto multiline = prompt.multiline;
    auto observe = [context = std::move(*current), multiline, budget = budget_, cap, post,
        text = std::u32string{}, parsedThrough = std::size_t{}, published = false](std::u32string_view delta) mutable {
        if (published || text.size() > cap) return;
        text.append(delta.substr(0, cap + 1 - text.size()));
        const auto lineEnd = text.find_last_of(U"\r\n");
        if (lineEnd == text.npos || lineEnd + 1 <= parsedThrough) return;
        parsedThrough = lineEnd + 1;
        auto parts = SplitCompletion(std::u32string_view(text).substr(0, parsedThrough), context, multiline, budget);
        if (parts.boundary && !parts.first.empty() && parts.first.size() <= cap) {
            published = true;
            post(CompletionResult{std::u32string(parts.first)}, false);
        }
    };
    service_->Submit(config_, std::move(prompt),
        [post](CompletionResult result) { post(std::move(result), true); }, std::move(observe));
}

void InlineCompletionController::Deliver(std::uint64_t id, CompletionResult result, bool finished) {
    Validate();
    if (!focused_ || id != generation_ || !request_) return;
    auto& request = *request_;
    request.finished = finished;
    if (!result.error.empty()) {
        nextRequest_ = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        if (!Active()) SetState(CompletionState::Failed, result.error);
        request_.reset();
        return;
    }
    auto proposed = std::u32string_view(result.text);
    if (finished) {
        auto parts = SplitCompletion(proposed, request.original, request.multiline, budget_);
        request.remainder = parts.remaining;
        proposed = parts.first;
        if (request.accepted) { ContinueAccepted(); return; }
    }
    if (request.offered) return;
    auto current = Snapshot();
    if (!current) { Cancel(); return; }
    const auto typed = typed_since(request.original, *current);
    if (!typed || request.anchor.container_id != position_.container_id) { Cancel(); return; }
    const auto consumed = folia::utf8_to_cps(*typed);
    auto edit = make_edit(proposed, request.original, budget_);
    if (edit && !consumed.empty()) {
        if (!edit->after.starts_with(consumed) || !prefix_edit(*edit, consumed.size()).before.empty()) {
            Cancel();
            Schedule();
            return;
        }
        edit->after.erase(0, consumed.size());
    }
    if (!edit || (result.truncated && edit->empty())) {
        if (finished) SetState(result.truncated || proposed.size() > budget_.proposal_characters
            ? CompletionState::BudgetExhausted : CompletionState::Failed);
        return;
    }
    if (!finished && edit->empty()) return;
    request.offered = true;
    cache_.put(*current, *edit);
    Present(*current, std::move(*edit));
}

void InlineCompletionController::ContinueAccepted() {
    proposal_.clear();
    shownContext_.reset();
    if (request_ && request_->offered) {
        auto& request = *request_;
        request.accepted = true;
        if (!request.finished) {
            SetState(CompletionState::Requesting);
            render_();
            return;
        }
        if (!request.remainder.empty()) {
            if (auto current = Snapshot()) {
                auto parts = SplitCompletion(request.remainder, *current, true, budget_);
                auto edit = make_edit(parts.first, *current, budget_);
                if (edit && !edit->empty()) {
                    request.remainder.erase(0, request.remainder.size() - parts.remaining.size());
                    request.accepted = false;
                    cache_.put(*current, *edit);
                    Present(*current, std::move(*edit));
                    return;
                }
            }
        }
    }
    request_.reset();
    SetState(CompletionState::Idle);
    render_();
    Schedule(std::chrono::milliseconds(1));
}

bool InlineCompletionController::Accept(bool word) {
    Validate();
    if (!Active()) return false;
    auto current = Snapshot();
    if (!current || !current->line_tail.starts_with(proposal_.edit().before)) { Cancel(); render_(); return false; }
    const auto text = proposal_.text();
    const auto count = word ? nextWord(text) : text.size();
    auto edit = prefix_edit(proposal_.edit(), count);
    Edit remaining{proposal_.edit().before.substr(edit.before.size()), std::u32string(text.substr(count))};
    const auto at = position_;
    auto command = folia::Command{.kind = folia::CommandKind::Paste, .text = std::move(edit.after),
        .paste_range = folia::TextSpan{at.container_id, {at.source_offset, at.source_offset + edit.before.size()}}};
    accepting_ = true;
    bool accepted = false;
    try { accepted = execute_(command); } catch (...) { accepting_ = false; throw; }
    accepting_ = false;
    position_ = session_.Selection().active;
    content_ = session_.ContentState();
    if (!accepted) { Cancel(); render_(); return false; }
    if (!remaining.empty()) {
        if (auto after = Snapshot(); after && after->line_tail.starts_with(remaining.before)) {
            Present(*after, std::move(remaining));
            return true;
        }
    }
    ContinueAccepted();
    return true;
}

void InlineCompletionController::Decorate(detail::EditorRenderFrame& frame) const {
    if (Active()) frame.completion = detail::EditorCompletionPreview{
        position_, proposal_.text(), generation_ + proposal_.generation(), proposal_.edit().before};
}
}
