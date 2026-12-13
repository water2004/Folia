#include "pch.h"
#include "agent/EditResolution.h"

namespace winrt::Folia::chat {
    namespace {
        using namespace folia::ai::agent;

        // Prepare the rest before committing. A range that cannot be reviewed
        // independently (e.g. a newly joined CRLF) must not leave a partial edit.
        EditProposal Remainder(EditProposal const& proposal, std::size_t index, bool keep) {
            if (!proposal.original) throw std::invalid_argument("Missing the reviewed document.");
            auto const& all = proposal.plan.changes;
            auto const& selected = all[index];
            EditProposal next;
            next.title = proposal.title;
            if (keep) {
                next.original = std::make_shared<std::string const>(
                    PreviewDocument(*proposal.original, std::span(&selected, 1)));
            } else {
                next.original = proposal.original;
                next.tab = proposal.tab;
                next.revision = proposal.revision;
                next.creating = proposal.creating;
                next.commit = proposal.commit;
                next.lease = proposal.lease;
            }

            std::vector<DocumentChange> pending;
            pending.reserve(all.size() - 1);
            for (std::size_t i = 0; i < all.size(); ++i) {
                if (i == index) continue;
                auto& change = pending.emplace_back(all[i]);
                if (keep && i > index) {
                    // Preserve the exact occurrence, even when the edit just
                    // inserted another copy of the same text. The planner
                    // recalculates scalar positions from these UTF-8 offsets.
                    auto const newEnd = selected.firstByte + selected.replacement.size();
                    change.firstByte = newEnd + (change.firstByte - selected.lastByte);
                    change.lastByte = newEnd + (change.lastByte - selected.lastByte);
                }
            }
            next.plan = PlanDocumentChanges(*next.original, pending);
            return next;
        }

        // apply() returns no revision. Bind to one only after comparing the
        // committed document with the expected result of the reviewed edit.
        EditProposal Bind(OpenTab const& tab, std::shared_ptr<std::string const> const& expected, std::stop_token stop) {
            if (stop.stop_requested()) throw std::runtime_error("Cancelled");
            if (!tab.read) throw std::runtime_error("Cannot read the edited document.");
            auto current = tab.read(stop);
            if (current.text != *expected)
                throw std::runtime_error("The document changed before the remaining edits could be reviewed.");
            return ProposeTab(tab, current.revision, expected, {});
        }

        std::string Failure() {
            try { throw; }
            catch (std::exception const& error) { return error.what(); }
            catch (hresult_error const& error) { return to_string(error.message()); }
            catch (...) { return "Could not resolve this document edit."; }
        }
    }

    EditResolution ResolveEdit(EditProposal const& proposal, std::size_t change, bool keep, std::stop_token stop) {
        EditResolution result;
        try {
            std::span<const folia::ai::agent::DocumentChange> selected = proposal.plan.changes;
            if (change != std::string::npos) {
                if (change >= selected.size()) throw std::invalid_argument("This change is no longer available.");
                if (selected.size() > 1) result.remaining = Remainder(proposal, change, keep);
                selected = selected.subspan(change, 1);
            }
            if (!keep || selected.empty()) return result;
            if (stop.stop_requested()) throw std::runtime_error("Cancelled");
            if (!proposal.commit) throw std::runtime_error("This document is no longer editable.");
            result.applied = proposal.commit(selected, stop);
        } catch (...) {
            return {proposal, {}, Failure()};
        }

        // Past this point the edit is durable in the editor's history. Never
        // hand out the original callback again, particularly for staged files.
        if (result.remaining) {
            auto& next = *result.remaining;
            try {
                auto bound = Bind(result.applied, next.original, stop);
                bound.plan = std::move(next.plan);
                next = std::move(bound);
            } catch (...) {
                result.error = Failure();
                next.tab = result.applied;
                next.commit = [tab = next.tab, expected = next.original](auto changes, std::stop_token token) {
                    return Bind(tab, expected, token).commit(changes, token);
                };
            }
        }
        return result;
    }
}
