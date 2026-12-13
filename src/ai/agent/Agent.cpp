module folia.ai.agent;
import std;
import folia.ai.agent.context;
import folia.ai.agent.hosted_tools;
import folia.ai.agent.tool_output;
import folia.ai.providers;

namespace folia::ai::agent {
    Json EncodeEditReceipt(EditReceipt const& edit) {
        return {{"rejected", edit.rejected}, {"proposed", edit.proposed}, {"addedLines", edit.addedLines},
                {"removedLines", edit.removedLines}, {"link", edit.link}};
    }

    EditReceipt DecodeEditReceipt(Json const& value) {
        return {value.value("rejected", false), value.value("addedLines", std::size_t{}),
                value.value("removedLines", std::size_t{}), value.value("link", ""), value.value("proposed", false)};
    }

    namespace {
        Message Text(MessageRole role, std::string text) {
            Message message;
            message.role = role;
            message.content.push_back({ContentKind::Text, std::move(text)});
            return message;
        }

        void CheckStop(std::stop_token stop) {
            if (stop.stop_requested()) throw std::runtime_error("Cancelled");
        }

        Json InvokeTool(Tool const* tool, Json const& args, std::stop_token stop) {
            if (!tool) return {{"error", "Tool unavailable in this conversation"}};
            try {
                return tool->invoke(args, stop);
            } catch (std::exception const&) {
                return {{"error", "Tool could not complete the requested operation"}};
            }
        }

        std::string ToolTarget(Tool const* tool, Json const& args) {
            if (tool && tool->target) {
                // An ill-typed argument must reach the tool's validation and
                // correction path even if the display label cannot be resolved.
                try { return tool->target(args); }
                catch (std::exception const&) {}
            }
            if (auto path = args.find("path"); path != args.end() && path->is_string()) return path->get<std::string>();
            if (auto id = args.find("id"); id != args.end() && id->is_number_unsigned()) return "#" + id->dump();
            if (auto title = args.find("title"); title != args.end() && title->is_string()) return title->get<std::string>();
            return {};
        }

        std::string DraftKey(std::string name) {
            for (auto& ch : name)
                if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + ('a' - 'A'));
            return name;
        }

        // A tool schema is guidance to the provider, not an authorization
        // boundary. Check the current turn again for every call, including
        // calls already in the same batch as a declined edit.
        struct EditDecisions {
            using Target = std::pair<std::string, std::string>;
            struct Document {
                std::size_t id;
                bool proposed;
            };
            struct Change {
                Json arguments;
                Document document;
            };
            bool recovering = false;
            bool rejected = false;
            std::map<Target, Change> lastChange;
            std::map<std::string, Document> drafts;

            void Record(Target target, Json args, Json const& result, bool proposed) {
                Document doc{result.value("id", std::size_t{}), proposed};
                // Workspace paths and tab IDs can refer to the same document.
                // Its latest change supersedes both spellings. Withdrawing an
                // entire new draft also retires its ID and frees its name.
                if (doc.id)
                    std::erase_if(lastChange, [&](auto const& item) { return item.second.document.id == doc.id; });
                if (proposed && result.value("withdrawn", false)) {
                    if (doc.id) std::erase_if(drafts, [&](auto const& item) { return item.second.id == doc.id; });
                } else if (target.first == "create_document") {
                    drafts.emplace(DraftKey(target.second), doc);
                    drafts.emplace(DraftKey(result.value("title", target.second)), doc);
                } else lastChange.insert_or_assign(std::move(target), Change{std::move(args), doc});
            }
        };

