#include "support/folia_test.hpp"

import folia.ai.agent;
import folia.ai.agent.search_query;
import folia.ai.providers;

namespace {
    using namespace boost::ut;
    using namespace folia::ai;
    using namespace folia::ai::agent;

    ModelResult Answer(std::string text) {
        ModelResult response;
        response.message.content.push_back({ContentKind::Text, std::move(text)});
        response.usage.outputTokens = 100;
        return response;
    }

    suite agent_tests = [] {
        "agent correlates a completed batch and rejects tools outside the current grants"_test = [] {
            History history{{{MessageRole::User, "Find text"}}};
            Tool tool{{"read_document", "Read", Json::object()}, [](Json const& input, std::stop_token) {
                return Json{{"text", input.at("id")}};
            }};
            int steps = 0;
            auto request = [&](ModelRequest const& wire, std::stop_token, Progress const&) {
                expect(wire.tools.size() == 1_u);
                if (++steps == 1) {
                    ModelResult result;
                    result.finish = FinishReason::ToolCalls;
                    result.message.toolCalls = {{"one", "read_document", R"({"id":"permitted"})"},
                        {"two", "write_document", R"({"id":"denied"})"}};
                    return result;
                }
                const auto& allowed = wire.messages[wire.messages.size() - 2];
                const auto& denied = wire.messages.back();
                expect(allowed.toolCallId == "one");
                expect(denied.toolCallId == "two");
                expect(PlainText(allowed).contains("\npermitted\n"));
                expect(PlainText(denied).contains("Tool unavailable in this conversation"));
                return Answer("**Result**");
            };
            auto reply = Run(history, Options{"fixture"}, std::span(&tool, 1), request, {}, {});
            expect(reply.markdown == "**Result**");
            expect(history.entries.size() == 1_u);
            expect(steps == 2_i);
        };

        "document edits survive a context retry and later conversations use only the receipt"_test = [] {
            History history{{{MessageRole::User, "Earlier"}, {MessageRole::Assistant, "Noted"}, {MessageRole::User, "Fix notes"}}};
            Options options{"fixture"};
            options.cacheSession = "working";
            unsigned requests = 0, edits = 0, reports = 0;
            Tool edit{{"edit_workspace_file", "Edit", Json::object()}, [&](Json const&, auto) {
                ++edits;
                return Json{{"status", "applied"}, {"saved", false}, {"added_lines", 2}, {"removed_lines", 1},
                    {"link", "folia-doc:now"}, {"preview", "@@ -1 +1,2 @@\n-private excerpt"}};
            }};
            auto request = [&](ModelRequest const& wire, std::stop_token, Progress const&) {
                if (wire.cacheSession.empty()) return Answer("Older question");
                expect(PlainText(wire.messages.front()).contains("unsaved in Folia"));
                if (++requests == 1) {
                    ModelResult reply;
                    reply.finish = FinishReason::ToolCalls;
                    reply.message.toolCalls = {{"edit-1", "edit_workspace_file", R"({"path":"notes.md"})"}};
                    return reply;
                }
                if (requests == 2) throw ContextWindowExceeded("context_length_exceeded");
                auto const& receipt = wire.messages.back();
                auto fields = Json::parse(PlainText(receipt));
                expect(receipt.toolCallId == "edit-1");
                expect(fields["status"] == "applied" && fields["saved"] == false);
                expect(fields["link"] == "folia-doc:now" && !fields.contains("preview"));
                return Answer("Updated");
            };
            auto progress = [&](ProgressKind kind, std::string_view value) {
                if (kind != ProgressKind::ToolResult) return;
                auto event = Json::parse(value);
                auto receipt = DecodeEditReceipt(event.at("edit"));
                expect(receipt.link == "folia-doc:now" && !receipt.rejected && !receipt.proposed);
                expect(receipt.addedLines == 2_u && receipt.removedLines == 1_u);
                expect(event.at("detail").get<std::string>().contains("private excerpt"));
                ++reports;
            };
            auto answer = Run(history, options, std::span(&edit, 1), request, progress, {});
            expect(edits == 1_u && reports == 1_u && requests == 3_u);
            expect(answer.activities.size() == 1_u && answer.activities.front().edit.has_value());
            history.entries.push_back(std::move(answer));
            history.entries.push_back({MessageRole::User, "Which document?"});
            auto followUp = [](ModelRequest const& wire, auto, auto const&) {
                expect(PlainText(wire.messages.front()).contains("read-only"));
                auto previous = PlainText(wire.messages[wire.messages.size() - 2]);
                expect(previous.contains("notes.md") && previous.contains("applied") && previous.contains("added_lines"));
                expect(!previous.contains("private excerpt") && !previous.contains("folia-doc:now"));
                return Answer("notes.md");
            };
            expect(Run(history, options, {}, followUp, {}, {}).markdown == "notes.md");
            auto summarize = [](ModelRequest const& wire, auto, auto const&) {
                auto excerpt = PlainText(wire.messages.back());
                expect(excerpt.contains("notes.md") && excerpt.contains("applied"));
                expect(!excerpt.contains("private excerpt") && !excerpt.contains("folia-doc:now"));
                return Answer("Edited notes.md");
            };
            expect(Compact(history, options, summarize, {}));
        };

        "staged changes keep their proposal status across tool progress, replay and compaction"_test = [] {
            History history{{{MessageRole::User, "Suggest an update"}}};
            unsigned created = 0, edits = 0, proposals = 0;
            Tool create{{"create_document", "New draft", Json::object()}, [&](Json const&, auto) {
                ++created;
                return Json{{"status", "proposed"}, {"id", 1}, {"title", "Plan.md"}, {"added_lines", 1},
                    {"preview", "private draft"}};
            }};
            Tool edit{{"edit_open_tab", "Edit", Json::object()}, [&](Json const&, auto) {
                ++edits;
                return Json{{"status", "proposed"}, {"id", 1}, {"added_lines", 1}, {"removed_lines", 1},
                    {"preview", "private change"}};
            }, [](Json const&) { return std::string("Plan.md"); }};
            const std::array tools{create, edit};
            auto request = [](ModelRequest const& wire, auto, auto const&) {
                if (wire.messages.back().role == MessageRole::User) {
                    expect(PlainText(wire.messages.front()).contains("stages changes for review"));
                    ModelResult step;
                    step.finish = FinishReason::ToolCalls;
                    step.message.toolCalls = {{"draft", "create_document", R"({"title":"Plan"})"},
                        {"duplicate", "create_document", R"({"title":"Plan.md"})"}};
                    return step;
                }
                auto result = Json::parse(PlainText(wire.messages[wire.messages.size() - 2]));
                expect(result.at("status") == "proposed" && result.at("id") == 1);
                expect(!result.contains("preview") && !result.contains("link"));
                auto duplicate = PlainText(wire.messages.back());
                expect(duplicate.contains("already proposed") && !duplicate.contains("already applied"));
                if (wire.messages.back().toolCallId == "duplicate") {
                    ModelResult step;
                    step.finish = FinishReason::ToolCalls;
                    constexpr auto change = R"({"id":1,"edits":[{"old_text":"A","new_text":"B"}]})";
                    step.message.toolCalls = {{"edit", "edit_open_tab", change}, {"again", "edit_open_tab", change}};
                    return step;
                }
                return Answer("Please review the suggestions.");
            };
            auto progress = [&](ProgressKind kind, std::string_view value) {
                if (kind != ProgressKind::ToolResult) return;
                auto event = Json::parse(value);
                if (event.at("failed") == true) {
                    expect(!event.contains("edit"));
                    return;
                }
                auto receipt = DecodeEditReceipt(event.at("edit"));
                expect(receipt.proposed && !receipt.rejected && receipt.link.empty() && receipt.addedLines == 1_u);
                expect(event.at("detail").get<std::string>().contains("private"));
                ++proposals;
            };
            auto reply = Run(history, Options{"fixture"}, tools, request, progress, {});
            expect(created == 1_u && edits == 1_u && proposals == 2_u);
            for (auto index : {0, 2}) {
                auto const& receipt = reply.activities.at(index).edit;
                expect(receipt && receipt->proposed);
            }
            history.entries.push_back(std::move(reply));
            history.entries.push_back({MessageRole::User, "What is in the file now?"});
            auto check = [](std::string const& text) {
                expect(text.contains("Plan.md") && text.contains(R"("status":"proposed")"));
                expect(!text.contains(R"("status":"applied")") && !text.contains("private"));
            };
            auto followUp = [&](ModelRequest const& wire, auto, auto const&) {
                expect(PlainText(wire.messages.front()).contains("read the current document again"));
                check(PlainText(wire.messages.at(2)));
                return Answer("Checking.");
            };
            Run(history, Options{"fixture"}, tools, followUp, {}, {});
            auto compact = [&](ModelRequest const& wire, auto, auto const&) {
                expect(PlainText(wire.messages.front()).contains("proposed, applied and rejected"));
                check(PlainText(wire.messages.back()));
                return Answer("Suggested an update to Plan.md");
            };
            expect(Compact(history, Options{"fixture"}, compact, {}));
        };

        "withdrawing a proposal retires only that draft's duplicate guard"_test = [] {
            History history{{{MessageRole::User, "Prepare two drafts"}}};
            unsigned created = 0;
            Tool create{{"create_document", "New draft", Json::object()}, [&](Json const& args, auto) {
                return Json{{"status", "proposed"}, {"id", ++created}, {"title", args.value("title", "") + ".md"}};
            }};
            Tool edit{{"edit_open_tab", "Edit", Json::object()}, [](Json const& args, auto) {
                return Json{{"status", "proposed"}, {"id", args.at("id")}, {"withdrawn", true}};
            }};
            const std::array tools{create, edit};
            auto request = [](ModelRequest const& wire, auto, auto const&) {
                if (wire.messages.back().role == MessageRole::Tool) {
                    expect(Json::parse(PlainText(wire.messages.at(5))).at("withdrawn") == true);
                    expect(Json::parse(PlainText(wire.messages.at(6))).at("id") == 3);
                    expect(PlainText(wire.messages.back()).contains("already proposed"));
                    return Answer("Review the new drafts.");
                }
                ModelResult step;
                step.finish = FinishReason::ToolCalls;
                step.message.toolCalls = {{"first", "create_document", R"({"title":"Plan"})"},
                    {"second", "create_document", R"({"title":"Notes"})"},
                    {"clear", "edit_open_tab", R"({"id":1})"},
                    {"replace", "create_document", R"({"title":"Plan.md"})"},
                    {"duplicate", "create_document", R"({"title":"Notes.md"})"}};
                return step;
            };
            Run(history, Options{"fixture"}, tools, request, {}, {});
            expect(created == 3_u);
        };

        "retry after stopping retains completed and rejected decisions without replaying tool calls"_test = [] {
            History history{{{MessageRole::User, "Draft a plan"}}};
            Entry partial{MessageRole::Assistant};
            std::stop_source cancel;
            unsigned actions = 0;
            Tool create{{"create_document", "New draft", Json::object()}, [&](Json const&, auto) {
                ++actions;
                cancel.request_stop();
                return Json{{"status", "applied"}, {"link", "folia-doc:expired"}, {"preview", "sensitive excerpt"}};
            }};
            auto request = [](ModelRequest const&, auto, auto const&) {
                ModelResult reply;
                reply.finish = FinishReason::ToolCalls;
                reply.message.toolCalls = {{"one", "create_document", R"({"title":"Plan.md"})"},
                    {"two", "create_document", R"({"title":"Next.md"})"}};
                return reply;
            };
            expect(throws([&] {
                Run(history, Options{"fixture"}, std::span(&create, 1), request, {}, cancel.get_token(), &partial);
            }));
            expect(actions == 1_u && partial.activities.size() == 1_u);
            expect(!partial.steps.empty() && partial.steps.back().tools == 1_u);
            expect(partial.markdown.empty() && partial.activities.front().edit.has_value());
            partial.interrupted = true;
            history.entries.push_back(std::move(partial));
            Entry failed{MessageRole::Assistant, "Incomplete narrative"};
            failed.error = "Offline";
            failed.activities.push_back({"edit_open_tab", "Notes.md", true, {}, false, EditReceipt{true}});
            history.entries.push_back(std::move(failed));
            history.entries.push_back({MessageRole::User, "Continue"});
            auto next = [](ModelRequest const& wire, auto, auto const&) {
                expect(PlainText(wire.messages.at(2)).contains("Plan.md"));
                return Answer("Continuing");
            };
            Run(history, Options{"fixture"}, {}, next, {}, {});
            history.entries.pop_back();
            expect(PrepareRetry(history) == 2_u);
            expect(history.entries.size() == 1_u && history.entries.front().markdown == "Draft a plan");
            unsigned reads = 0;
            Tool read{{"list_open_tabs", "List", Json::object()}, [&](Json const&, auto) {
                ++reads;
                return Json{{"tabs", Json::array()}};
            }};
            auto retry = [](ModelRequest const& wire, auto, auto const&) {
                expect(PlainText(wire.messages.front()).contains("retry is read-only"));
                expect(!PlainText(wire.messages.front()).contains("send unique exact"));
                expect(wire.tools.size() == 1_u && wire.tools.front().name == "list_open_tabs");
                if (wire.messages.back().role == MessageRole::Tool) {
                    expect(PlainText(wire.messages.at(3)).contains("new user message"));
                    expect(PlainText(wire.messages.back()).contains("tabs"));
                    return Answer("Already created");
                }
                auto question = PlainText(wire.messages.back());
                expect(question.contains("Plan.md") && question.contains("applied") && question.contains("Draft a plan"));
                expect(question.contains("Notes.md") && question.contains("rejected"));
                expect(!question.contains("sensitive excerpt") && !question.contains("folia-doc:expired"));
                expect(!question.contains("Incomplete narrative") && !question.contains("Next.md"));
                expect(wire.messages.size() == 2_u);
                ModelResult reply;
                reply.finish = FinishReason::ToolCalls;
                reply.message.toolCalls = {{"replay", "create_document", R"({"title":"Plan.md"})"},
                    {"verify", "list_open_tabs", "{}"}};
                return reply;
            };
            const std::array tools{create, read};
            auto resumed = Run(history, Options{"fixture"}, tools, retry, {}, {});
            expect(actions == 1_u && reads == 1_u);
            expect(resumed.activities.front().failed && !resumed.activities.front().edit);
        };

        "manual retry is read only after a document receipt but not a failed tool or new question"_test = [] {
            for (std::string_view status : {"proposed", "applied", "rejected", "failed"}) {
                bool rejected = status == "rejected";
                bool proposed = status == "proposed";
                History history{{{MessageRole::User, "Revise"}}};
                Entry interrupted{MessageRole::Assistant};
                interrupted.error = "Offline";
                ToolActivity activity{"edit_open_tab", "notes.md", rejected || status == "failed"};
                if (status != "failed") activity.edit = EditReceipt{.rejected = rejected, .proposed = proposed};
                interrupted.activities.push_back(activity);
                history.entries.push_back(std::move(interrupted));
                expect(PrepareRetry(history) == 1_u);
                unsigned edits = 0;
                Tool edit{{"edit_open_tab", "Edit", Json::object()}, [&](Json const&, auto) {
                    ++edits;
                    return Json{{"status", "applied"}};
                }};
                bool locked = status != "failed";
                auto request = [&](ModelRequest const& wire, auto, auto const&) {
                    expect(wire.tools.empty() == locked);
                    expect(PlainText(wire.messages.front()).contains("retry is read-only") == locked);
                    if (wire.messages.back().role == MessageRole::Tool)
                        return Answer("Done");
                    if (locked && proposed) {
                        auto question = PlainText(wire.messages.back());
                        expect(question.contains(R"("status":"proposed")") && !question.contains(R"("status":"applied")"));
                    }
                    ModelResult reply;
                    reply.finish = FinishReason::ToolCalls;
                    reply.message.toolCalls = {{"replay", "edit_open_tab", R"({"id":1})"}};
                    return reply;
                };
                auto reply = Run(history, Options{"fixture"}, std::span(&edit, 1), request, {}, {});
                expect(edits == (locked ? 0u : 1u));
                history.entries.push_back(std::move(reply));
                history.entries.push_back({MessageRole::User, "Now revise again"});
                edits = 0;
                locked = false;
                Run(history, Options{"fixture"}, std::span(&edit, 1), request, {}, {});
                expect(edits == 1_u);
            }
        };

        "changing the content or casing of a draft does not create another tab with its name"_test = [] {
            History history{{{MessageRole::User, "Draft two notes"}}};
            unsigned created = 0;
            Tool create{{"create_document", "New draft", Json::object()}, [&](Json const& args, auto) {
                ++created;
                return Json{{"status", "applied"}, {"title", args.value("title", "") + ".md"}};
            }};
            auto request = [](ModelRequest const& wire, auto, auto const&) {
                if (wire.messages.back().role == MessageRole::Tool) return Answer("Done");
                ModelResult result;
                result.finish = FinishReason::ToolCalls;
                result.message.toolCalls = {
                    {"one", "create_document", R"({"title":"Plan","content":"First"})"},
                    {"two", "create_document", R"({"title":"PLAN.md","content":"Updated"})"},
                    {"three", "create_document", R"({"title":"Plan","content":"Again"})"},
                    {"four", "create_document", R"({"title":"Other","content":"Next"})"}
                };
                return result;
            };
            auto reply = Run(history, Options{"fixture"}, std::span(&create, 1), request, {}, {});
            expect(created == 2_u);
            expect(reply.activities[1].failed && reply.activities[2].failed);
            expect(reply.activities[0].edit.has_value() && reply.activities[3].edit.has_value());
        };

        "document tools guard against duplicate decisions and allow a new version of the same target"_test = [] {
            History history{{{MessageRole::User, "Revise"}}};
            unsigned applied = 0, rejected = 0;
            Tool edit{{"edit_open_tab", "Edit a tab", Json::object()}, [&](Json const& args, auto) {
                if (args.at("id") == 2) {
                    ++rejected;
                    return Json{{"status", "rejected"}, {"error", "User rejected this change."}};
                }
                ++applied;
                return Json{{"status", "applied"}};
            }};
            unsigned steps = 0;
            auto request = [&](ModelRequest const& wire, auto, auto const&) {
                if (++steps == 2) {
                    expect(wire.tools.empty());
                    expect(PlainText(wire.messages.at(4)).contains("already applied"));
                    expect(PlainText(wire.messages.back()).contains("already rejected"));
                    ModelResult followUp;
                    followUp.finish = FinishReason::ToolCalls;
                    followUp.message.toolCalls = {{"changed", "edit_open_tab", R"({"id":1,"edits":[]})"}};
                    return followUp;
                }
                if (steps == 3) {
                    expect(wire.tools.empty());
                    expect(PlainText(wire.messages.back()).contains("new user message"));
                    return Answer("Finished");
                }
                ModelResult reply;
                reply.finish = FinishReason::ToolCalls;
                constexpr auto first = R"({"id":1,"edits":[{"old_text":"A","new_text":"B"}]})";
                constexpr auto undo = R"({"id":1,"edits":[{"old_text":"B","new_text":"A"}]})";
                constexpr auto other = R"({"id":2,"edits":[{"old_text":"A","new_text":"B"}]})";
                reply.message.toolCalls = {{"one", "edit_open_tab", first}, {"duplicate", "edit_open_tab", first},
                    {"two", "edit_open_tab", undo}, {"three", "edit_open_tab", first},
                    {"declined", "edit_open_tab", other}, {"different", "edit_open_tab", undo},
                    {"declined-again", "edit_open_tab", other}};
                return reply;
            };
            auto reply = Run(history, Options{"fixture"}, std::span(&edit, 1), request, {}, {});
            expect(applied == 3_u && rejected == 1_u);
            expect(reply.activities.at(4).edit && reply.activities.at(4).edit->rejected);
            expect(!reply.activities.at(5).edit && reply.activities.at(5).failed);
            expect(!reply.activities.at(1).edit && reply.activities.at(1).failed);
            expect(!reply.activities.back().edit && reply.activities.back().failed);
        };

        "search distinguishes a literal backslash from an explicitly requested control character"_test = [] {
            const auto latex = Json::parse(R"({"query":"\\nu"})");
            const auto ambiguous = Json::parse(R"({"query":"\nu"})");
            const auto tab = Json::parse(R"({"query":"\text"})");
            const auto multiline = Json::parse(R"({"query":"line\r\nu","match_control_characters":true})");
            expect(ReadSearchQuery(latex).value() == R"(\nu)");
            expect(!ReadSearchQuery(ambiguous) && !ReadSearchQuery(tab));
            expect(ReadSearchQuery(multiline).value() == "line\r\nu");
            expect(ReadSearchQuery(Json::object()).value().empty());
        };

        "all model protocols receive literal excerpts and their original tool call identity"_test = [] {
            const std::string excerpt = "Start\r\nu follows a line break\nMath: \\nu\n```md\nblock\n```\n";
            const std::string snippet = "Here\nu starts a new line, followed by \\nu";
            History history{{{MessageRole::User, "Find the notation"}}};
            Tool tool{{"read", "Read text", Json::object()}, [&](Json const&, std::stop_token) {
                return Json{{"text", excerpt}, {"next_offset", 1024}, {"link", "folia-doc:reference"},
                    {"matches", Json::array({{{"path", "work/notes.md"}, {"offset", 7}, {"snippet", snippet}}})}};
            }};
            auto request = [&](ModelRequest const& wire, std::stop_token, Progress const&) {
                if (wire.messages.back().role == MessageRole::User) {
                    ModelResult result;
                    result.finish = FinishReason::ToolCalls;
                    result.message.toolCalls = {{"read-notation", "read", "{}"}};
                    return result;
                }
                auto const& receipt = wire.messages.back();
                auto text = PlainText(receipt);
                expect(receipt.toolCallId == "read-notation");
                expect(text.contains(excerpt) && text.contains(snippet));
                expect(!text.contains(R"(Start\r\nu)") && !text.contains(R"(Here\nu)"));
                expect(text.contains(R"("next_offset":1024)") && text.contains("folia-doc:reference"));
                expect(text.contains(R"("offset":7)") && text.contains("matches[0].snippet"));
                for (auto protocol : {ApiProtocol::Responses, ApiProtocol::ChatCompletions, ApiProtocol::AnthropicMessages}) {
                    auto payload = Json::parse(BuildRequest(protocol, wire).dump());
                    if (protocol == ApiProtocol::Responses) {
                        auto const& result = payload["input"].back();
                        expect(result["call_id"] == "read-notation" && result["output"] == text);
                    } else if (protocol == ApiProtocol::ChatCompletions) {
                        auto const& result = payload["messages"].back();
                        expect(result["tool_call_id"] == "read-notation" && result["content"] == text);
                    } else {
                        auto const& result = payload["messages"].back()["content"].back();
                        expect(result["tool_use_id"] == "read-notation" && result["content"] == text);
                    }
                }
                return Answer("Done");
            };
            auto reply = Run(history, Options{"fixture"}, std::span(&tool, 1), request, {}, {});
            expect(reply.markdown == "Done");
            expect(reply.activities.front().detail.contains(excerpt) && reply.activities.front().detail.contains(snippet));
            expect(reply.activities.front().detail.contains("work/notes.md  @7"));
        };

        "agent forwards a complete directory page with long names and its continuation offset"_test = [] {
            History history{{{MessageRole::User, "List the workspace"}}};
            std::string namePrefix;
            for (int i = 0; i < 160; ++i) namePrefix += "长";
            Json entries = Json::array();
            for (int i = 0; i < 40; ++i)
                entries.push_back({{"name", namePrefix + std::to_string(i) + ".md"}, {"directory", false}});
            const Json page{{"entries", std::move(entries)}, {"next_offset", 40}};
            expect(page.dump().size() > 12'000_u);

            Tool list{{"list_workspace", "List a page of workspace entries", Json::object()},
                [&](Json const&, std::stop_token) { return page; }};
            auto request = [&](ModelRequest const& wire, std::stop_token, Progress const&) {
                auto const& message = wire.messages.back();
                if (message.role == MessageRole::User) {
                    ModelResult result;
                    result.finish = FinishReason::ToolCalls;
                    result.message.toolCalls = {{"directory-page", "list_workspace", "{}"}};
                    return result;
                }
                expect(message.toolCallId == "directory-page");
                expect(Json::parse(PlainText(message)) == page);
                return Answer("Done");
            };
            auto reply = Run(history, Options{"fixture"}, std::span(&list, 1), request, {}, {});
            expect(reply.markdown == "Done");
        };

        "agent grants the configured output allowance to every request"_test = [] {
            History history{{{MessageRole::User, "Read the sections"}}};
            Options options{"fixture"};
            options.outputTokens = 64'000;
            unsigned calls = 0;
            auto request = [&](ModelRequest const& wire, std::stop_token, Progress const&) {
                expect(wire.maxOutputTokens == 64'000_u);
                auto answer = Answer(++calls == 3 ? "Done" : "");
                answer.usage.outputTokens = 62'000;
                if (calls < 3) {
                    answer.finish = FinishReason::ToolCalls;
                    answer.message.toolCalls.push_back({std::to_string(calls), "read", "{}"});
                }
                return answer;
            };
            expect(Run(history, options, {}, request, {}, {}).markdown == "Done");
            expect(calls == 3_u);
            auto truncated = [](auto const&, auto, auto const&) {
                auto answer = Answer("");
                answer.message.reasoning.text = "Partial thought";
                answer.finish = FinishReason::Truncated;
                return answer;
            };
            auto partial = Run(history, options, {}, truncated, {}, {});
            expect(partial.outputLimit && partial.markdown.empty() && !partial.reasoning.empty());
        };

        "agent compacts prior history without changing the last question or its transcript"_test = [] {
            History history;
            for (int i = 0; i < 20; ++i) {
                history.entries.push_back({MessageRole::User, "Question " + std::to_string(i)});
                history.entries.push_back({MessageRole::Assistant, std::string(140, 'a') + std::to_string(i)});
            }
            history.entries.push_back({MessageRole::User, "Latest question"});
            int steps = 0;
            auto request = [&](ModelRequest const& wire, std::stop_token, Progress const&) {
                ++steps;
                if (wire.cacheSession.empty()) {
                    expect(wire.tools.empty());
                    expect(!wire.webSearch);
                    expect(wire.reasoning.effort == "economy");
                    expect(PlainText(wire.messages.back()).contains("User message\n"));
                    return Answer("Summary");
                }
                expect(PlainText(wire.messages.back()) == "Latest question");
                expect(PlainText(wire.messages[1]).ends_with("Summary"));
                expect(wire.reasoning.effort == "high");
                return Answer("New answer");
            };
            Options options{"fixture", "high"};
            options.lowestEffort = "economy";
            options.contextTokens = 1500;
            options.cacheSession = "session";
            expect(Run(history, options, {}, request, {}, {}).markdown == "New answer");
            expect(history.entries.size() == 41_u);
            expect(history.summarized > 20_u);
            expect(steps > 1_i);
        };

        "short turns keep their cache prefix when web access changes"_test = [] {
            History history;
            for (unsigned i = 0; i < 100; ++i) {
                history.entries.push_back({MessageRole::User, std::to_string(i)});
                history.entries.push_back({MessageRole::Assistant, "OK"});
            }
            history.entries.push_back({MessageRole::User, "Continue"});
            Options options{"fixture"};
            options.cacheSession = "same-conversation";
            std::vector<std::string> prefix;
            auto reply = [&](ModelRequest const& wire, auto, auto const&) {
                expect(wire.cacheSession == options.cacheSession);
                expect(wire.messages.size() == 202_u && wire.messages.front().content.front().cacheBoundary);
                auto texts = wire.messages | std::views::transform([](auto const& m) { return PlainText(m); })
                    | std::ranges::to<std::vector<std::string>>();
                if (prefix.empty()) prefix = texts;
                else expect(texts == prefix);
                return Answer("OK");
            };
            Run(history, options, {}, reply, {}, {});
            options.webSearch = WebSearchDialect::Standard;
            Run(history, options, {}, reply, {}, {});
            expect(history.summarized == 0_u);
        };

        "an upstream context rejection reduces history and preserves the pending tool pair"_test = [] {
            History history{{{MessageRole::User, "Prior"}, {MessageRole::Assistant, "Decision"}, {MessageRole::User, "Current"}}};
            Options options{"fixture"};
            options.cacheSession = "same-session";
            unsigned invocations = 0, requests = 0, summaries = 0;
            Tool tool{{"read", "Read a range", Json::object()}, [&](Json const&, auto) {
                ++invocations;
                return Json{{"result", "the active range"}};
            }};
            auto request = [&](ModelRequest const& wire, auto, auto const&) {
                if (wire.cacheSession.empty()) {
                    ++summaries;
                    return Answer("Prior decision");
                }
                ++requests;
                if (requests == 1) {
                    auto answer = Answer("");
                    answer.finish = FinishReason::ToolCalls;
                    answer.message.toolCalls = {{"read-1", "read", "{}"}};
                    return answer;
                }
                if (requests == 2) throw ContextWindowExceeded("context_length_exceeded");
                expect(wire.messages.back().toolCallId == "read-1");
                expect(wire.messages[wire.messages.size() - 2].toolCalls.front().id == "read-1");
                expect(PlainText(wire.messages[1]).ends_with("Prior decision"));
                expect(PlainText(wire.messages[2]) == "Current");
                return Answer("Done");
            };
            expect(Run(history, options, std::span(&tool, 1), request, {}, {}).markdown == "Done");
            expect(invocations == 1_u && requests == 3_u && summaries == 1_u);
        };

        "trimming a tool excerpt keeps its cursor, document state and the complete latest result"_test = [] {
            History history{{{MessageRole::User, "Read two pages"}}};
            unsigned invocations = 0, requests = 0;
            bool staged = false;
            Tool tool{{"read", "Read a range", Json::object()}, [&](Json const&, std::stop_token) {
                if (++invocations == 1) {
                    Json page{{"text", "Old line\nu\n" + std::string(2048, 'x')}, {"next_offset", 2080},
                        {"next_cursor", "keep-this-cursor"}};
                    if (staged) page["proposed"] = true;
                    else page["link"] = "folia-doc:old";
                    return page;
                }
                return Json{{"text", "New line\nu and \\nu"}};
            }};
            auto request = [&](ModelRequest const& wire, std::stop_token, Progress const&) {
                ++requests;
                if (requests <= 2) {
                    ModelResult result;
                    result.finish = FinishReason::ToolCalls;
                    result.message.toolCalls = {{"page-" + std::to_string(requests), "read", "{}"}};
                    return result;
                }
                if (requests == 3) throw ContextWindowExceeded("context_length_exceeded");
                auto const& old = wire.messages[wire.messages.size() - 3];
                expect(old.toolCallId == "page-1" && wire.messages.back().toolCallId == "page-2");
                auto retained = Json::parse(PlainText(old));
                expect(retained["next_offset"] == 2080);
                if (staged) expect(retained["proposed"] == true && !retained.contains("link"));
                else expect(retained["link"] == "folia-doc:old");
                expect(retained["next_cursor"] == "keep-this-cursor");
                expect(retained.contains("omitted"));
                expect(PlainText(wire.messages.back()).contains("New line\nu and \\nu"));
                return Answer("Done");
            };
            for (auto proposed : {false, true}) {
                staged = proposed;
                invocations = requests = 0;
                expect(Run(history, Options{"fixture"}, std::span(&tool, 1), request, {}, {}).markdown == "Done");
                expect(invocations == 2_u && requests == 4_u);
            }
        };

        "manual compaction keeps the transcript and checkpoints only complete turns"_test = [] {
            const std::string original = "Remember page seven\nu and the command \\nu";
            History history{{{MessageRole::User, original}, {MessageRole::Assistant, "Recorded"},
                             {MessageRole::User, "Next question"}}};
            int requests = 0;
            auto summarize = [&](ModelRequest const& wire, std::stop_token, Progress const&) {
                ++requests;
                expect(wire.tools.empty() && !wire.webSearch);
                expect(PlainText(wire.messages.back()).contains(original));
                expect(PlainText(wire.messages.back()).find("Next question") == std::string::npos);
                return Answer("Page seven");
            };
            expect(Compact(history, Options{"fixture"}, summarize, {}));
            expect(history.summarized == 2_u && history.entries.size() == 3_u);
            expect(!Compact(history, Options{"fixture"}, summarize, {}));
            expect(requests == 1_i);
            auto next = [](ModelRequest const& wire, std::stop_token, Progress const&) {
                expect(PlainText(wire.messages[1]).find("Page seven") != std::string::npos);
                expect(PlainText(wire.messages.back()) == "Next question");
                return Answer("Done");
            };
            expect(Run(history, Options{"fixture"}, {}, next, {}, {}).markdown == "Done");
            history.entries.push_back({MessageRole::Assistant, "Done"});
            std::stop_source cancel;
            auto stopped = [&](auto const&, auto, auto const&) { cancel.request_stop(); return Answer("discard"); };
            expect(throws([&] { Compact(history, Options{"fixture"}, stopped, cancel.get_token()); }));
            expect(history.summary == "Page seven" && history.summarized == 2_u);
        };

        "compaction uses configured output on the first request and accepts a long summary"_test = [] {
            const auto original = "Leading fact " + std::string(70'000, 'a') + " last fact";
            const auto summary = "Summary " + std::string(10'000, 'b');
            History history{{{MessageRole::User, original}, {MessageRole::Assistant, "Recorded"}}};
            Options options{"fixture", "high"};
            options.lowestEffort = "economy";
            options.contextTokens = 1'048'576;
            options.outputTokens = 100'000;
            unsigned requests = 0;
            auto summarize = [&](ModelRequest const& wire, std::stop_token, Progress const&) {
                ++requests;
                expect(wire.maxOutputTokens == 100'000_u && wire.reasoning.effort == "economy");
                expect(PlainText(wire.messages.back()).contains(original));
                return Answer(summary);
            };
            expect(Compact(history, options, summarize, {}));
            expect(requests == 1_u && history.summarized == 2_u);
            expect(history.summary == summary && history.entries.front().markdown == original);
        };

        "compaction reports the output it actually sent and preserves history on failure"_test = [] {
            History history{{{MessageRole::User, "Remember page seven"}, {MessageRole::Assistant, "Recorded"}}};
            Options options{"fixture", "high"};
            options.contextTokens = 256;
            options.outputTokens = 100'000;
            std::uint32_t allowance = 0;
            unsigned requests = 0;
            auto summarize = [&](ModelRequest const& wire, std::stop_token, Progress const&) {
                ++requests;
                allowance = wire.maxOutputTokens;
                expect(wire.reasoning.effort.empty());
                auto result = Answer("Partial summary");
                result.finish = FinishReason::Truncated;
                return result;
            };
            try {
                Compact(history, options, summarize, {});
                expect(false);
            } catch (std::runtime_error const& error) {
                expect(std::string_view(error.what()).contains(std::to_string(allowance) + "-token"));
            }
            expect(requests == 1_u && allowance > 0_u && allowance < options.contextTokens);
            expect(history.summarized == 0_u && history.summary.empty() && history.entries.size() == 2_u);
        };

        "agent completes long tool sequences including repeated arguments and a server pause"_test = [] {
            History history{{{MessageRole::User, "Work"}}};
            constexpr int toolRounds = 12;
            int requests = 0, invocations = 0;
            Tool tool{{"read_document", "Read", Json::object()}, [&](Json const&, std::stop_token) {
                ++invocations;
                return Json::object();
            }};
            auto request = [&](ModelRequest const& wire, std::stop_token, Progress const&) {
                if (requests > 0 && requests <= toolRounds) {
                    expect(wire.messages[wire.messages.size() - 2].toolCallId == std::to_string(requests * 2 - 1));
                    expect(wire.messages.back().toolCallId == std::to_string(requests * 2));
                }
                ++requests;
                if (requests == toolRounds + 1) {
                    auto paused = Answer("Still working");
                    paused.finish = FinishReason::Continue;
                    return paused;
                }
                if (requests > toolRounds + 1) {
                    expect(PlainText(wire.messages.back()) == "Still working");
                    return Answer("Done");
                }
                ModelResult result;
                result.finish = FinishReason::ToolCalls;
                result.message.toolCalls = {
                    {std::to_string(requests * 2 - 1), "read_document", "{}"},
                    {std::to_string(requests * 2), "read_document", "{}"}};
                return result;
            };
            auto reply = Run(history, Options{"fixture"}, std::span(&tool, 1), request, {}, {});
            expect(reply.markdown == "Still working\n\nDone");
            expect(reply.activities.size() == 24_u);
            expect(invocations == 24_i && requests == 14_i);
        };

        "agent rejects a reused tool call ID before dispatching the batch"_test = [] {
            History history{{{MessageRole::User, "Work"}}};
            int requests = 0, invocations = 0;
            Tool tool{{"read_document", "Read", Json::object()}, [&](Json const&, std::stop_token) {
                ++invocations;
                return Json::object();
            }};
            auto request = [&](ModelRequest const&, std::stop_token, Progress const&) {
                if (++requests > 2) return Answer("Done");
                ModelResult result;
                result.finish = FinishReason::ToolCalls;
                if (requests == 2) result.message.toolCalls.push_back({"second", "read_document", "{}"});
                result.message.toolCalls.push_back({"first", "read_document", "{}"});
                return result;
            };
            expect(throws([&] { (void)Run(history, Options{"fixture"}, std::span(&tool, 1), request, {}, {}); }));
            expect(invocations == 1_i && requests == 2_i);
        };

        "stopping an agent prevents the next queued tool and model request"_test = [] {
            History history{{{MessageRole::User, "Work"}}};
            std::stop_source cancel;
            int requests = 0, invocations = 0;
            Tool tool{{"read_document", "Read", Json::object()}, [&](Json const&, std::stop_token) {
                ++invocations;
                cancel.request_stop();
                return Json::object();
            }};
            auto request = [&](ModelRequest const&, std::stop_token, Progress const&) {
                if (++requests > 1) return Answer("Done");
                ModelResult result;
                result.finish = FinishReason::ToolCalls;
                result.message.toolCalls = {{"first", "read_document", "{}"}, {"second", "read_document", "{}"}};
                return result;
            };
            expect(throws([&] { (void)Run(history, Options{"fixture"}, std::span(&tool, 1), request, {}, cancel.get_token()); }));
            expect(invocations == 1_i && requests == 1_i);
        };

        "agent applies a configured thinking switch independently of hosted search"_test = [] {
            ModelRequest wire;
            wire.model = "gateway-alias";
            wire.messages.push_back({MessageRole::User, {{ContentKind::Text, "Hello"}}});
            ProviderRequestOptions adapter{.explicitThinkingToggle=true};
            wire.reasoning.effort = "none";
            for (auto protocol : {ApiProtocol::AnthropicMessages, ApiProtocol::ChatCompletions}) {
                auto body = BuildRequest(protocol, wire, adapter);
                expect(body["thinking"]["type"] == "disabled");
                expect(!body.contains("output_config") && !body.contains("reasoning_effort"));
            }
            expect(!BuildRequest(ApiProtocol::ChatCompletions, wire).contains("thinking"));
            wire.reasoning.effort = "high";
            auto body = BuildRequest(ApiProtocol::ChatCompletions, wire, adapter);
            expect(body["thinking"]["type"] == "enabled" && body["reasoning_effort"] == "high");
            body = BuildRequest(ApiProtocol::Responses, wire, adapter);
            expect(!body.contains("thinking") && body["reasoning"]["effort"] == "high");
        };

        "agent encodes hosted search by protocol and preserves citation metadata"_test = [] {
            ModelRequest request;
            request.model = "fixture";
            request.webSearch = true;
            request.messages.emplace_back().content.push_back({ContentKind::Text, "Search"});
            auto responses = BuildRequest(ApiProtocol::Responses, request);
            auto anthropic = BuildRequest(ApiProtocol::AnthropicMessages, request);
            expect(responses["tools"][0]["type"] == "web_search");
            expect(anthropic["tools"][0]["type"] == "web_search_20250305");
            auto result = ParseResponse(ApiProtocol::Responses, Json::parse(R"({
                "id":"response","status":"completed","output":[{"type":"web_search_call","id":"s1","status":"completed",
                "action":{"type":"search","queries":["document format"]}},{"type":"message","role":"assistant",
                "content":[{"type":"output_text","text":"Source","annotations":[{"type":"url_citation",
                "url":"https://example.test","title":"Example","start_index":0,"end_index":6}]}]}]})"));
            expect(result.searches.size() == 1_u && result.searches.front().target == "document format");
            expect(result.citations.size() == 1_u);
            if (!result.citations.empty()) expect(result.citations.front().url == "https://example.test");
        };

        "agent encodes independent URL tools and replays page activity through the model transport"_test = [] {
            ModelRequest wire;
            wire.model = "configured-alias";
            wire.messages.emplace_back().content.push_back({ContentKind::Text, "Read a URL"});
            wire.pages = PageAccess::WithSearch;
            wire.webSearch = true;
            auto bundled = BuildRequest(ApiProtocol::Responses, wire);
            expect(bundled["tools"].size() == 1_u && bundled["tools"][0]["type"] == "web_search");
            wire.webSearch = false;
            for (auto protocol : {ApiProtocol::Responses, ApiProtocol::ChatCompletions, ApiProtocol::AnthropicMessages}) {
                wire.pages = PageAccess::DeepSeek;
                auto payload = BuildRequest(protocol, RequestFromJson(ToJson(wire)));
                expect(payload["tools"].size() == 1_u && payload["tools"][0]["type"] == "deepseek_read_url");
                if (protocol == ApiProtocol::AnthropicMessages) expect(payload["tools"][0]["name"] == "deepseek_read_url");
            }
            wire.pages = PageAccess::Anthropic;
            expect(BuildRequest(ApiProtocol::AnthropicMessages, wire)["tools"][0]["type"] == "web_fetch_20250910");
            wire.pages = PageAccess::OpenRouter;
            for (auto protocol : {ApiProtocol::Responses, ApiProtocol::ChatCompletions})
                expect(BuildRequest(protocol, wire)["tools"][0]["type"] == "openrouter:web_fetch");
            auto result = ParseResponse(ApiProtocol::Responses, Json::parse(R"({
                "id":"r","status":"completed","output":[{"type":"web_search_call","id":"page","status":"completed",
                "action":{"type":"open_page","url":"https://example.org/"},"page":{"url":"https://example.org/","title":"Example"}},
                {"type":"message","role":"assistant","content":[{"type":"output_text","text":"Example"}]}]})"));
            auto copy = ResultFromJson(ToJson(result));
            expect(copy.searches.size() == 1_u && copy.searches.front().operation == "web_fetch" && copy.citations.size() == 1_u);
            StreamEvent notice{StreamEventKind::WebSearchCompleted, "https://example.org/", "page", "web_fetch"};
            expect(StreamEventFromJson(ToJson(notice)).name == "web_fetch");
            auto denied = ParseResponse(ApiProtocol::AnthropicMessages, Json::parse(R"({"type":"message","id":"r","role":"assistant",
                "stop_reason":"end_turn","usage":{},"content":[{"type":"server_tool_use","id":"f","name":"web_fetch","input":{"url":"https://example.org/"}},
                {"type":"web_fetch_tool_result","tool_use_id":"f","content":{"type":"web_fetch_tool_result_error","error_code":"url_not_allowed"}},
                {"type":"text","text":"Unable to read"}]})"));
            expect(denied.searches.size() == 1_u && denied.searches[0].failed && denied.searches[0].operation == "web_fetch");
        };

        "agent can read a URL without granting search or sharing local context in the isolated request"_test = [] {
            Tool local{{"list_open_tabs","List tabs",{{"type","object"}}}, [](auto const&, auto) { return Json::array(); }};
            Options options{"alias", "none"};
            options.pages = PageAccess::DeepSeek;
            History history{{{MessageRole::User, "private draft"}, {MessageRole::Assistant, "Reviewed"}, {MessageRole::User, "Read https://example.org/"}}};
            unsigned requests = 0;
            auto send = [&](ModelRequest const& wire, auto, Progress const&) {
                ++requests;
                expect(!wire.webSearch);
                if (wire.pages != PageAccess::None) {
                    expect(wire.tools.empty() && wire.messages.size() == 2_u && PlainText(wire.messages.back()) == "https://example.org/");
                    auto fetched = Answer("Example");
                    fetched.searches.push_back({"f","https://example.org/",false,"web_fetch"});
                    fetched.citations.push_back({"Example", "https://example.org/"});
                    return fetched;
                }
                expect(wire.tools.size() == 2_u && wire.tools.back().name == "web_fetch");
                if (requests == 1) {
                    auto call = Answer("");
                    call.finish = FinishReason::ToolCalls;
                    call.message.toolCalls.push_back({"call","web_fetch",R"({"url":"https://example.org/"})"});
                    return call;
                }
                return Answer("An example page.");
            };
            auto answer = Run(history, options, std::span(&local,1), send, {}, {});
            expect(requests == 3_u && answer.activities.size() == 1_u && answer.activities.front().name == "web_fetch");
            expect(answer.sources.size() == 1_u && answer.sources.front().url == "https://example.org/");
        };

        "agent interleaves hosted searches and text once across streaming and the terminal snapshot"_test = [] {
            History history{{{MessageRole::User, "Find a source"}}};
            auto request = [](ModelRequest const&, std::stop_token, Progress const& show) {
                show(ProgressKind::TextDelta, "Before");
                show(ProgressKind::HostedSearch, R"({"id":"s1","target":"","done":false})");
                show(ProgressKind::HostedSearch, R"({"id":"s1","target":"example","done":true})");
                show(ProgressKind::TextDelta, "After");
                auto result = Answer("BeforeAfter");
                result.searches.push_back({"s1", "example", false});
                return result;
            };
            auto reply = Run(history, Options{"fixture"}, {}, request, {}, {});
            expect(reply.markdown == "BeforeAfter" && reply.activities.size() == 1_u);
            expect(reply.activities.front().target == "example" && !reply.activities.front().pending);
            expect(fatal(reply.steps.size() == 3_u));
            expect(reply.steps[0].text == 6_u && reply.steps[0].tools == 0_u);
            expect(reply.steps[1].text == 6_u && reply.steps[1].tools == 1_u);
            expect(reply.steps[2].text == 11_u && reply.steps[2].tools == 1_u);
        };

        "agent keeps local tools and selected reasoning when the search format requires an isolated query"_test = [] {
            Tool local{{"list_open_tabs","List tabs",{{"type","object"}}}, [](auto const&, auto) { return Json::array(); }};
            Options options{"proxy-alias", "none", WebSearchDialect::DeepSeek};
            options.lowestEffort = "none";
            options.contextTokens = 1'048'576;
            options.outputTokens = 100'000;
            History history{{{MessageRole::User, "A local private draft"}, {MessageRole::Assistant, "Reviewed"}, {MessageRole::User,"Find public docs"}}};
            unsigned requests = 0;
            auto request = [&](ModelRequest const& wire, auto, Progress const&) {
                ++requests;
                expect(wire.reasoning.effort == "none");
                if (wire.webSearch) {
                    expect(wire.maxOutputTokens == 100'000_u);
                    expect(wire.tools.empty() && wire.messages.size() == 2_u);
                    expect(PlainText(wire.messages.back()) == "public Python documentation");
                    auto result = Answer("Official docs.");
                    result.searches.push_back({"external", "Python", false});
                    result.citations.push_back({"Python", "https://docs.python.org/"});
                    return result;
                }
                expect(wire.tools.size() == 2_u && wire.tools.back().name == "web_search");
                if (requests == 1) {
                    auto result = Answer("");
                    result.finish = FinishReason::ToolCalls;
                    result.message.toolCalls.push_back({"s", "web_search", R"({"query":"public Python documentation"})"});
                    return result;
                }
                expect(PlainText(wire.messages.back()).find("https://docs.python.org/") != std::string::npos);
                return Answer("Docs");
            };
            auto turn = Run(history, options, std::span(&local, 1), request, {}, {});
            expect(requests == 3_u && turn.markdown == "Docs");
            expect(turn.sources.size() == 1_u && turn.sources.front().title == "Python");
            expect(turn.activities.size() == 1_u && !turn.activities.front().failed);
            options.effort = "high";
            auto together = [&](ModelRequest const& wire, auto, Progress const&) {
                expect(wire.webSearch && wire.tools.size() == 1_u && wire.reasoning.effort == "high");
                return Answer("Together");
            };
            expect(Run(history, options, std::span(&local, 1), together, {}, {}).markdown == "Together");
        };

        "agent only labels provider supplied summaries and requests no summarization"_test = [] {
            auto turn = [](bool withSummary) {
                History history{{{MessageRole::User, "Read"}}};
                auto request = [&](ModelRequest const& wire, auto, Progress const& show) {
                    expect(!wire.reasoning.summary);
                    show(ProgressKind::ReasoningDelta, "detailed reasoning");
                    if (withSummary) show(ProgressKind::SummaryDelta, "Upstream label");
                    show(ProgressKind::TextDelta, "Answer");
                    auto response = Answer("Answer");
                    response.message.reasoning.text = "detailed reasoning";
                    if (withSummary) response.message.reasoning.summary = "Upstream label";
                    return response;
                };
                return Run(history, Options{"fixture"}, {}, request, {}, {});
            };
            auto raw = turn(false), labeled = turn(true);
            expect(raw.reasoningSummaries.empty() && raw.reasoning == "detailed reasoning");
            expect(fatal(labeled.reasoningSummaries.size() == 1_u));
            expect(labeled.reasoningSummaries[0].offset == 0_u && labeled.reasoningSummaries[0].text == "Upstream label");
            expect(labeled.reasoning == raw.reasoning);
        };

        "agent uses a revised Responses message and executes only its final call once"_test = [] {
            History history{{{MessageRole::User, "Find the title"}}};
            int requests = 0, reads = 0;
            Tool read{{"read_document", "Read", Json::object()}, [&](Json const& input, std::stop_token) {
                ++reads;
                expect(input.at("line") == 2);
                return Json{{"text", "Title"}};
            }};
            auto request = [&](ModelRequest const& wire, std::stop_token, Progress const& emit) {
                StreamResponse stream(ApiProtocol::Responses);
                auto feed = [&](std::string_view chunk) {
                    for (auto const& event : stream.Feed(chunk))
                        if (event.kind == StreamEventKind::TextDelta) emit(ProgressKind::TextDelta, event.text);
                };
                if (++requests == 1) {
                    feed(R"(data: {"type":"response.output_text.delta","output_index":0,"content_index":0,"delta":"Checking line one."})" "\n\n"
                         R"(data: {"type":"response.output_item.done","output_index":1,"item":{"type":"function_call","call_id":"c","name":"read_document","arguments":"{\"line\":1}"}})" "\n\n");
                    expect(reads == 0);
                    feed(R"(data: {"type":"response.completed","response":{"status":"completed","output":[{"type":"message","content":[{"type":"output_text","text":"Checking line two."}]},{"type":"function_call","call_id":"c","name":"read_document","arguments":"{\"line\":2}"}]}})" "\n\n");
                } else {
                    expect(reads == 1 && requests == 2);
                    auto body = BuildRequest(ApiProtocol::Responses, wire);
                    auto const& input = body.at("input");
                    expect(fatal(input.size() >= 3_u));
                    expect(input[input.size() - 3]["content"][0]["text"] == "Checking line two.");
                    expect(input[input.size() - 2]["arguments"] == R"({"line":2})");
                    expect(input.back()["call_id"] == "c");
                    feed(R"(data: {"type":"response.output_text.delta","delta":"An early draft."})" "\n\n"
                         R"(data: {"type":"response.completed","response":{"status":"completed","output":[{"type":"message","content":[{"type":"output_text","text":"Title"}]}]}})" "\n\n");
                }
                return stream.Finish();
            };
            auto turn = Run(history, Options{"fixture"}, std::span(&read, 1), request, {}, {});
            expect(reads == 1 && requests == 2 && turn.activities.size() == 1_u);
            expect(turn.markdown == "Checking line two.\n\nTitle");
        };

        "agent receives live hosted search lifecycle from Responses and Messages"_test = [] {
            auto responses = CreateStreamDecoder(ApiProtocol::Responses);
            auto added = responses->OnEvent({"response.output_item.added",
                R"({"output_index":0,"item":{"id":"s","type":"web_search_call","status":"in_progress"}})"});
            auto done = responses->OnEvent({"response.output_item.done",
                R"({"output_index":0,"item":{"id":"s","type":"web_search_call","status":"completed","action":{"query":"reading"}}})"});
            expect(fatal(added.size() == 1_u && done.size() == 1_u));
            expect(added.front().kind == StreamEventKind::WebSearchStarted && added.front().callId == "s");
            expect(done.front().kind == StreamEventKind::WebSearchCompleted && done.front().text == "reading");
            auto messages = CreateStreamDecoder(ApiProtocol::AnthropicMessages);
            messages->OnEvent({"message_start", R"({"message":{"id":"m","type":"message","role":"assistant"}})"});
            auto started = messages->OnEvent({"content_block_start", R"({"index":0,"content_block":{
                "id":"s","type":"server_tool_use","name":"web_search","input":{"query":"reading"}}})"});
            messages->OnEvent({"content_block_stop", R"({"index":0})"});
            auto failed = messages->OnEvent({"content_block_start", R"({"index":1,"content_block":{
                "type":"web_search_tool_result","tool_use_id":"s","content":{"type":"web_search_tool_result_error"}}})"});
            expect(fatal(started.size() == 1_u && failed.size() == 1_u));
            expect(started.front().kind == StreamEventKind::WebSearchStarted && started.front().text == "reading");
            expect(failed.front().kind == StreamEventKind::WebSearchFailed && failed.front().callId == "s");
        };

        "agent reads Chat Completions hosted search events, citations and replay"_test = [] {
            auto chat = CreateStreamDecoder(ApiProtocol::ChatCompletions);
            Json call{{"id","srv-search"},{"type","deepseek_web_search"},{"action",{{"queries",{"public docs","updates"}}}}};
            auto chunk = [](Json choice) {
                choice["index"] = 0;
                return SseEvent{{}, Json{{"choices",Json::array({std::move(choice)})}}.dump()};
            };
            auto event = [&](char const* type) {
                return chat->OnEvent(chunk({{"delta",Json::object()},
                    {"server_tool_event",{{"type",type},{"step",0},{"call",call}}}}));
            };
            auto start = event("call_started");
            call["status"] = "completed";
            auto done = event("call_completed");
            expect(fatal(start.size() == 1_u && done.size() == 1_u));
            expect(start.front().text == "public docs · updates" && start.front().kind == StreamEventKind::WebSearchStarted);
            expect(done.front().kind == StreamEventKind::WebSearchCompleted);
            Json item{{"type","url_citation"},{"url_citation",{{"url","https://example.test/source"},{"title","Source"}}}};
            Json steps = Json::array({{{"calls",Json::array({call})}}});
            Json message{{"role","assistant"},{"content","Answer"},{"server_tool_calls",steps},{"annotations",{item,item}}};
            chat->OnEvent(chunk({{"delta",message},{"finish_reason","stop"}}));
            chat->OnEvent({{}, "[DONE]"});
            Json full{{"choices",Json::array({{{"index",0},{"message",message},{"finish_reason","stop"}}})}};
            for (auto result : {chat->Finish(), ParseResponse(ApiProtocol::ChatCompletions, full)}) {
                expect(fatal(result.searches.size() == 1_u && result.citations.size() == 1_u));
                expect(result.searches.front().id == "srv-search" && !result.searches.front().failed);
                expect(result.citations.front().url == "https://example.test/source");
                ModelRequest next;
                next.model = "fixture";
                next.messages.push_back(result.message);
                expect(BuildRequest(ApiProtocol::ChatCompletions, next)["messages"][0]["server_tool_calls"] == steps);
            }
        };

        "agent preserves partial streamed text and tool steps after interruption"_test = [] {
            History history{{{MessageRole::User, "Read my note"}}};
            Entry partial{MessageRole::Assistant};
            int steps = 0;
            auto request = [&](ModelRequest const&, std::stop_token, Progress const& show) -> ModelResult {
                if (++steps == 1) {
                    ModelResult result;
                    result.finish = FinishReason::ToolCalls;
                    result.message.toolCalls = {{"call", "read_document", "{}"}};
                    return result;
                }
                show(ProgressKind::ReasoningDelta, "Retrieved a source");
                show(ProgressKind::TextDelta, "First paragraph");
                throw std::runtime_error("Disconnected");
            };
            expect(throws([&] { Run(history, Options{"fixture"}, {}, request, {}, {}, &partial); }));
            expect(partial.markdown == "First paragraph" && partial.reasoning == "Retrieved a source");
            expect(!partial.steps.empty() && partial.steps.back().text == partial.markdown.size() && partial.activities.size() == 1_u);
        };

        "agent replays a hosted Anthropic search pause without dispatching a local function"_test = [] {
            History history{{{MessageRole::User, "Look it up"}}};
            auto response = Json::parse(R"({"type":"message","role":"assistant","id":"m","stop_reason":"pause_turn",
                "usage":{"output_tokens":100},"content":[{"type":"server_tool_use","name":"web_search","id":"server-use","input":{"query":"example"}},
                {"type":"web_search_tool_result","tool_use_id":"server-use","content":[]}]})");
            auto steps = 0;
            auto request = [&](ModelRequest const& wire, std::stop_token, Progress const&) {
                if (++steps == 1) return ParseResponse(ApiProtocol::AnthropicMessages, response);
                auto replay = BuildRequest(ApiProtocol::AnthropicMessages, wire);
                expect(replay["messages"].back()["content"] == response["content"]);
                expect(replay["tools"].size() == 1_u);
                return Answer("Search finished");
            };
            auto reply = Run(history, Options{"fixture", {}, WebSearchDialect::Standard}, {}, request, {}, {});
            expect(reply.markdown == "Search finished");
            expect(reply.activities.size() == 1_u && reply.activities.front().detail == "example");
            expect(steps == 2_i);
        };
    };
}
