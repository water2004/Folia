#include <windows.h>
#include <winrt/base.h>
#include "windows/completion/CompletionService.h"
#include "windows/completion/CompletionHttpTransport.h"
#include "windows/ai/ModelHttpClient.h"

import std;

import folia.ai.providers;

namespace folia::platform::completion {
std::string ValidateCompletionConfig(CompletionConfig const& config) {
    try {
        (void)models::Endpoint(config.baseUrl, config.protocol, models::Route::Model, config.fullUrl);
    }
    catch (std::exception const& error) { return error.what(); }
    catch (winrt::hresult_error const&) { return "Invalid completion base URL."; }
    if (config.model.empty() || config.model.size() > 128 || config.model.find_first_of("\r\n") != std::string::npos)
        return "Choose a completion model (up to 128 bytes, without line breaks).";
    if (!folia::ai::SupportsReasoningOptions(config.protocol, {config.reasoningEffort}))
        return "Reasoning effort is unsupported for the selected protocol.";
    if (config.eagerness < folia::completion::Eagerness::Conservative || config.eagerness > folia::completion::Eagerness::Proactive)
        return "Invalid completion eagerness.";
    if (config.contextKB < 1 || config.contextKB > folia::completion::max_context_bytes / 1000
        || config.suggestionCharacters < 1 || config.suggestionCharacters > folia::completion::max_proposal_characters
        || config.referenceDocumentCharacters < 1
        || config.referenceDocumentCharacters > folia::completion::max_reference_document_characters)
        return "Invalid completion context, suggestion or reference document size.";
    return {};
}
struct CompletionService::State {
    struct Job { CompletionConfig config; Prepare prepare; Deliver deliver; Observe observe; std::stop_source stop; };
    std::mutex mutex;
    std::condition_variable wake;
    std::optional<Job> pending;
    std::stop_source active;
    Transport transport;
    bool closing = false;
};
CompletionService::CompletionService(Transport transport) : state_(std::make_shared<State>()) {
    state_->transport = transport ? std::move(transport) : [](auto const& config, auto const& prompt, auto stop, auto const& observe) {
        return RequestCompletionHttp(config, prompt, stop, {}, std::chrono::seconds(15), observe);
    };
    std::thread([state = state_] {
        while (true) {
            std::optional<State::Job> job;
            {
                std::unique_lock lock(state->mutex);
                state->wake.wait(lock, [&] { return state->closing || state->pending.has_value(); });
                if (state->closing) return;
                job = std::move(state->pending); state->pending.reset(); state->active = job->stop;
            }
            CompletionResult result;
            const auto stop = job->stop.get_token();
            try {
                if (stop.stop_requested()) continue;
                auto prompt = job->prepare(job->config, stop);
                if (stop.stop_requested()) continue;
                result = state->transport(job->config, prompt, stop, job->observe);
            }
            catch (std::exception const& e) { result.error = e.what(); }
            catch (winrt::hresult_error const& error) { result.error = winrt::to_string(error.message()); }
            catch (...) { result.error = "Completion failed"; }
            if (!job->stop.stop_requested()) try { job->deliver(std::move(result)); } catch (...) {}
        }
    }).detach(); // Worker owns state; UI shutdown never joins a network wait.
}
CompletionService::~CompletionService() {
    Cancel();
    { std::lock_guard lock(state_->mutex); state_->closing = true; }
    state_->wake.notify_one();
}
void CompletionService::Cancel() {
    std::stop_source stop;
    { std::lock_guard lock(state_->mutex); state_->pending.reset(); stop = state_->active; }
    stop.request_stop();
}
void CompletionService::Submit(CompletionConfig config, Prepare prepare, Deliver deliver, Observe observe) {
    Cancel();
    { std::lock_guard lock(state_->mutex);
      state_->pending = State::Job{std::move(config), std::move(prepare), std::move(deliver), std::move(observe), {}}; }
    state_->wake.notify_one();
}
}
