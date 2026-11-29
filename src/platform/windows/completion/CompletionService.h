#pragma once

import std;
import folia.ai.completion;
import folia.ai.model;

namespace folia::platform::completion {
struct CompletionConfig {
    bool enabled = false;
    std::string baseUrl, model;
    ai::ApiProtocol protocol = ai::ApiProtocol::ChatCompletions;
    std::string reasoningEffort;
    folia::completion::Eagerness eagerness = folia::completion::Eagerness::Balanced;
    std::uint32_t contextKB = 7, suggestionCharacters = folia::completion::max_proposal_characters;
    std::optional<folia::completion::PromptSettings> prompt;
    std::string promptError;
    bool explicitPromptCache = false;
    bool fullUrl = false;
    std::optional<std::uint32_t> modelOutputLimit;
    bool explicitThinkingToggle = false;
    ai::CacheDialect cacheDialect = ai::CacheDialect::Custom;
    bool openTabContext = false;
    std::uint32_t referenceDocumentCharacters = folia::completion::default_reference_document_characters;
    bool operator==(CompletionConfig const&) const = default;
};
struct CompletionResult {
    std::u32string text;
    std::string error;
    std::optional<std::uint64_t> inputTokens, outputTokens, cachedInputTokens;
    bool truncated = false;
};
std::string ValidateCompletionConfig(CompletionConfig const&);
class CompletionService {
public:
    using Prepare = std::function<folia::completion::Prompt(CompletionConfig const&, std::stop_token)>;
    using Deliver = std::function<void(CompletionResult)>;
    using Observe = std::function<void(std::u32string_view)>;
    using Transport = std::function<CompletionResult(CompletionConfig const&, folia::completion::Prompt const&,
        std::stop_token, Observe const&)>;
    explicit CompletionService(Transport transport = {});
    ~CompletionService();
    CompletionService(CompletionService const&) = delete;
    CompletionService& operator=(CompletionService const&) = delete;
    void Submit(CompletionConfig, Prepare, Deliver, Observe = {});
    void Cancel();
private:
    struct State;
    std::shared_ptr<State> state_;
};
}
