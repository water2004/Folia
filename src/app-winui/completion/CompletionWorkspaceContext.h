#pragma once
#include "workspace/WorkspaceDocuments.h"

namespace winrt::Folia {
class CompletionWorkspaceContext {
public:
    void Append(folia::completion::Context&, WorkspaceDocuments const&, std::filesystem::path const& root);
private:
    struct Excerpt {
        std::string text;
        std::vector<std::wstring> words;
    };
    struct IndexedDocument {
        std::uint64_t revision{};
        std::vector<Excerpt> excerpts;
    };
    std::unordered_map<std::uint64_t, IndexedDocument> documents_;
};
}
