#include "pch.h"
#include "agent/ChatTools.h"
#include "storage/RecordId.h"
#include <wil/resource.h>
#include "support/folia_test.hpp"

namespace {
    using namespace boost::ut;
    using namespace winrt::Folia;
    using folia::ai::Json;
    using chat::EditDecision;
    using chat::EditProposal;
    using folia::ai::agent::PreviewDocument;

    bool RefusesCommit(EditProposal const& proposal, std::stop_token stop = {}) {
        try {
            proposal.commit(proposal.plan.changes, stop);
            return false;
        } catch (std::runtime_error const&) {
            return true;
        }
    }

    Json ReplaceText(std::size_t id, std::string before, std::string after) {
        return {{"id", id}, {"edits", Json::array({Json{{"old_text", before}, {"new_text", after}}})}};
    }

    struct DocumentToolSet {
        std::vector<folia::ai::agent::Tool> tools;

        auto FindTool(std::string_view name) const {
            return std::ranges::find_if(tools, [&](auto const& item) { return item.definition.name == name; });
        }

        Json Call(std::string_view name, Json const& arguments, std::stop_token stop = {}) const {
            auto tool = FindTool(name);
            if (tool == tools.end()) throw std::logic_error("Missing test tool " + std::string(name));
            try {
                return tool->invoke(arguments, stop);
            } catch (std::invalid_argument const& error) {
                return {{"error", error.what()}};
            } catch (std::runtime_error const& error) {
                return {{"error", error.what()}};
            }
        }
    };

