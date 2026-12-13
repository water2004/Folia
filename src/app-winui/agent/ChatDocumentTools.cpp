#include "pch.h"
#include "agent/ChatDocumentTools.h"
#include "workspace/WorkspaceFileKind.h"
#include "windows/storage/WorkspaceFileOperations.h"
#include <wil/resource.h>

namespace winrt::Folia::chat {
    using folia::ai::Json;
    using namespace folia::ai::agent;

    namespace {
        DocumentEdit Plan(std::string_view text, Json const& args) {
            auto const& edits = args.at("edits");
            if (!edits.is_array()) throw std::invalid_argument("Provide an array of document edits.");
            std::vector<DocumentReplacement> changes;
            for (auto const& item : edits)
                changes.push_back({item.at("old_text").get<std::string>(), item.at("new_text").get<std::string>()});
            return PlanDocumentEdit(text, changes);
        }

        Json Declined(std::stop_token stop) {
            if (stop.stop_requested()) return {{"error", "Cancelled"}};
            return {{"error", "User rejected this change. Do not submit it again."}, {"status", "rejected"}};
        }
    }

    // The editor can keep copies after tool invocation and across turns.
    // Each replacement binds the original host exactly once, without wrapping
    // a chain of obsolete review callbacks.
    struct EditProposal::Lease {
        decltype(EditProposal::commit) host;
        std::stop_token grant;
        std::stop_source superseded;
        std::atomic_bool used{};

        bool Current() const { return !grant.stop_requested() && !superseded.stop_requested() && !used.load(); }

        OpenTab Commit(std::span<DocumentChange const> changes, std::stop_token stop) {
            std::stop_source operation;
            auto cancel = [&] { operation.request_stop(); };
            std::stop_callback user(stop, cancel);
            std::stop_callback revoked(grant, cancel);
            std::stop_callback stale(superseded.get_token(), cancel);
            if (operation.stop_requested()) throw std::runtime_error("This proposal is no longer active.");
            if (changes.empty()) throw std::invalid_argument("Select a change before applying it.");
            if (used.exchange(true)) throw std::runtime_error("This proposal has already been submitted.");
            try {
                return host(changes, operation.get_token());
            } catch (...) {
                used.store(false);
                throw;
            }
        }
    };

    EditProposal ProposeTab(OpenTab const& tab, std::uint64_t revision, std::shared_ptr<std::string const> original,
        DocumentEdit plan) {
        if (!tab.apply || !original) throw std::invalid_argument("This tab is not editable.");
        EditProposal result{tab.document.path.empty() ? tab.title : tab.document.path, tab, revision,
            std::move(original), std::move(plan)};
        result.commit = [tab, revision](std::span<DocumentChange const> changes, std::stop_token stop) {
            if (stop.stop_requested()) throw std::runtime_error("Cancelled");
            auto applied = tab;
            tab.apply(revision, changes, stop);
            return applied;
        };
        return result;
    }

    std::string DraftName(std::string title) {
        auto name = std::wstring(to_hstring(title));
        if (!folia::platform::ValidWorkspaceEntryName(name))
            throw std::invalid_argument("Choose a valid document name without a directory.");
        if (ClassifyWorkspaceFile(name) != WorkspaceFileKind::Markdown) name += L".md";
        if (!folia::platform::ValidWorkspaceEntryName(name))
            throw std::invalid_argument("Choose a shorter document name.");
        return to_string(hstring(name));
    }

    std::optional<std::size_t> TurnDocuments::Find(std::filesystem::path const& resolvedPath) {
        // Only granted tabs enter this index. Resolve each once on the worker,
        // including tabs appended by edits. Directory scans do no per-tab I/O.
        for (; indexedTabs_ < tabs_.size(); ++indexedTabs_) {
            auto const& name = tabs_[indexedTabs_].document.path;
            if (name.empty()) continue;
            std::filesystem::path path{std::wstring(to_hstring(name))};
            if (!path.is_absolute()) continue;
            paths_.insert_or_assign(path, indexedTabs_ + 1);
            std::error_code error;
            auto canonical = std::filesystem::canonical(path, error);
            if (!error) paths_.try_emplace(std::move(canonical), indexedTabs_ + 1);
        }
        if (auto match = paths_.find(resolvedPath); match != paths_.end()) return match->second;
        return std::nullopt;
    }

