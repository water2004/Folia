#pragma once

#include "editor/session/EditorSourceLocation.h"

import std;
import folia.ai.agent;
import folia.ai.agent.document_edit;

namespace winrt::Folia::chat {
    struct TabSnapshot {
        std::string text;
        std::vector<std::pair<unsigned, std::string>> outline;
        std::uint64_t revision{};
    };
    struct OpenTab {
        std::string title;
        std::uint64_t documentId{};
        std::function<TabSnapshot(std::stop_token)> read;
        folia::ai::agent::DocumentReference document;
        // Success means the editor committed the batch. A fresh snapshot is
        // obtained separately, only if the model needs to read the tab again.
        std::function<void(std::uint64_t, std::span<const folia::ai::agent::DocumentChange>, std::stop_token)> apply;
        // Live tabs cheaply validate a cached snapshot before paging through
        // it. A read-only source without a revision is an immutable snapshot.
        std::function<std::uint64_t(std::stop_token)> revision;
    };

    // Worker callbacks marshal actual edits to the owning window. An empty
    // path creates a draft. Existing files retain their encoding, including BOM.
    using StageDocument = std::function<OpenTab(std::filesystem::path const& path, std::string const& originalBytes,
        std::string const& title, std::span<const folia::ai::agent::DocumentChange>, std::stop_token)>;
    enum class EditDecision { Apply, Reject, Stage };
    // Every proposal owns its original version. The editor may apply the
    // reviewed batch after the tool invocation and even the turn have ended.
    struct EditProposal {
        struct Lease;
        std::string title;
        OpenTab tab;
        std::uint64_t revision{};
        std::shared_ptr<std::string const> original;
        folia::ai::agent::DocumentEdit plan;
        bool creating{};
        std::function<OpenTab(std::span<const folia::ai::agent::DocumentChange>, std::stop_token)> commit;
        // Copies share one review decision, including across follow-up turns.
        std::shared_ptr<Lease> lease;
    };
    EditProposal ProposeTab(OpenTab const&, std::uint64_t revision, std::shared_ptr<std::string const> original,
        folia::ai::agent::DocumentEdit plan);

    struct DocumentTools {
        StageDocument stageDocument;
        std::function<EditDecision(EditProposal const&, std::stop_token)> submit;
        // A window move revokes edits without interrupting the streamed reply.
        std::stop_source grant;
        // Only proposals still awaiting review in this conversation. Access
        // is checked against the new turn's grant before exposing a draft.
        std::vector<EditProposal> pending;
    };

    struct ReferenceTarget { const folia::ai::agent::DocumentReference& document; EditorSourceLocation location; };
    std::optional<ReferenceTarget> ResolveDocumentLink(std::string_view, std::span<const folia::ai::agent::DocumentReference>);
    using OnReference = std::function<void(folia::ai::agent::DocumentReference const&)>;
    std::vector<std::string> FindWorkspaceMentions(std::filesystem::path const&, std::string const& prefix, std::stop_token);
    std::vector<folia::ai::agent::Tool> MakeTools(
        std::optional<std::vector<OpenTab>>, std::filesystem::path const& folder, OnReference onReference = {},
        DocumentTools edits = {});
}