    suite agent_document_tools_tests = [] {
        "agent review composes each document against its original and commits independently after the turn"_test = [] {
            std::array<chat::TabSnapshot, 2> source{{{"甲 old\n", {}, 10}, {"other", {}, 21}}};
            std::vector<EditProposal> proposals;
            int commits = 0;
            {
                std::vector<chat::OpenTab> tabs;
                for (std::size_t i = 0; i < source.size(); ++i) {
                    chat::OpenTab tab{std::to_string(i) + ".md", i + 40, [&, i](auto) { return source[i]; }};
                    tab.apply = [&, i](std::uint64_t revision, auto changes, auto) {
                        if (source[i].revision != revision) throw std::runtime_error("Changed since review");
                        source[i].text = PreviewDocument(source[i].text, changes);
                        ++source[i].revision;
                        ++commits;
                    };
                    tabs.push_back(std::move(tab));
                }
                chat::DocumentTools edits;
                edits.submit = [&](EditProposal const& proposal, auto) {
                    proposals.push_back(proposal);
                    return EditDecision::Stage;
                };
                DocumentToolSet tools{chat::MakeTools(std::move(tabs), {}, {}, edits)};
                tools.Call("read_open_tab", {{"id", 1}});
                auto first = tools.Call("edit_open_tab", ReplaceText(1, "old", "intermediate"));
                expect(first.at("status") == "proposed" && !first.contains("link"));
                tools.Call("read_open_tab", {{"id", 2}});
                expect(tools.Call("edit_open_tab", ReplaceText(2, "other", "updated")).at("status") == "proposed");
                auto text = tools.Call("read_open_tab", {{"id", 1}});
                expect(text.at("text") == "甲 intermediate\n" && text.at("proposed") == true);
                auto second = tools.Call("edit_open_tab", ReplaceText(1, "intermediate", "final"));
                expect(second.at("id") == 1 && second.at("status") == "proposed");
                auto match = tools.Call("search_open_tab", {{"id", 1}, {"query", "final"}}).at("matches").front();
                expect(match.at("offset") == 4 && !match.contains("link"));
                expect(commits == 0_i && source[0].text == "甲 old\n" && source[1].text == "other");
            }
            if (!expect(proposals.size() == 3_u)) return;
            auto const& latest = proposals.back();
            expect(latest.original == proposals.front().original && *latest.original == "甲 old\n");
            expect(latest.tab.documentId == 40_u && latest.revision == 10_u && !latest.creating);
            expect(RefusesCommit(proposals.front()));
            auto committed = latest.commit(latest.plan.changes, {});
            expect(committed.documentId == 40_u && source[0].text == "甲 final\n");
            expect(RefusesCommit(latest));
            ++source[1].revision;
            expect(RefusesCommit(proposals[1]));
            expect(commits == 1_i && source[1].text == "other");
        };

        "agent follow up turns remap authorized tab IDs and revise the original proposal after rereading"_test = [] {
            chat::TabSnapshot source{"original", {}, 7};
            chat::OpenTab tab{"Notes.md", 41, [&](auto) { return source; }, {"notes-key"}};
            tab.apply = [&](std::uint64_t revision, auto changes, auto) {
                if (source.revision != revision) throw std::runtime_error("Document changed");
                source.text = PreviewDocument(source.text, changes);
                ++source.revision;
            };
            chat::DocumentTools edits;
            std::vector<EditProposal> proposals;
            edits.submit = [&](EditProposal const& proposal, auto) {
                proposals.push_back(proposal);
                return EditDecision::Stage;
            };
            {
                DocumentToolSet first{chat::MakeTools(std::vector{tab}, {}, {}, edits)};
                first.Call("read_open_tab", {{"id", 1}});
                first.Call("edit_open_tab", ReplaceText(1, "original", "interim"));
            }
            if (!expect(proposals.size() == 1_u)) return;
            edits.pending = proposals;
            chat::OpenTab other{"Notes.md", 42, [](auto) { return chat::TabSnapshot{"other"}; }, {"other-key"}};
            {
                DocumentToolSet denied{chat::MakeTools(std::vector{other}, {}, {}, edits)};
                auto listing = denied.Call("list_open_tabs", Json::object()).at("tabs");
                expect(listing.size() == 1_u && !listing.front().contains("proposed"));
                expect(denied.Call("read_open_tab", {{"id", 1}}).at("text") == "other");
            }
            {
                auto renamed = tab;
                renamed.document.path = "renamed.md";
                DocumentToolSet changed{chat::MakeTools(std::vector{renamed}, {}, {}, edits)};
                expect(changed.Call("read_open_tab", {{"id", 1}}).at("text") == "original");
                expect(changed.Call("edit_open_tab", ReplaceText(1, "original", "overwrite")).contains("error"));
            }
            {
                DocumentToolSet next{chat::MakeTools(std::vector{other, tab}, {}, {}, edits)};
                expect(next.Call("edit_open_tab", ReplaceText(2, "interim", "final")).contains("error"));
                auto read = next.Call("read_open_tab", {{"id", 2}});
                expect(read.at("text") == "interim" && read.at("proposed") == true);
                auto revised = next.Call("edit_open_tab", ReplaceText(2, "interim", "final"));
                expect(revised.at("status") == "proposed" && revised.at("id") == 2);
            }
            if (!expect(proposals.size() == 2_u)) return;
            auto const& latest = proposals.back();
            expect(latest.original == proposals.front().original && latest.revision == 7_u);
            expect(RefusesCommit(proposals.front()) && source.text == "original");
            latest.commit(latest.plan.changes, {});
            expect(source.text == "final" && source.revision == 8_u);
        };

        "agent staged drafts can be refined withdrawn and revoked without creating tabs"_test = [] {
            chat::DocumentTools edits;
            std::vector<EditProposal> proposals;
            int opened = 0;
            edits.submit = [&](EditProposal const& proposal, auto) {
                proposals.push_back(proposal);
                return EditDecision::Stage;
            };
            edits.stageDocument = [&](auto const& path, auto const& bytes, auto const& title, auto changes, auto) {
                ++opened;
                expect(path.empty() && bytes.empty() && title == "Two.md");
                expect(PreviewDocument(bytes, changes) == "ready");
                return chat::OpenTab{title, 99};
            };
            {
                DocumentToolSet tools{chat::MakeTools(std::nullopt, {}, {}, edits)};
                auto first = tools.Call("create_document", {{"title", "One"}, {"content", "temporary"}});
                expect(first.at("id") == 1 && first.at("status") == "proposed" && !first.contains("link"));
                tools.Call("create_document", {{"title", "Two"}, {"content", "initial"}});
                auto undone = tools.Call("edit_open_tab", ReplaceText(1, "temporary", ""));
                expect(undone.at("withdrawn") == true && proposals.back().plan.changes.empty());
                auto listing = tools.Call("list_open_tabs", Json::object()).at("tabs");
                expect(listing.size() == 1_u && listing.front().at("id") == 2 && listing.front().at("proposed") == true);
                expect(tools.Call("read_open_tab", {{"id", 1}}).contains("error"));
                expect(tools.Call("read_open_tab", {{"id", 2}}).at("text") == "initial");
            }
            if (!expect(proposals.size() == 3_u)) return;
            edits.pending = {proposals[1]};
            {
                DocumentToolSet next{chat::MakeTools(std::nullopt, {}, {}, edits)};
                auto duplicate = next.Call("create_document", {{"title", "Two.md"}, {"content", "duplicate"}});
                expect(duplicate.contains("error") && duplicate.at("id") == 1);
                expect(next.Call("read_open_tab", {{"id", 1}}).at("text") == "initial");
                next.Call("edit_open_tab", ReplaceText(1, "initial", "ready"));
                next.Call("create_document", {{"title", "Three"}, {"content", "not permitted"}});
            }
            if (!expect(proposals.size() == 5_u)) return;
            expect(opened == 0_i && RefusesCommit(proposals[0]) && RefusesCommit(proposals[1]));
            auto const& ready = proposals[3];
            expect(ready.creating && ready.title == "Two.md" && ready.original->empty());
            std::stop_source cancel;
            cancel.request_stop();
            expect(RefusesCommit(ready, cancel.get_token()));
            auto result = ready.commit(ready.plan.changes, {});
            expect(result.documentId == 99_u && RefusesCommit(ready));
            edits.grant.request_stop();
            expect(RefusesCommit(proposals.back()) && opened == 1_i);
        };

        "agent workspace review preserves BOM and reads proposed contents until a delayed verified commit"_test = [] {
            auto folder = std::filesystem::temp_directory_path() / ("folia-review-" + records::NewId());
            std::filesystem::create_directory(folder);
            auto file = folder / "review.md";
            auto cleanup = wil::scope_exit([&] { DeleteFileW(file.c_str()); RemoveDirectoryW(folder.c_str()); });
            const std::string original = "\xef\xbb\xbf" "甲 old\r\n";
            std::ofstream(file, std::ios::binary) << original;
            auto propose = [&] {
                chat::DocumentTools edits;
                EditProposal latest;
                edits.submit = [&](EditProposal const& proposal, auto) {
                    latest = proposal;
                    return EditDecision::Stage;
                };
                edits.stageDocument = [&](auto const& path, auto const& bytes, auto const&, auto changes, auto) {
                    expect(std::filesystem::equivalent(path, file) && bytes == original);
                    expect(PreviewDocument(std::string_view(bytes).substr(3), changes) == "甲 final\r\n");
                    return chat::OpenTab{"review.md", 70};
                };
                DocumentToolSet tools{chat::MakeTools(std::nullopt, folder, {}, edits)};
                tools.Call("read_workspace_file", {{"path", "review.md"}});
                auto batch = ReplaceText(1, "old", "proposed");
                batch.erase("id");
                batch["path"] = "review.md";
                auto receipt = tools.Call("edit_workspace_file", batch);
                expect(receipt.at("status") == "proposed" && receipt.at("id") == 1);
                edits.pending = {latest};
                DocumentToolSet denied{chat::MakeTools(std::nullopt, {}, {}, edits)};
                expect(denied.Call("list_open_tabs", Json::object()).at("tabs").empty());
                chat::OpenTab opened{"review.md", 99, [](auto) { return chat::TabSnapshot{"unsaved"}; }, latest.tab.document};
                opened.apply = [](auto, auto, auto) { throw std::logic_error("Replaced a pending disk proposal"); };
                DocumentToolSet conflict{chat::MakeTools(std::vector{opened}, {}, {}, edits)};
                expect(conflict.Call("read_open_tab", {{"id", 1}}).at("text") == "unsaved");
                expect(conflict.Call("edit_open_tab", ReplaceText(1, "unsaved", "overwrite")).contains("error"));
                DocumentToolSet next{chat::MakeTools(std::nullopt, folder, {}, edits)};
                auto read = next.Call("read_workspace_file", {{"path", "review.md"}});
                expect(read.at("text") == "甲 proposed\r\n" && read.at("proposed") == true);
                expect(!read.contains("link") && next.Call("link_workspace_file", {{"path", "review.md"}}).contains("error"));
                auto matches = next.Call("search_workspace", {{"query", "proposed"}}).at("matches");
                expect(matches.size() == 1_u && matches.front().at("proposed") == true && !matches.front().contains("link"));
                auto net = next.Call("edit_open_tab", ReplaceText(1, "proposed", "final"));
                expect(net.at("status") == "proposed" && *latest.original == "甲 old\r\n");
                expect(next.Call("read_workspace_file", {{"path", "review.md"}}).at("text") == "甲 final\r\n");
                expect(latest.tab.document.path == latest.title && !latest.creating);
                return latest;
            };
            auto approved = propose();
            auto result = approved.commit(approved.plan.changes, {});
            expect(result.documentId == 70_u);
            auto stale = propose();
            std::ofstream(file, std::ios::binary | std::ios::trunc) << "external change";
            expect(RefusesCommit(stale));
        };

        "agent edit tools require a content read and apply a whole batch to the reviewed tab revision"_test = [] {
            chat::TabSnapshot current{"甲🌿 alpha\r\nbeta", {}, 17};
            int reviews = 0, commits = 0;
            chat::OpenTab tab{"Notes.md", 42, [&](std::stop_token) { return current; }, {"notes-key"}};
            tab.apply = [&](std::uint64_t revision, auto changes, std::stop_token) {
                expect(revision == 17_u);
                if (expect(changes.size() == 2_u)) {
                    expect(changes[0].start == 3_u && changes[0].end == 8_u && changes[0].replacement == "A");
                    expect(changes[1].start == 10_u && changes[1].end == 14_u && changes[1].replacement == "B");
                }
                ++commits;
                current = {"甲🌿 A\r\nB", {}, 18};
            };
            DocumentToolSet readOnly{chat::MakeTools(std::vector{tab}, {})};
            for (auto name : {"edit_open_tab", "edit_workspace_file", "create_document"})
                expect(readOnly.FindTool(name) == readOnly.tools.end());

            chat::DocumentTools edits;
            edits.submit = [&](EditProposal const& proposal, std::stop_token) {
                auto const& plan = proposal.plan;
                expect(proposal.title == tab.title && !proposal.creating);
                expect(plan.changes.size() == 2_u && plan.preview.contains("alpha") && plan.preview.contains("beta"));
                ++reviews;
                return EditDecision::Apply;
            };
            std::vector<folia::ai::agent::DocumentReference> docs;
            DocumentToolSet granted{chat::MakeTools(std::vector{tab}, {}, [&](auto const& ref) { docs.push_back(ref); }, edits)};
            const Json batch = Json::parse(R"({"id":1,"edits":[{"old_text":"alpha","new_text":"A"},{"old_text":"beta","new_text":"B"}]})");
            auto listing = granted.Call("list_open_tabs", Json::object());
            expect(listing.at("tabs").size() == 1_u);
            expect(granted.Call("edit_open_tab", batch).contains("error"));
            expect(granted.Call("search_open_tab", {{"id", 1}, {"query", "alpha"}}).at("matches").size() == 1_u);
            auto invalid = batch;
            invalid["edits"][1]["old_text"] = "missing";
            expect(granted.Call("edit_open_tab", invalid).contains("error"));
            expect(reviews == 0_i && commits == 0_i);
            auto receipt = granted.Call("edit_open_tab", batch);
            expect(reviews == 1_i && commits == 1_i);
            expect(receipt.at("status") == "applied" && receipt.at("saved") == false);
            expect(receipt.at("added_lines") == 2 && receipt.at("removed_lines") == 2);
            auto target = chat::ResolveDocumentLink(receipt.at("link").get<std::string>(), docs);
            expect(target.has_value() && target->document.tabKey == "notes-key");
            if (target) expect(target->location.kind == EditorSourceLocation::Kind::Utf8Byte && target->location.value == 8_u);
            expect(granted.Call("read_open_tab", {{"id", 1}}).at("text") == current.text);
            expect(granted.Call("search_open_tab", {{"id", 1}, {"query", "beta"}}).at("matches").empty());
        };

        "agent commits do not request another snapshot until a follow-up read"_test = [] {
            chat::TabSnapshot current{"first", {}, 7};
            int reads = 0;
            chat::OpenTab tab{"Notes.md", 42, [&](std::stop_token) { ++reads; return current; }, {"notes-key"}};
            tab.revision = [&](std::stop_token) { return current.revision; };
            tab.apply = [&](std::uint64_t revision, auto changes, std::stop_token) {
                expect(revision == current.revision);
                current.text = changes.front().replacement;
                ++current.revision;
            };
            chat::DocumentTools edits;
            edits.submit = [](EditProposal const&, std::stop_token) { return EditDecision::Apply; };
            std::vector<folia::ai::agent::DocumentReference> docs;
            DocumentToolSet granted{chat::MakeTools(std::vector{tab}, {}, [&](auto const& ref) { docs.push_back(ref); }, edits)};
            expect(granted.Call("read_open_tab", {{"id", 1}}).at("text") == "first");
            auto first = Json::parse(R"({"id":1,"edits":[{"old_text":"first","new_text":"second"}]})");
            auto next = Json::parse(R"({"id":1,"edits":[{"old_text":"second","new_text":"third"}]})");
            auto receipt = granted.Call("edit_open_tab", first);
            expect(receipt.at("status") == "applied");
            auto target = chat::ResolveDocumentLink(receipt.at("link").get<std::string>(), docs);
            expect(target.has_value() && target->location.kind == EditorSourceLocation::Kind::Utf8Byte && target->location.value == 0_u);
            expect(reads == 1_i);
            expect(granted.Call("read_open_tab", {{"id", 1}}).at("text") == "second");
            expect(granted.Call("edit_open_tab", next).at("status") == "applied");
            expect(reads == 2_i && current.text == "third");
        };

        "agent live tab snapshots refresh before review without granting unseen revisions"_test = [] {
            for (bool probe : {true, false}) {
                chat::TabSnapshot current{"old", {}, 7};
                int reviews = 0, commits = 0;
                chat::OpenTab tab{"Notes.md", 42, [&](std::stop_token) { return current; }, {"notes-key"}};
                if (probe) tab.revision = [&](std::stop_token) { return current.revision; };
                tab.apply = [&](std::uint64_t revision, auto, std::stop_token) {
                    expect(revision == 9_u);
                    ++commits;
                };
                chat::DocumentTools edits;
                edits.submit = [&](EditProposal const& proposal, std::stop_token) {
                    ++reviews;
                    expect(proposal.plan.preview.contains("Latest"));
                    return EditDecision::Apply;
                };
                DocumentToolSet granted{chat::MakeTools(std::vector{tab}, {}, {}, edits)};
                const auto change = Json::parse(R"({"id":1,"edits":[{"old_text":"old","new_text":"new"}]})");
                expect(granted.Call("read_open_tab", {{"id", 1}}).at("text") == "old");
                current = {"# Changed\nold", {{1, "Changed"}}, 8};
                expect(granted.Call("edit_open_tab", change).contains("error"));
                expect(granted.Call("outline_open_tab", {{"id", 1}}).at("headings").front().at("heading") == "Changed");
                expect(granted.Call("edit_open_tab", change).contains("error"));
                expect(reviews == 0_i && commits == 0_i);
                current = {"# Latest\nold", {{1, "Latest"}}, 9};
                auto hits = granted.Call("search_open_tab", {{"id", 1}, {"query", "Latest"}});
                expect(hits.at("matches").size() == 1_u);
                expect(granted.Call("read_open_tab", {{"id", 1}}).at("text") == current.text);
                expect(granted.Call("edit_open_tab", change).at("status") == "applied");
                expect(reviews == 1_i && commits == 1_i);
            }
        };

        "agent search pages and lookahead preserve UTF-8 across physical read boundaries"_test = [] {
            // A character straddles each of the I/O chunk, snippet lookahead
            // and search page boundaries. A follow-up read can use next_offset.
            constexpr std::size_t chunk = 64 * 1024, page = 8 * 1024 * 1024;
            int snapshots = 0;
            chat::OpenTab tab{"Notes.md", 42, [&](std::stop_token) {
                ++snapshots;
                std::string text(chunk - 1, 'a');
                text += "🌿needle";
                text.resize(chunk + 6 + 95, 'b');
                text += "🌿";
                text.resize(page - 2, 'c');
                text += "🌿needle";
                return chat::TabSnapshot{std::move(text), {}, 7};
            }, {"notes-key"}};
            tab.revision = [](std::stop_token) { return std::uint64_t{7}; };
            DocumentToolSet granted{chat::MakeTools(std::vector{tab}, {})};
            auto first = granted.Call("search_open_tab", {{"id", 1}, {"query", "needle"}});
            expect(first.at("matches").size() == 1_u);
            expect(first.at("matches").front().at("offset") == chunk + 3);
            auto next = first.at("next_offset");
            expect(next == page - 2);
            expect(granted.Call("read_open_tab", {{"id", 1}, {"offset", next}}).at("text") == "🌿needle");
            auto last = granted.Call("search_open_tab", {{"id", 1}, {"query", "needle"}, {"offset", next}});
            expect(last.at("matches").size() == 1_u && last.at("next_offset").is_null());
            expect(last.at("matches").front().at("offset") == page + 2);
            expect(snapshots == 1_i);
        };

        "agent file search skips malformed UTF-8 without publishing snippets or citations"_test = [] {
            auto folder = std::filesystem::temp_directory_path() / ("folia-agent-invalid-" + records::NewId());
            std::filesystem::create_directory(folder);
            auto file = folder / "bad.md";
            auto cleanup = wil::scope_exit([&] { DeleteFileW(file.c_str()); RemoveDirectoryW(folder.c_str()); });
            std::ofstream(file, std::ios::binary) << "needle \xf0\x9f";
            unsigned references = 0;
            DocumentToolSet granted{chat::MakeTools(std::nullopt, folder, [&](auto const&) { ++references; })};
            expect(granted.Call("read_workspace_file", {{"path", "bad.md"}}).contains("error"));
            expect(granted.Call("search_workspace_file", {{"path", "bad.md"}, {"query", "needle"}}).contains("error"));
            auto all = granted.Call("search_workspace", {{"query", "needle"}});
            expect(all.at("matches").empty() && all.at("skipped") == 1);
            expect(references == 0_u);
        };

        "agent rejection cancellation and concurrent typing cannot commit a reviewed change"_test = [] {
            enum class DuringReview { Reject, Stop, Type };
            for (auto action : {DuringReview::Reject, DuringReview::Stop, DuringReview::Type}) {
                chat::TabSnapshot current{"before", {}, 7};
                std::stop_source stop;
                int reviews = 0, commits = 0;
                chat::OpenTab tab{"Notes.md", 42, [&](std::stop_token) { return current; }, {"notes-key"}};
                tab.apply = [&](std::uint64_t revision, auto, std::stop_token) {
                    if (revision != current.revision) throw std::runtime_error("The document changed");
                    ++commits;
                    current = {"after", {}, 8};
                };
                chat::DocumentTools edits;
                edits.submit = [&](EditProposal const&, std::stop_token) {
                    ++reviews;
                    if (action == DuringReview::Stop) stop.request_stop();
                    if (action == DuringReview::Type) current = {"user typed", {}, 8};
                    return action == DuringReview::Reject ? EditDecision::Reject : EditDecision::Apply;
                };
                DocumentToolSet granted{chat::MakeTools(std::vector{tab}, {}, {}, edits)};
                expect(granted.Call("read_open_tab", {{"id", 1}}).at("text") == "before");
                auto receipt = granted.Call("edit_open_tab",
                    Json::parse(R"({"id":1,"edits":[{"old_text":"before","new_text":"after"}]})"), stop.get_token());
                expect(receipt.contains("error"));
                if (action == DuringReview::Reject) expect(receipt.at("status") == "rejected");
                expect(reviews == 1_i && commits == 0_i);
                if (action == DuringReview::Type)
                    expect(granted.Call("read_open_tab", {{"id", 1}}).at("text") == "user typed");
            }
        };

        "agent workspace edits stage only reviewed Markdown and follow its unsaved tab"_test = [] {
            auto folder = std::filesystem::temp_directory_path() / ("folia-agent-edit-" + records::NewId());
            std::filesystem::create_directory(folder);
            auto file = folder / "notes.md";
            auto cleanup = wil::scope_exit([&] { DeleteFileW(file.c_str()); RemoveDirectoryW(folder.c_str()); });
            const std::string original = "\xef\xbb\xbf" "甲 old\r\n";
            std::ofstream(file, std::ios::binary) << original;
            int stages = 0, reviews = 0;
            chat::DocumentTools edits;
            edits.submit = [&](EditProposal const& proposal, std::stop_token) {
                ++reviews;
                expect(!proposal.creating);
                auto shown = std::filesystem::path(std::wstring(winrt::to_hstring(proposal.title)));
                expect(shown.is_absolute() && std::filesystem::equivalent(shown, file));
                return EditDecision::Apply;
            };
            edits.stageDocument = [&](std::filesystem::path const& path, auto const& bytes, auto const&, auto changes, std::stop_token) {
                ++stages;
                expect(std::filesystem::equivalent(path, file) && bytes == original);
                if (expect(changes.size() == 1_u))
                    expect(changes[0].start == 2_u && changes[0].end == 5_u && changes[0].replacement == "new");
                return chat::OpenTab{"notes.md", 42, [](std::stop_token) { return chat::TabSnapshot{"甲 new\r\n", {}, 2}; },
                    {"staged", winrt::to_string(winrt::hstring(path.native()))}};
            };
            DocumentToolSet granted{chat::MakeTools(std::nullopt, folder, {}, edits)};
            Json change = Json::parse(R"({"path":"notes.md","edits":[{"old_text":"old","new_text":"new"}]})");
            expect(granted.Call("edit_workspace_file", change).contains("error"));
            expect(granted.Call("read_workspace_file", {{"path", "notes.md"}}).at("text") == "甲 old\r\n");
            auto match = granted.Call("search_workspace_file", {{"path", "notes.md"}, {"query", "old"}});
            expect(match.at("matches").front().at("offset") == 4);
            for (auto const& path : {std::string("../notes.md"), winrt::to_string(winrt::hstring(file.native()))}) {
                auto outside = change;
                outside["path"] = path;
                expect(granted.Call("edit_workspace_file", outside).contains("error"));
            }
            expect(reviews == 0_i && stages == 0_i);
            auto receipt = granted.Call("edit_workspace_file", change);
            expect(reviews == 1_i && stages == 1_i);
            expect(receipt.at("status") == "applied" && receipt.at("saved") == false);
            expect(granted.Call("read_open_tab", {{"id", receipt.at("id")}}).at("text") == "甲 new\r\n");
            expect(granted.Call("read_workspace_file", {{"path", "notes.md"}}).at("text") == "甲 new\r\n");
            std::ifstream stream(file, std::ios::binary);
            const std::string diskBytes(std::istreambuf_iterator<char>{stream}, std::istreambuf_iterator<char>{});
            expect(diskBytes == original);
        };

        "agent workspace edits preserve an external write during review and require a fresh read"_test = [] {
            auto folder = std::filesystem::temp_directory_path() / ("folia-agent-conflict-" + records::NewId());
            std::filesystem::create_directory(folder);
            auto file = folder / "notes.md";
            auto cleanup = wil::scope_exit([&] { DeleteFileW(file.c_str()); RemoveDirectoryW(folder.c_str()); });
            std::ofstream(file, std::ios::binary) << "first line\n";
            const std::string external = "first line\nadded by another editor\n";
            int reviews = 0, stages = 0;
            chat::DocumentTools edits;
            edits.submit = [&](EditProposal const&, std::stop_token) {
                ++reviews;
                // The old text still matches. The reviewed file version has changed.
                std::ofstream other(file, std::ios::binary | std::ios::trunc);
                other << external;
                other.close();
                expect(other.good());
                return EditDecision::Apply;
            };
            edits.stageDocument = [&](auto const&, auto const&, auto const&, auto, std::stop_token) {
                ++stages;
                return chat::OpenTab{};
            };
            DocumentToolSet granted{chat::MakeTools(std::nullopt, folder, {}, edits)};
            const Json change = Json::parse(R"({"path":"notes.md","edits":[{"old_text":"first line","new_text":"changed line"}]})");
            expect(granted.Call("read_workspace_file", {{"path", "notes.md"}}).at("text") == "first line\n");
            expect(granted.Call("edit_workspace_file", change).contains("error"));
            expect(granted.Call("edit_workspace_file", change).contains("error"));
            expect(reviews == 1_i && stages == 0_i);
            expect(granted.Call("list_open_tabs", Json::object()).at("tabs").empty());
            expect(granted.Call("read_workspace_file", {{"path", "notes.md"}}).at("text") == external);
        };

        "agent workspace paths use the granted open buffer including its unsaved edits"_test = [] {
            auto folder = std::filesystem::temp_directory_path() / ("folia-agent-buffer-" + records::NewId());
            std::filesystem::create_directory(folder);
            auto file = folder / "notes.md";
            auto cleanup = wil::scope_exit([&] { DeleteFileW(file.c_str()); RemoveDirectoryW(folder.c_str()); });
            std::ofstream(file, std::ios::binary) << "on disk";
            chat::TabSnapshot current{"unsaved notes", {}, 101};
            auto alias = folder / "." / file.filename();
            chat::OpenTab tab{"notes.md", 42, [&](std::stop_token) { return current; },
                {"buffer-key", winrt::to_string(winrt::hstring(alias.native()))}};
            int commits = 0;
            tab.apply = [&](std::uint64_t revision, auto changes, std::stop_token) {
                expect(revision == current.revision);
                if (expect(changes.size() == 1_u))
                    expect(changes[0].start == 0_u && changes[0].end == 7_u && changes[0].replacement == "working");
                ++commits;
                current = {"working notes", {}, 102};
            };
            chat::DocumentTools edits;
            edits.stageDocument = [](auto const&, auto const&, auto const&, auto, std::stop_token) -> chat::OpenTab {
                throw std::logic_error("An open document must not be staged twice");
            };
            edits.submit = [](EditProposal const&, std::stop_token) { return EditDecision::Apply; };
            DocumentToolSet granted{chat::MakeTools(std::vector{tab}, folder, {}, edits)};
            expect(granted.Call("read_workspace_file", {{"path", "notes.md"}}).at("text") == "unsaved notes");
            auto receipt = granted.Call("edit_workspace_file",
                Json::parse(R"({"path":"notes.md","edits":[{"old_text":"unsaved","new_text":"working"}]})"));
            expect(receipt.at("status") == "applied" && receipt.at("id") == 1);
            expect(commits == 1_i);
            expect(granted.Call("read_open_tab", {{"id", 1}}).at("text") == "working notes");
            expect(granted.Call("list_open_tabs", Json::object()).at("tabs").size() == 1_u);
        };

        "stopping generation during a review handoff leaves the queued proposal actionable"_test = [] {
            std::stop_source reply;
            EditProposal pending;
            chat::DocumentTools edits;
            edits.stageDocument = [](auto const&, auto const&, auto const& title, auto, auto) {
                return chat::OpenTab{title, 77};
            };
            edits.submit = [&](EditProposal const& proposal, std::stop_token stop) {
                pending = proposal;
                reply.request_stop();
                expect(stop.stop_requested());
                return EditDecision::Stage;
            };
            DocumentToolSet tools{chat::MakeTools(std::nullopt, {}, {}, edits)};
            Json create{{"title", "Queued"}, {"content", "Draft"}};
            auto receipt = tools.Call("create_document", create, reply.get_token());
            expect(receipt.at("status") == "proposed" && !edits.grant.stop_requested());
            expect(pending.commit(pending.plan.changes, {}).documentId == 77_u);
        };

        "moving the chat revokes pending and future edits without cancelling the reply"_test = [] {
            chat::DocumentTools edits;
            int reviews = 0, commits = 0;
            edits.stageDocument = [&](auto const&, auto const&, auto const&, auto, auto) {
                ++commits;
                return chat::OpenTab{};
            };
            edits.submit = [&](EditProposal const&, std::stop_token stop) {
                ++reviews;
                edits.grant.request_stop();
                expect(stop.stop_requested());
                return EditDecision::Apply;
            };
            std::stop_source reply;
            DocumentToolSet granted{chat::MakeTools(std::nullopt, {}, {}, edits)};
            Json create{{"title", "Moved.md"}, {"content", "Draft"}};
            for (int attempt = 0; attempt < 2; ++attempt)
                expect(granted.Call("create_document", create, reply.get_token()).contains("error"));
            expect(!reply.stop_requested() && reviews == 1_i && commits == 0_i);
        };

        "agent can create and read a reviewed draft without access to other open tabs"_test = [] {
            chat::DocumentTools edits;
            int reviews = 0, stages = 0;
            edits.submit = [&](EditProposal const& proposal, std::stop_token) {
                ++reviews;
                expect(proposal.creating && proposal.plan.preview.contains("# Draft"));
                return EditDecision::Apply;
            };
            edits.stageDocument = [&](std::filesystem::path const& path, auto const& bytes, auto const& title, auto changes, std::stop_token) {
                ++stages;
                expect(path.empty() && bytes.empty() && title == "Draft.md");
                if (expect(changes.size() == 1_u))
                    expect(changes[0].start == 0_u && changes[0].end == 0_u && changes[0].replacement == "# Draft\n");
                return chat::OpenTab{title, 42, [](std::stop_token) { return chat::TabSnapshot{"# Draft\n", {}, 1}; }, {"draft-key"}};
            };
            DocumentToolSet granted{chat::MakeTools(std::nullopt, {}, {}, edits)};
            expect(granted.Call("list_open_tabs", Json::object()).at("tabs").empty());
            auto create = granted.FindTool("create_document");
            if (expect(create != granted.tools.end() && bool(create->target))) {
                expect(create->target(Json{{"title", "Draft"}}) == "Draft.md");
                expect(create->target(Json{{"title", "Draft.md"}}) == "Draft.md");
            }
            auto receipt = granted.Call("create_document", {{"title", "Draft"}, {"content", "# Draft\n"}});
            expect(reviews == 1_i && stages == 1_i);
            expect(receipt.at("status") == "applied" && receipt.at("saved") == false);
            expect(granted.Call("list_open_tabs", Json::object()).at("tabs").size() == 1_u);
            expect(granted.Call("read_open_tab", {{"id", receipt.at("id")}}).at("text") == "# Draft\n");
        };
    };
}
