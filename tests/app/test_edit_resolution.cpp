#include "pch.h"
#include "agent/EditResolution.h"
#include "agent/EditSession.h"
#include "support/folia_test.hpp"
#include <wil/resource.h>

namespace {
    using namespace boost::ut;
    using namespace winrt::Folia::chat;
    using namespace folia::ai::agent;

    constexpr auto allChanges = std::string::npos;

    struct ReviewDocument {
        TabSnapshot current{"甲🌿\r\n乙\r\n丙", {}, 17};
        int writes{}, reads{};
        bool unavailable{};
        std::vector<DocumentChange> last;

        OpenTab Tab() {
            OpenTab tab{"Notes.md", 42};
            tab.read = [this](std::stop_token) {
                ++reads;
                if (unavailable) throw std::runtime_error("Tab unavailable");
                return current;
            };
            tab.apply = [this](std::uint64_t expected, auto changes, std::stop_token) {
                if (expected != current.revision) throw std::runtime_error("Document changed");
                last.assign(changes.begin(), changes.end());
                current.text = PreviewDocument(current.text, changes);
                current.revision += 7;
                ++writes;
            };
            return tab;
        }

        EditProposal Propose() {
            const std::array edits{
                DocumentReplacement{"甲🌿", "一"},
                DocumentReplacement{"乙", "段落\n丙"},
                DocumentReplacement{"丙", "终"}};
            return ProposeTab(Tab(), current.revision, std::make_shared<std::string const>(current.text),
                PlanDocumentEdit(current.text, edits));
        }
    };

