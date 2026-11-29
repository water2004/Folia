#pragma once

import std;
import folia.ai.completion;

namespace winrt::Folia {
class WorkspaceDocuments;

class CompletionWorkspaceContext {
public:
    using Lookup = std::function<void(folia::completion::Context&, std::stop_token)>;
    explicit CompletionWorkspaceContext(std::size_t characterLimit = folia::completion::default_reference_document_characters)
        : characterLimit_(characterLimit) {}
    // Capture editor-owned source on the UI thread, then use the returned lookup on the completion worker.
    Lookup Capture(WorkspaceDocuments const&, std::filesystem::path const& root);
private:
    struct SourceSnapshot;
    struct CachedDocument {
        std::uint64_t revision{};
        std::shared_ptr<SourceSnapshot> source;
    };
    std::size_t characterLimit_;
    std::unordered_map<std::uint64_t, CachedDocument> documents_;
};
}
