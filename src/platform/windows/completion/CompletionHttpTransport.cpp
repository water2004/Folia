#include <winrt/base.h>
#include "windows/completion/CompletionHttpTransport.h"
#include "windows/ai/ModelHttpClient.h"

import std;
import folia.markdown.utf;

import folia.ai.providers;

namespace folia::platform::completion {
CompletionResult RequestCompletionHttp(CompletionConfig const& config, folia::completion::Prompt const& prompt,
    std::stop_token stop, std::wstring key, std::chrono::milliseconds inactivityTimeout, CompletionService::Observe const& observe) {
    using namespace folia::ai;
    if (auto validation = ValidateCompletionConfig(config); !validation.empty()) throw std::runtime_error(validation);
    ModelRequest model; model.model = config.model; model.stream = true;
    // This is the provider's generation budget, including any reasoning.
    model.maxOutputTokens = config.modelOutputLimit.value_or(4096);
    model.reasoning.effort = config.reasoningEffort;
    auto add = [&](MessageRole role, std::string const& text) {
        Message message; message.role = role; message.content.push_back({ContentKind::Text, text}); model.messages.push_back(std::move(message));
    };
    add(MessageRole::System, prompt.instructions);
    for (auto const& [source, response] : prompt.examples) {
        add(MessageRole::User, source); add(MessageRole::Assistant, response);
    }
    const auto protocol = config.protocol;
    model.stablePrefixOnly = config.explicitPromptCache && SupportsCacheBreakpoints(config.cacheDialect, protocol, config.model, true);
    if (model.stablePrefixOnly && !prompt.stable_context.empty()) {
        add(MessageRole::User, prompt.stable_context);
        model.messages.back().content.front().cacheBoundary = true;
        model.messages.back().content.push_back({ContentKind::Text, prompt.cursor_context});
    } else {
        add(MessageRole::User, prompt.stable_context + prompt.cursor_context);
    }
    auto request = BuildRequest(protocol, model, {.explicitThinkingToggle = config.explicitThinkingToggle, .cache = config.cacheDialect});
    models::TextDelta delta;
    if (observe) delta = [&](std::string_view text) { observe(folia::utf8_to_cps(text)); };
    auto result = models::Request(config.baseUrl, protocol, request, std::move(key), stop, delta, inactivityTimeout, config.fullUrl);
    if (stop.stop_requested()) return {};
    CompletionResult output;
    for (auto const& part : result.message.content) if (part.kind == ContentKind::Text) output.text += folia::utf8_to_cps(part.text);
    output.inputTokens = result.usage.inputTokens; output.outputTokens = result.usage.outputTokens;
    output.cachedInputTokens = result.usage.cachedInputTokens;
    output.truncated = result.finish == FinishReason::Truncated;
    return output;
}
}