        Json InvokeEdit(Tool const& tool, Json args, std::stop_token stop,
                        EditDecisions& decisions, ToolActivity& activity) {
            if (decisions.recovering)
                return {{"error", "This retry is read-only. Further edits require a new user message."}};
            if (decisions.rejected)
                return {{"error", "The user already rejected an edit. No more changes until a new user message."}};
            // A different successful edit can make an earlier replacement
            // meaningful again. A created draft keeps its name for the turn.
            if (activity.name == "create_document") {
                auto draft = decisions.drafts.find(DraftKey(activity.target));
                if (draft != decisions.drafts.end())
                    return {{"error", draft->second.proposed ?
                        "This draft was already proposed. Use its returned ID to read and refine the proposal." :
                        "This draft was already created. Read and edit its existing tab instead."}};
            }
            auto key = std::pair{activity.name, activity.target};
            auto previous = decisions.lastChange.find(key);
            if (previous != decisions.lastChange.end() && previous->second.arguments == args)
                return {{"error", previous->second.document.proposed ?
                    "This change was already proposed. Read the current version before continuing." :
                    "This change was already applied. Read the current document before continuing."}};
            auto result = InvokeTool(&tool, args, stop);
            const auto status = result.value("status", "");
            const bool rejected = status == "rejected";
            const bool proposed = status == "proposed";
            if (rejected || ((proposed || status == "applied") && !result.contains("error"))) {
                if (rejected) decisions.rejected = true;
                else decisions.Record(std::move(key), std::move(args), result, proposed);
                activity.edit = EditReceipt{rejected, result.value("added_lines", std::size_t{}),
                    result.value("removed_lines", std::size_t{}), result.value("link", ""), proposed};
                if (rejected && !result.contains("error")) result["error"] = "The user rejected this change.";
            }
            // The local review excerpt belongs only to the transcript. Avoid
            // sending another copy of the user's content to the model.
            if (auto preview = result.find("preview"); preview != result.end()) {
                if (preview->is_string()) activity.detail = std::move(preview->get_ref<std::string&>());
                result.erase(preview);
            }
            return result;
        }
    }

    Entry Run(History& history, Options const& options, std::span<Tool const> tools,
              Request const& request, Progress const& progress, std::stop_token stop, Entry* partial) {
        CheckStop(stop);
        auto wire = options.MakeRequest(options.effort);
        wire.cacheSession = options.cacheSession;

        Entry owned{MessageRole::Assistant};
        auto& reply = partial ? *partial : owned;
        std::vector<Tool> combined;
        if (NeedsIsolatedWebRequest(options, tools)) {
            combined.assign(tools.begin(), tools.end());
            if (options.webSearch) combined.push_back(PublicWebTool(WebTask::Search, options, request, reply.sources));
            if (options.pages != PageAccess::None) combined.push_back(PublicWebTool(WebTask::ReadPage, options, request, reply.sources));
            tools = combined;
        } else {
            wire.webSearch = options.webSearch.has_value();
            wire.pages = options.pages;
        }
        EditDecisions decisions{.recovering = RecoveringDocumentActions(history)};
        for (auto const& tool : tools)
            if (!decisions.recovering || !IsDocumentEditTool(tool.definition.name))
                wire.tools.push_back(tool.definition);
        auto boundary = [&] { return StepEnd{reply.markdown.size(), reply.reasoning.size(), reply.activities.size()}; };
        auto notify = [&](ProgressKind kind, std::string_view value) {
            if (kind == ProgressKind::Compacting || kind == ProgressKind::Retrying) {
                auto marker = boundary();
                marker.notice = kind == ProgressKind::Compacting ? StepEnd::Notice::Compaction : StepEnd::Notice::Retry;
                if (kind == ProgressKind::Retrying) std::from_chars(value.data(), value.data() + value.size(), marker.attempt);
                reply.steps.push_back(marker);
            }
            if (progress) progress(kind, value);
        };
        wire.messages = ProjectHistory(history, options, wire.tools);
        auto historySize = wire.messages.size();
        ToolReceipts toolReceipts;
        for (;;) {
            CheckStop(stop);
            FitContext(wire, historySize, toolReceipts, history, options, request, notify, stop);
            if (progress) progress(ProgressKind::StepStarted, {});
            const auto textStart = reply.markdown.size(), reasoningStart = reply.reasoning.size();
            const auto firstMarker = reply.steps.size();
            auto lastKind = ProgressKind::StepStarted;
            std::size_t thoughtOffset = reasoningStart;
            std::optional<bool> bodyIsSummary;
            std::string streamedSummary;
            auto append = [&](ProgressKind kind, std::string_view value) {
                if (value.empty()) return;
                const bool text = kind == ProgressKind::TextDelta;
                auto& buffer = text ? reply.markdown : reply.reasoning;
                auto start = text ? textStart : reasoningStart;
                if (!text && lastKind != kind) thoughtOffset = buffer.size();
                if (start && buffer.size() == start) buffer += "\n\n";
                buffer.append(value);
                if (lastKind == kind && !reply.steps.empty() && reply.steps.back().notice == StepEnd::Notice::None)
                    reply.steps.back() = boundary();
                else reply.steps.push_back(boundary());
                lastKind = kind;
            };
            std::map<std::string, std::size_t> searches;
            auto hostedSearch = [&](Json update) {
                auto id = update.at("id").get<std::string>();
                auto [it, inserted] = searches.try_emplace(id, reply.activities.size());
                if (inserted) {
                    reply.activities.push_back({"web_search", {}, false, {}, true});
                    reply.steps.push_back(boundary());
                    lastKind = ProgressKind::HostedSearch;
                }
                auto& activity = reply.activities[it->second];
                auto operation = update.value("operation", "");
                const bool changedAction = !operation.empty() && activity.name != operation;
                if (changedAction) activity.name = std::move(operation);
                update["operation"] = activity.name;
                auto target = update.value("target", "");
                const bool changedTarget = !target.empty() && activity.target != target;
                if (!target.empty()) activity.target = std::move(target);
                else update["target"] = activity.target;
                bool done = update.value("done", false), failed = update.value("failed", false);
                if (!inserted && !changedAction && !changedTarget && !activity.pending && activity.failed == failed) return;
                activity.pending = !done;
                activity.failed = failed;
                if (done) activity.detail = activity.target;
                if (progress) progress(ProgressKind::HostedSearch, update.dump());
            };
            constexpr std::size_t captionBytes = 384;
            auto caption = [&](std::string_view summary) {
                auto count = (std::min)(captionBytes, summary.size());
                while (count && count < summary.size() && (static_cast<unsigned char>(summary[count]) & 0xC0) == 0x80) --count;
                summary = summary.substr(0, count);
                if (summary.empty()) return;
                auto& captions = reply.reasoningSummaries;
                if (captions.empty() || captions.back().offset != thoughtOffset) captions.push_back({thoughtOffset, {}});
                if (captions.back().text == summary) return;
                captions.back().text = summary;
                if (progress) progress(ProgressKind::ReasoningSummary, summary);
            };
            auto stream = [&](ProgressKind kind, std::string_view value) {
                if (kind == ProgressKind::SummaryDelta || kind == ProgressKind::ReasoningDelta) {
                    if (value.empty()) return;
                    bool summary = kind == ProgressKind::SummaryDelta;
                    if (!bodyIsSummary) bodyIsSummary = summary;
                    if (*bodyIsSummary == summary) {
                        append(ProgressKind::ReasoningDelta, value);
                        notify(ProgressKind::ReasoningDelta, value);
                    }
                    if (summary && streamedSummary.size() < captionBytes) {
                        streamedSummary.append(value);
                        caption(streamedSummary);
                    }
                    return;
                }
                if (kind == ProgressKind::HostedSearch) { hostedSearch(Json::parse(value)); return; }
                if (kind == ProgressKind::TextDelta) append(kind, value);
                notify(kind, value);
            };
            ModelResult result;
            try {
                result = request(wire, stop, stream);
            } catch (ContextWindowExceeded const&) {
                CheckStop(stop);
                if (!FitContext(wire, historySize, toolReceipts, history, options, request, notify, stop, true)) throw;
                result = request(wire, stop, stream);
            }
            CheckStop(stop);
            ValidateResult(result);
            auto finishLane = [&](bool text, std::string_view final) {
                if (final.empty()) return;
                auto& buffer = text ? reply.markdown : reply.reasoning;
                auto start = text ? textStart : reasoningStart;
                auto deltaKind = text ? ProgressKind::TextDelta : ProgressKind::ReasoningDelta;
                auto already = buffer.size() == start ? std::string_view{} :
                    std::string_view(buffer).substr(start + (start ? 2 : 0));
                if (final.starts_with(already)) append(deltaKind, final.substr(already.size()));
                else {
                    // A terminal provider snapshot can revise its streamed preview.
                    auto prefix = start + (start ? 2 : 0);
                    buffer.replace(prefix, buffer.size() - prefix, final);
                    for (auto& marker : std::span(reply.steps).subspan(firstMarker)) {
                        auto& end = text ? marker.text : marker.reasoning;
                        end = std::min(end, buffer.size());
                    }
                    reply.steps.push_back(boundary());
                }
                if (progress) progress(text ? ProgressKind::TextSnapshot : ProgressKind::ReasoningSnapshot, final);
            };
            reply.usage = result.usage;
            if (progress && result.usage.inputTokens)
                progress(ProgressKind::InputUsage, std::to_string(*result.usage.inputTokens));
            for (auto const& search : result.searches)
                hostedSearch(Json{{"id", search.id}, {"target", search.target}, {"operation", search.operation}, {"done", true}, {"failed", search.failed}});
            auto const& reasoning = result.message.reasoning;
            finishLane(false, bodyIsSummary.value_or(reasoning.text.empty()) ? reasoning.summary : reasoning.text);
            if (!reasoning.summary.empty() && reasoning.summary != streamedSummary) caption(reasoning.summary);
            finishLane(true, PlainText(result.message));
            for (auto const& citation : result.citations)
                if (reply.sources.size() < 32 && std::ranges::find(reply.sources, citation.url, &Source::url) == reply.sources.end())
                    reply.sources.push_back({citation.title, citation.url});
            if (result.finish == FinishReason::Continue) {
                wire.messages.push_back(std::move(result.message));
                continue;
            }
            if (result.finish != FinishReason::ToolCalls) {
                reply.outputLimit = result.finish == FinishReason::Truncated;
                if (reply.markdown.empty() && !reply.outputLimit) throw std::runtime_error("The service returned no answer");
                return std::move(reply);
            }
            for (auto const& call : result.message.toolCalls)
                if (!toolReceipts.try_emplace(call.id).second)
                    throw ProtocolError("The service reused a tool call ID");
            auto batch = result.message.toolCalls;
            wire.messages.push_back(std::move(result.message));
            for (auto const& call : batch) {
                CheckStop(stop);
                auto args = Json::parse(call.arguments);
                ToolActivity activity{call.name};
                auto it = std::ranges::find(tools, call.name, [](Tool const& t) -> auto const& { return t.definition.name; });
                auto descriptor = it == tools.end() ? nullptr : &*it;
                activity.target = ToolTarget(descriptor, args);
                if (auto query = args.find("query"); !IsDocumentEditTool(call.name) && query != args.end() && query->is_string())
                    activity.target += (activity.target.empty() ? "" : " · ") + query->get<std::string>();
                auto description = call.name + " " + activity.target;
                if (progress) progress(ProgressKind::Reading, description);
                CheckStop(stop);
                auto output = FormatToolOutput(descriptor && IsDocumentEditTool(call.name)
                    ? InvokeEdit(*descriptor, std::move(args), stop, decisions, activity)
                    : InvokeTool(descriptor, args, stop));
                auto receipt = Text(MessageRole::Tool, std::move(output.text));
                receipt.toolCallId = call.id;
                toolReceipts.at(call.id) = std::move(output.retained);
                activity.failed = output.failed;
                if (!activity.edit) activity.detail = std::move(output.preview);
                // A completed edit must survive a cancelled or failed progress
                // callback. Record it before reporting to the UI.
                reply.activities.push_back(std::move(activity));
                reply.steps.push_back(boundary());
                if (progress) {
                    auto const& recorded = reply.activities.back();
                    Json event{{"action", description}, {"failed", recorded.failed}, {"detail", recorded.detail}};
                    if (recorded.edit) event["edit"] = EncodeEditReceipt(*recorded.edit);
                    progress(ProgressKind::ToolResult, event.dump());
                }
                wire.messages.push_back(std::move(receipt));
            }
            if (decisions.rejected)
                std::erase_if(wire.tools, [](auto const& tool) { return IsDocumentEditTool(tool.name); });
        }
    }
}