    void TurnDocuments::Restore(std::function<bool(std::filesystem::path const&)> const& allowed) {
        auto retained = std::exchange(tools_.pending, {});
        if (!tools_.submit || tools_.grant.stop_requested()) return;
        for (auto& proposal : retained) {
            if (!proposal.original || !proposal.commit || proposal.plan.changes.empty()) continue;
            if (proposal.lease && !proposal.lease->Current()) continue;
            auto const& target = proposal.tab;
            std::size_t id = 0;
            if (target.documentId) {
                // Numeric tool IDs last for one turn only. A saved path alone
                // cannot grant access to the unsaved contents of a tab.
                auto found = std::ranges::find(tabs_, target.documentId, &OpenTab::documentId);
                if (found == tabs_.end() || found->document.tabKey != target.document.tabKey ||
                    found->document.path != target.document.path || !found->read || !found->apply) {
                    // Save As keeps the live document ID while changing the
                    // path. Neither identity may replace the original review.
                    if (found != tabs_.end()) blockedTabs_.insert(static_cast<std::size_t>(found - tabs_.begin()) + 1);
                    if (!target.document.path.empty())
                        blockedPaths_.emplace(std::wstring(to_hstring(target.document.path)));
                    continue;
                }
                id = static_cast<std::size_t>(found - tabs_.begin()) + 1;
            } else {
                if (!proposal.creating) {
                    auto path = std::filesystem::path(std::wstring(to_hstring(target.document.path)));
                    // Do not silently retarget a disk-based review to a newly
                    // opened, potentially dirty tab for the same document.
                    if (auto opened = Find(path)) {
                        blockedTabs_.insert(*opened);
                        blockedPaths_.insert(std::move(path));
                        continue;
                    }
                    if (!allowed(path)) continue;
                }
                if (!tools_.stageDocument) continue;
                tabs_.push_back(target);
                id = tabs_.size();
            }
            pending_.emplace(id, std::move(proposal));
        }
    }

    TabSnapshot const& TurnDocuments::Read(std::size_t id, std::stop_token stop) {
        if (!id || id > tabs_.size()) throw std::runtime_error("Tab unavailable");
        if (stop.stop_requested()) throw std::runtime_error("Cancelled");
        if (auto active = pending_.find(id); active != pending_.end()) {
            auto const& proposal = active->second;
            if (tools_.grant.stop_requested() || (proposal.lease && !proposal.lease->Current()))
                throw std::runtime_error("Document access revoked.");
            if (id != cachedId_) {
                cached_ = {PreviewDocument(*proposal.original, proposal.plan.changes), {}, proposal.revision};
                cachedId_ = id;
            }
            return cached_;
        }
        auto const& tab = tabs_[id - 1];
        if (!tab.read) throw std::runtime_error("Tab unavailable");
        if (id == cachedId_) {
            // An editable source without a version probe must be read again.
            // Only Observe grants edits, so a refresh here cannot authorize
            // applying an old plan against a newly fetched revision.
            if (tab.revision ? tab.revision(stop) == cached_.revision : !tab.apply) return cached_;
        }
        cached_ = tab.read(stop);
        cachedId_ = id;
        return cached_;
    }

    void TurnDocuments::Observe(std::size_t id) {
        if (id == cachedId_) observed_[id] = cached_.revision;
    }

    Json TurnDocuments::Receipt(std::size_t id, DocumentEdit const& edit, bool proposed) {
        auto const& tab = tabs_.at(id - 1);
        // The full proposal was available for review. Store a bounded excerpt
        // for the journal. The harness removes it before contacting the model.
        constexpr std::size_t excerptBytes = 8192;
        auto preview = edit.preview.substr(0, excerptBytes);
        if (preview.size() < edit.preview.size()) {
            while ((static_cast<unsigned char>(edit.preview[preview.size()]) & 0xc0) == 0x80) preview.pop_back();
            preview += "\n…";
        }
        // Publishing a citation is optional after a successful commit. A
        // dispatcher or journal fault must never trigger a second edit.
        Json receipt{{"status", proposed ? "proposed" : "applied"}, {"saved", false}, {"title", tab.title}, {"id", id},
            {"added_lines", edit.addedLines}, {"removed_lines", edit.removedLines}, {"preview", std::move(preview)}};
        if (proposed) {
            if (edit.changes.empty()) receipt["withdrawn"] = true;
            return receipt;
        }
        try {
            receipt["link"] = link_(tab.document) + "#B" + std::to_string(edit.firstByte);
        }
        catch (...) { ::OutputDebugStringW(L"Folia: failed to publish the edited document link.\n"); }
        return receipt;
    }

    Json TurnDocuments::Submit(std::size_t id, EditProposal proposal, std::stop_token stop) {
        if (stop.stop_requested()) return Declined(stop);
        auto lease = proposal.lease = std::make_shared<EditProposal::Lease>();
        lease->host = std::move(proposal.commit);
        lease->grant = tools_.grant.get_token();
        proposal.commit = [lease](auto changes, std::stop_token token) { return lease->Commit(changes, token); };
        auto revoke = wil::scope_exit([lease] { lease->superseded.request_stop(); });
        const auto decision = tools_.submit(proposal, stop);
        // Stage means the review queue has taken ownership. A stop racing
        // with that handoff must not leave the user with an inert proposal.
        if (decision == EditDecision::Reject || tools_.grant.stop_requested() ||
            (decision == EditDecision::Apply && stop.stop_requested())) return Declined(stop);
        if (id && id == cachedId_) {
            cachedId_ = 0;
            cached_ = {};
        }
        observed_.erase(id);
        const bool withdrawn = proposal.plan.changes.empty();
        const bool staged = decision == EditDecision::Stage || withdrawn;
        auto tab = staged ? proposal.tab : proposal.commit(proposal.plan.changes, stop);
        if (!id) {
            tabs_.push_back(std::move(tab));
            id = tabs_.size();
        } else {
            if (auto previous = pending_.find(id); previous != pending_.end()) {
                if (previous->second.lease) previous->second.lease->superseded.request_stop();
                pending_.erase(previous);
            }
            if (!staged) tabs_[id - 1] = std::move(tab);
        }
        auto receipt = Receipt(id, proposal.plan, staged);
        if (withdrawn) {
            if (!proposal.tab.read) {
                // Keep other IDs stable when a draft or staged file vanishes.
                tabs_[id - 1] = {};
                std::erase_if(paths_, [id](auto const& item) { return item.second == id; });
            }
        } else if (staged) {
            observed_[id] = proposal.revision;
            pending_.emplace(id, std::move(proposal));
            revoke.release();
        }
        return receipt;
    }