    suite edit_resolution_tests = [] {
        "transferring an inline suggestion adds the exact revision without replacing other files"_test = [] {
            ReviewDocument left, right;
            auto conversation = std::make_shared<EditSession>();
            auto inlineEdit = std::make_shared<EditSession>();
            auto first = left.Propose();
            conversation->Stage(first);
            inlineEdit->Stage(first);
            expect(!conversation->Incorporate(*inlineEdit));
            expect(inlineEdit->Pending() && conversation->Files().size() == 1_u);

            auto second = right.Propose();
            second.tab.documentId = 77;
            auto other = std::make_shared<EditSession>();
            other->Stage(second);
            other->Select(0, 1);
            conversation->SetGenerating(true);
            expect(!conversation->Incorporate(*other));
            conversation->SetGenerating(false);
            expect(conversation->Incorporate(*other));
            expect(!other->Pending() && conversation->Files().size() == 2_u);
            expect(conversation->File() == 1_u && conversation->Change() == 1_u);
            expect(conversation->Files()[1].original == second.original);
            conversation->Step(-1);
            conversation->Step(-1);
            expect(conversation->File() == 0_u && conversation->Change() == 2_u);
            conversation->Step(1);
            expect(conversation->File() == 1_u && conversation->Change() == 0_u);
            second.plan = {};
            conversation->Stage(std::move(second));
            expect(conversation->Files().size() == 1_u && conversation->File() == 0_u);
            expect(left.writes == 0_i && right.writes == 0_i);
        };

        "one review queue commits files in order and leaves conflicts available for rejection"_test = [] {
            // The isolated worker has an MTA context. Await each notification
            // before reading UI-owned state or issuing the next action.
            std::async(std::launch::async, [] {
                winrt::init_apartment(winrt::apartment_type::multi_threaded);
                auto cleanup = wil::scope_exit([] { winrt::uninit_apartment(); });
                ReviewDocument left, right;
                auto session = std::make_shared<EditSession>();
                session->Stage(left.Propose());
                auto conflict = right.Propose();
                conflict.tab.documentId = 77;
                session->Stage(conflict);
                ++right.current.revision;
                auto decide = [&](std::size_t file, std::size_t change, bool keep) {
                    auto done = std::make_shared<std::promise<void>>();
                    auto future = done->get_future();
                    session->changed = [done, weak = std::weak_ptr(session)] {
                        if (auto edit = weak.lock(); edit && !edit->Busy()) done->set_value();
                    };
                    session->Resolve(file, change, keep);
                    if (future.wait_for(std::chrono::seconds(10)) != std::future_status::ready)
                        throw std::runtime_error("Timed out waiting for an edit decision");
                };
                decide(0, 1, true);
                expect(left.writes == 1_i && session->Files()[0].plan.changes.size() == 2_u);
                decide(allChanges, allChanges, true);
                expect(left.writes == 2_i && right.writes == 0_i);
                expect(session->Files().size() == 1_u && !session->Error().empty());
                decide(allChanges, allChanges, false);
                expect(!session->Pending() && session->Error().empty() && right.writes == 0_i);
            }).get();
        };

        "partial review rebases bytes and scalars without matching a new duplicate"_test = [] {
            ReviewDocument doc;
            auto middle = ResolveEdit(doc.Propose(), 1, true, {});
            expect(fatal(middle.error.empty() && middle.remaining.has_value()));
            expect(middle.applied.documentId == 42_u && doc.writes == 1_i && doc.reads == 1_i);
            expect(fatal(doc.last.size() == 1u));
            expect(doc.last.front().start == 4_u && doc.last.front().end == 5_u);
            expect(doc.current.text == "甲🌿\r\n段落\r\n丙\r\n丙");
            auto const& pending = *middle.remaining;
            expect(*pending.original == doc.current.text && pending.revision == 24_u);
            expect(fatal(pending.plan.changes.size() == 2u));
            expect(pending.plan.changes.front().start == 0_u && pending.plan.changes.front().end == 2_u);
            expect(pending.plan.changes.back().firstByte == doc.current.text.rfind("丙"));
            expect(pending.plan.changes.back().start == 11_u && pending.plan.changes.back().end == 12_u);
            expect(PreviewDocument(*pending.original, pending.plan.changes) == "一\r\n段落\r\n丙\r\n终");

            auto first = ResolveEdit(pending, 0, true, {});
            expect(fatal(first.error.empty() && first.remaining.has_value()));
            expect(first.remaining->revision == 31_u && doc.reads == 2_i);
            expect(first.remaining->plan.firstByte == doc.current.text.rfind("丙"));
            expect(first.remaining->plan.changes.front().start == 10_u);
            auto last = ResolveEdit(*first.remaining, 0, true, {});
            expect(last.error.empty() && !last.remaining && last.applied.documentId == 42_u);
            expect(doc.writes == 3_i && doc.reads == 2_i);
            expect(doc.current.text == "一\r\n段落\r\n丙\r\n终");
        };

        "rejecting one staged change keeps the original file callback until the first commit"_test = [] {
            ReviewDocument doc;
            auto proposal = doc.Propose();
            int opens = 0;
            proposal.tab = {};
            proposal.commit = [&](auto changes, std::stop_token stop) {
                ++opens;
                auto tab = doc.Tab();
                tab.apply(17, changes, stop);
                return tab;
            };
            auto rejected = ResolveEdit(proposal, 1, false, {});
            expect(fatal(rejected.error.empty() && rejected.remaining.has_value()));
            expect(rejected.remaining->original == proposal.original);
            expect(rejected.remaining->plan.changes.size() == 2_u);
            expect(rejected.remaining->plan.preview.find("段落") == std::string::npos);
            expect(doc.writes == 0_i && doc.reads == 0_i && opens == 0_i);
            auto accepted = ResolveEdit(*rejected.remaining, 1, true, {});
            expect(fatal(accepted.error.empty() && accepted.remaining.has_value()));
            expect(doc.current.text == "甲🌿\r\n乙\r\n终" && opens == 1_i);
            expect(accepted.remaining->tab.documentId == 42_u && !accepted.remaining->creating);
            auto final = ResolveEdit(*accepted.remaining, allChanges, true, {});
            expect(final.error.empty() && !final.remaining);
            expect(doc.current.text == "一\r\n乙\r\n终" && opens == 1_i && doc.writes == 2_i);
        };

        "whole-file decisions never read back and apply in one transaction"_test = [] {
            ReviewDocument doc;
            auto proposal = doc.Propose();
            auto rejected = ResolveEdit(proposal, allChanges, false, {});
            expect(!rejected.remaining && rejected.error.empty() && !rejected.applied.documentId);
            expect(doc.writes == 0_i && doc.reads == 0_i);
            auto kept = ResolveEdit(proposal, allChanges, true, {});
            expect(!kept.remaining && kept.error.empty() && kept.applied.documentId == 42_u);
            expect(doc.writes == 1_i && doc.reads == 0_i && doc.last.size() == 3_u);
            expect(doc.current.text == "一\r\n段落\r\n丙\r\n终");
        };

        "stale or cancelled decisions retain every original proposal item"_test = [] {
            ReviewDocument doc;
            auto proposal = doc.Propose();
            std::stop_source stopped;
            stopped.request_stop();
            auto cancelled = ResolveEdit(proposal, 0, true, stopped.get_token());
            auto invalid = ResolveEdit(proposal, 3, false, {});
            ++doc.current.revision;
            auto conflict = ResolveEdit(proposal, 1, true, {});
            for (auto result : {&cancelled, &invalid, &conflict}) {
                expect(fatal(result->remaining.has_value()));
                expect(!result->error.empty() && !result->applied.documentId);
                expect(result->remaining->original == proposal.original && result->remaining->revision == 17_u);
                expect(result->remaining->plan.changes.size() == 3_u);
            }
            expect(doc.writes == 0_i && doc.reads == 0_i && doc.current.text == *proposal.original);
        };

        "a post-commit conflict cannot replay an applied item or overwrite user edits"_test = [] {
            ReviewDocument doc;
            auto proposal = doc.Propose();
            auto commit = proposal.commit;
            proposal.commit = [&](auto changes, std::stop_token stop) {
                auto tab = commit(changes, stop);
                doc.current.text += "!";
                ++doc.current.revision;
                return tab;
            };
            auto result = ResolveEdit(proposal, 0, true, {});
            expect(fatal(result.remaining.has_value()));
            expect(!result.error.empty() && result.applied.documentId == 42_u);
            expect(result.remaining->plan.changes.size() == 2_u && *result.remaining->original == "一\r\n乙\r\n丙");
            auto retry = ResolveEdit(*result.remaining, allChanges, true, {});
            expect(!retry.error.empty() && !retry.applied.documentId && retry.remaining.has_value());
            expect(doc.writes == 1_i && doc.current.text == "一\r\n乙\r\n丙!");
        };

        "a transient refresh failure allows only the remaining changes to be retried"_test = [] {
            ReviewDocument doc;
            doc.unavailable = true;
            auto result = ResolveEdit(doc.Propose(), 0, true, {});
            expect(fatal(result.remaining.has_value()));
            expect(!result.error.empty() && result.applied.documentId == 42_u);
            expect(doc.writes == 1_i && result.remaining->plan.changes.size() == 2_u);
            doc.unavailable = false;
            auto retry = ResolveEdit(*result.remaining, allChanges, true, {});
            expect(retry.error.empty() && !retry.remaining && retry.applied.documentId == 42_u);
            expect(doc.writes == 2_i && doc.last.size() == 2_u);
            expect(doc.current.text == "一\r\n段落\r\n丙\r\n终");
        };
    };
}
