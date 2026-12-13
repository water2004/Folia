#pragma once

#include "agent/ChatTools.h"

namespace winrt::Folia::chat {
    // The activity label, deduplication key and actual draft use the same name.
    std::string DraftName(std::string title);

    // IDs are one-based, local to a turn and never renumbered. The tool loop
    // invokes these methods serially on a worker thread.
    class TurnDocuments {
        using Json = folia::ai::Json;
        using Link = std::function<std::string(folia::ai::agent::DocumentReference const&)>;
        using StageFile = std::function<OpenTab(StageDocument const&, std::string const&,
            std::span<const folia::ai::agent::DocumentChange>, std::stop_token)>;
    public:
        TurnDocuments(std::vector<OpenTab> tabs, DocumentTools tools, Link link)
            : tabs_(std::move(tabs)), tools_(std::move(tools)), link_(std::move(link)) {}

        std::span<const OpenTab> Tabs() const { return tabs_; }
        bool Proposed(std::size_t id) const { return pending_.contains(id); }
        void Restore(std::function<bool(std::filesystem::path const&)> const& allowed);
        // The workspace passes the final path of its authorized file handle.
        std::optional<std::size_t> Find(std::filesystem::path const& resolvedPath);
        TabSnapshot const& Read(std::size_t id, std::stop_token);
        void Observe(std::size_t id);
        Json Edit(std::size_t id, Json const&, std::stop_token);
        Json EditFile(std::filesystem::path const&, std::string bytes, Json const&, std::stop_token, StageFile);
        Json Create(Json const&, std::stop_token);

    private:
        Json Submit(std::size_t id, EditProposal, std::stop_token);
        Json Receipt(std::size_t id, folia::ai::agent::DocumentEdit const&, bool proposed);
        std::unordered_map<std::size_t, EditProposal> pending_;
        std::unordered_set<std::size_t> blockedTabs_;
        std::unordered_set<std::filesystem::path> blockedPaths_;
        std::vector<OpenTab> tabs_;
        std::size_t indexedTabs_{};
        std::unordered_map<std::filesystem::path, std::size_t> paths_;
        DocumentTools tools_;
        Link link_;
        std::size_t cachedId_{};
        TabSnapshot cached_;
        std::unordered_map<std::size_t, std::uint64_t> observed_;
    };
}