    Json TurnDocuments::Edit(std::size_t id, Json const& args, std::stop_token stop) {
        if (!tools_.submit || !id || id > tabs_.size()) return {{"error", "This tab is not editable."}};
        if (auto active = pending_.find(id); active != pending_.end()) {
            if (!observed_.contains(id)) return {{"error", "Read or search the pending proposal before editing it."}};
            auto const& prior = active->second;
            auto next = Plan(Read(id, stop).text, args);
            auto combined = ComposeDocumentEdit(*prior.original, prior.plan, next);
            return Submit(id, EditProposal{prior.title, prior.tab, prior.revision, prior.original,
                std::move(combined), prior.creating, prior.lease ? prior.lease->host : prior.commit}, stop);
        }
        if (blockedTabs_.contains(id) ||
            (!blockedPaths_.empty() && blockedPaths_.contains(std::wstring(to_hstring(tabs_[id - 1].document.path)))))
            return {{"error", "A different version of this file is awaiting review."}};
        if (!tabs_[id - 1].apply)
            return {{"error", "This tab is not editable."}};
        auto revision = observed_.find(id);
        if (revision == observed_.end()) return {{"error", "Read or search this tab before editing it."}};
        auto const& snapshot = Read(id, stop);
        if (revision->second != snapshot.revision) {
            observed_.erase(id);
            return {{"error", "The document changed. Read it again before editing."}};
        }
        auto plan = Plan(snapshot.text, args);
        auto original = std::make_shared<std::string const>(std::move(cached_.text));
        cachedId_ = 0;
        cached_ = {};
        return Submit(id, ProposeTab(tabs_[id - 1], revision->second, std::move(original), std::move(plan)), stop);
    }

    Json TurnDocuments::EditFile(std::filesystem::path const& path, std::string bytes, Json const& args,
        std::stop_token stop, StageFile stage) {
        if (!tools_.submit || !tools_.stageDocument || ClassifyWorkspaceFile(path) != WorkspaceFileKind::Markdown)
            return {{"error", "Workspace edits require a Markdown file."}};
        if (blockedPaths_.contains(path)) return {{"error", "A different version of this file is awaiting review."}};
        const bool bom = bytes.starts_with("\xef\xbb\xbf");
        if (bom) bytes.erase(0, 3);
        EditProposal proposal;
        proposal.title = to_string(hstring(path.native()));
        proposal.tab.title = to_string(hstring(path.filename().native()));
        proposal.tab.document.path = proposal.title;
        proposal.original = std::make_shared<std::string const>(std::move(bytes));
        proposal.plan = Plan(*proposal.original, args);
        proposal.commit = [stage = std::move(stage), host = tools_.stageDocument, original = proposal.original, bom]
            (std::span<DocumentChange const> changes, std::stop_token token) {
                if (bom) return stage(host, "\xef\xbb\xbf" + *original, changes, token);
                return stage(host, *original, changes, token);
            };
        return Submit(0, std::move(proposal), stop);
    }

    Json TurnDocuments::Create(Json const& args, std::stop_token stop) {
        if (!tools_.submit || !tools_.stageDocument) return {{"error", "Draft creation is unavailable."}};
        auto name = DraftName(args.at("title").get<std::string>());
        for (auto const& [id, proposal] : pending_)
            if (proposal.creating && proposal.title == name)
                return {{"error", "A draft with this name is awaiting review. Read and edit it using this ID."}, {"id", id}};
        const DocumentReplacement insertion{{}, args.at("content").get<std::string>()};
        EditProposal proposal;
        proposal.creating = true;
        proposal.title = proposal.tab.title = name;
        proposal.original = std::make_shared<std::string const>();
        proposal.plan = PlanDocumentEdit({}, std::span(&insertion, 1));
        proposal.commit = [host = tools_.stageDocument, name](std::span<DocumentChange const> changes, std::stop_token token) {
            return host({}, {}, name, changes, token);
        };
        return Submit(0, std::move(proposal), stop);
    }
}
