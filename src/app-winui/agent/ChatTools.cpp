#include "pch.h"
#include "agent/ChatDocumentTools.h"
#include "agent/ChatWorkspace.h"
#include "agent/ChatWorkspaceSearch.h"
#include "storage/RecordId.h"
#include "workspace/WorkspaceFileKind.h"
#include <wil/resource.h>

import folia.ai.agent.search_query;

namespace winrt::Folia::chat {
    using folia::ai::Json;
    using folia::ai::agent::Tool;

    namespace {
        constexpr std::size_t pageBytes = 3'000;

        Json Error(char const* message) { return {{"error", message}}; }

        std::size_t Offset(Json const& args) {
            auto offset = args.value("offset", std::int64_t{});
            if (offset < 0 || std::cmp_greater(offset, (std::numeric_limits<std::size_t>::max)())) throw std::out_of_range("offset");
            return static_cast<std::size_t>(offset);
        }

        bool IsUtf8Text(std::string_view bytes) {
            if (bytes.empty()) return true;
            return !bytes.contains('\0') && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(),
                static_cast<int>(bytes.size()), nullptr, 0) != 0;
        }

        // Look at the first byte after the requested range. A chunk ending
        // mid-scalar leaves that entire character for the following read.
        std::size_t Utf8Boundary(std::string_view text, std::size_t limit) {
            if (limit >= text.size()) return text.size();
            while (limit && (static_cast<unsigned char>(text[limit]) & 0xc0) == 0x80) --limit;
            return limit;
        }

        Json Page(std::string_view text, std::size_t offset, bool more = false) {
            if (offset > text.size()) return Error("Offset outside source");
            auto remaining = text.substr(offset);
            auto chunk = remaining.substr(0, Utf8Boundary(remaining, pageBytes));
            if ((!remaining.empty() && chunk.empty()) || !IsUtf8Text(chunk)) return Error("Only UTF-8 text is supported");
            auto end = offset + chunk.size();
            Json result{{"text", std::string(chunk)}};
            result["next_offset"] = end < text.size() || more ? Json(end) : Json(nullptr);
            return result;
        }

        // Search byte offsets are directly usable by both read tools. Keep enough overlap
        // for matches and snippets spanning I/O chunks, including multi-byte characters.
        template<class Read>
        Json Search(Json const& args, std::size_t size, Read read, std::stop_token stop) {
            auto parsed = folia::ai::agent::ReadSearchQuery(args);
            if (!parsed) return {{"error", parsed.error()}};
            auto query = *parsed;
            if (query.empty() || query.size() > 512) return Error("Use a literal query of 1 to 512 UTF-8 bytes");
            auto pos = Offset(args);
            if (pos > size) return Error("Offset outside source");
            Json hits = Json::array();
            auto end = pos + (std::min)(size - pos, std::size_t{8 * 1024 * 1024});
            while (pos < end && !stop.stop_requested()) {
                auto length = (std::min)(end - pos, std::size_t{64 * 1024});
                const bool lastChunk = length == end - pos;
                const auto overlap = length + query.size() + 96;
                auto bytes = read(pos, (std::min)(size - pos, overlap + 1));
                if (bytes.size() < length) return Error("Document changed during search");
                std::string_view text(bytes);
                text = text.substr(0, Utf8Boundary(text, overlap));
                if (text.size() < length || !IsUtf8Text(text)) return Error("Only UTF-8 text is supported");
                const auto consumed = Utf8Boundary(text, length);
                if (!consumed) break;
                for (auto at = text.find(query); at < consumed; at = text.find(query, at + query.size())) {
                    auto first = at > 72 ? at - 72 : 0;
                    while (first < at && (static_cast<unsigned char>(text[first]) & 0xc0) == 0x80) ++first;
                    auto last = Utf8Boundary(text, at + query.size() + 88);
                    hits.push_back({{"offset", pos + at}, {"snippet", std::string(text.substr(first, last - first))}});
                    if (hits.size() == 12) {
                        auto next = pos + at + query.size();
                        return {{"matches", hits}, {"next_offset", next < size ? Json(next) : Json(nullptr)}};
                    }
                }
                pos += consumed;
                if (lastChunk) break;
            }
            return {{"matches", hits}, {"next_offset", pos < size ? Json(pos) : Json(nullptr)}};
        }

        Json ReadFilePage(ChatWorkspace::File const& file, Json const& args) {
            auto offset = Offset(args);
            if (offset > file.Size()) return Error("Offset outside file");
            auto bytes = file.Read(offset, pageBytes + 4);
            auto page = Page(bytes, 0, offset + bytes.size() < file.Size());
            if (auto next = page.find("next_offset"); next != page.end() && !next->is_null())
                *next = offset + next->get<std::size_t>();
            return page;
        }

        Json EditsSchema() {
            Json item{{"type", "object"}, {"additionalProperties", false}, {"required", {"old_text", "new_text"}},
                {"properties", {
                    {"old_text", {{"type", "string"}, {"description", "Unique exact Markdown, including markers, whitespace and context. Empty only for an empty document."}}},
                    {"new_text", {{"type", "string"}, {"description", "Literal replacement Markdown. Use an empty string for deletion."}}}
                }}};
            return {{"type", "array"}, {"items", std::move(item)}, {"minItems", 1},
                {"description", "Non-overlapping replacements against the same original. Escape literal backslashes in JSON."}};
        }

        // The worker invokes tools serially. Any proposed or applied edit invalidates the
        // pending workspace search page, which may contain pre-edit excerpts.
        auto WriteAction(std::shared_ptr<ChatWorkspaceSearch> search, std::stop_source grant, decltype(Tool::invoke) action) {
            return [search, grant, action = std::move(action)](Json const& args, std::stop_token stop) -> Json {
                if (stop.stop_requested()) return Error("Cancelled");
                if (grant.stop_requested()) return Error("The chat moved. Ask the user to start a new turn to edit.");
                // Stopping generation cancels this operation, not the window's
                // edit grant or proposals already placed in the review queue.
                std::stop_source operation;
                auto cancel = [&] { operation.request_stop(); };
                std::stop_callback user(stop, cancel);
                std::stop_callback moved(grant.get_token(), cancel);
                try {
                    auto result = action(args, operation.get_token());
                    auto status = result.value("status", "");
                    if (status == "applied" || status == "proposed") *search = {};
                    return result;
                } catch (Json::exception const&) {
                    return Error("Check the document tool arguments and types.");
                } catch (std::invalid_argument const& e) {
                    return Error(e.what());
                } catch (std::runtime_error const& e) {
                    return Error(e.what());
                } catch (hresult_error const&) {
                    return Error("The editor could not open or change this document.");
                }
            };
        }

        std::size_t TabId(Json const& args) {
            auto const& id = args.at("id");
            if (!id.is_number_integer() || id <= 0) throw std::invalid_argument("Use an ID from list_open_tabs.");
            return id.get<std::size_t>();
        }

        Tool Define(char const* name, char const* description, Json properties, Json required, decltype(Tool::invoke) invoke) {
            return {{name, description, {{"type", "object"}, {"properties", std::move(properties)},
                       {"required", std::move(required)}, {"additionalProperties", false}}}, std::move(invoke)};
        }
    }

    std::optional<ReferenceTarget> ResolveDocumentLink(std::string_view link, std::span<const folia::ai::agent::DocumentReference> docs) {
        if (!link.starts_with("folia-doc:")) return {};
        link.remove_prefix(10);
        auto split = link.find('#');
        auto number = [](std::string_view text, std::size_t& result) {
            auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), result);
            return error == std::errc{} && end == text.data() + text.size();
        };
        auto token = link.substr(0, split);
        if (token.size() != 32) return {};
        auto doc = std::ranges::find(docs, token, &folia::ai::agent::DocumentReference::token);
        if (doc == docs.end()) return {};
        EditorSourceLocation location;
        if (split != link.npos) {
            auto fragment = link.substr(split + 1);
            if (fragment.empty() || !number(fragment.substr(1), location.value)) return {};
            if (fragment.front() == 'L' && location.value) location.kind = EditorSourceLocation::Kind::Line;
            else if (fragment.front() == 'B') location.kind = EditorSourceLocation::Kind::Utf8Byte;
            else return {};
        }
        return ReferenceTarget{*doc, location};
    }

    std::vector<Tool> MakeTools(std::optional<std::vector<OpenTab>> tabs, std::filesystem::path const& folder, OnReference onReference,
        DocumentTools edits) {
        using Ref = folia::ai::agent::DocumentReference;
        auto docs = std::make_shared<std::vector<Ref>>();
        auto link = [docs, onReference](Ref const& doc) {
            auto where = std::ranges::find_if(*docs, [&](auto const& saved) {
                return saved.tabKey == doc.tabKey && saved.path == doc.path;
            });
            if (where == docs->end()) {
                docs->push_back(doc);
                where = std::prev(docs->end());
                where->token = records::NewId();
                if (onReference) onReference(*where);
            }
            return "folia-doc:" + where->token;
        };
        auto cited = [](Json value, std::string const& uri, std::size_t offset) {
            if (value.contains("error")) return value;
            value["link"] = offset ? uri + "#B" + std::to_string(offset) : uri;
            if (auto hits = value.find("matches"); hits != value.end())
                for (auto& hit : *hits) hit["link"] = uri + "#B" + hit.at("offset").dump();
            return value;
        };
        std::vector<Tool> tools;
        Json offset{{"type", "integer"}, {"description", "Omit for the first page. Use next_offset for the next page."}};
        const bool editing = bool(edits.submit);
        const bool staging = editing && bool(edits.stageDocument);
        auto grant = edits.grant;
        auto documents = std::make_shared<TurnDocuments>(tabs ? std::move(*tabs) : std::vector<OpenTab>{}, std::move(edits), link);
        auto workspace = folder.empty() ? nullptr : std::make_shared<ChatWorkspace>(folder);
        documents->Restore([&](auto const& path) { return workspace && workspace->Allows(path); });
        auto recursive = std::make_shared<ChatWorkspaceSearch>();
        auto readTab = [documents, link, cited](std::size_t id, Json const& args, std::stop_token stop, bool search) {
            auto const& snapshot = documents->Read(id, stop);
            std::string_view text(snapshot.text);
            auto result = search
                ? Search(args, text.size(), [text](auto at, auto length) { return text.substr(at, length); }, stop)
                : Page(text, Offset(args));
            if (result.contains("error")) return result;
            if (documents->Proposed(id)) {
                // The offsets refer to an uncommitted draft. Real document
                // links would take the reader to a different passage.
                result["proposed"] = true;
                result["id"] = id;
                if (!search || !result.at("matches").empty()) documents->Observe(id);
                if (search) for (auto& match : result.at("matches")) {
                    match["proposed"] = true;
                    match["id"] = id;
                }
                return result;
            }
            if (search && result.at("matches").empty()) return result;
            documents->Observe(id);
            return cited(std::move(result), link(documents->Tabs()[id - 1].document), search ? 0 : Offset(args));
        };
        if (tabs || staging) {
            Json id{{"type", "integer"}, {"minimum", 1}};
            tools.push_back(Define("list_open_tabs", "List accessible Folia Markdown tabs and drafts for this turn. Supply offset to continue.",
                {{"offset", offset}}, Json::array(), [documents, link](auto const& args, auto) {
                    Json items = Json::array();
                    auto tabs = documents->Tabs();
                    auto index = Offset(args);
                    for (; index < tabs.size() && items.size() < 32; ++index) {
                        auto const& tab = tabs[index];
                        if (tab.title.empty() && !tab.read) continue;
                        bool proposed = documents->Proposed(index + 1);
                        Json item{{"id", index + 1}, {"title", tab.title}, {"readable", proposed || bool(tab.read)}};
                        if (proposed) item["proposed"] = true;
                        else item["link"] = link(tab.document);
                        items.push_back(std::move(item));
                    }
                    return Json{{"tabs", items}, {"next_offset", index < tabs.size() ? Json(index) : Json(nullptr)}};
                }));
            tools.push_back(Define("read_open_tab", "Read Markdown at a UTF-8 byte offset, including unsaved edits.",
                {{"id", id}, {"offset", offset}}, Json::array({"id"}), [readTab](Json const& args, auto stop) {
                    return readTab(TabId(args), args, stop, false);
                }));
            auto search = folia::ai::agent::SearchQueryProperties();
            search["id"] = id;
            search["offset"] = offset;
            tools.push_back(Define("search_open_tab", "Find literal text throughout an open document. Matches include snippets and byte offsets for read_open_tab.",
                std::move(search), Json::array({"id", "query"}), [readTab](Json const& args, auto stop) {
                    return readTab(TabId(args), args, stop, true);
                }));
            tools.push_back(Define("outline_open_tab", "List parsed Markdown headings and levels. Search a heading to locate its section.",
                {{"id", id}, {"offset", offset}}, Json::array({"id"}), [documents, link](Json const& args, auto stop) {
                    auto tab = TabId(args);
                    if (documents->Proposed(tab))
                        return Error("This proposal has no rendered outline yet. Read or search its proposed content.");
                    auto const& outline = documents->Read(tab, stop).outline;
                    Json items = Json::array();
                    auto index = Offset(args);
                    for (; index < outline.size() && items.size() < 32; ++index) {
                        auto const& [level, heading] = outline[index];
                        auto length = (std::min)(heading.size(), std::size_t{192});
                        while (length < heading.size() && length && (static_cast<unsigned char>(heading[length]) & 0xc0) == 0x80) --length;
                        items.push_back({{"level", level}, {"heading", heading.substr(0, length)}});
                    }
                    return Json{{"headings", items}, {"link", link(documents->Tabs()[tab - 1].document)},
                        {"next_offset", index < outline.size() ? Json(index) : Json(nullptr)}};
                }));
            if (editing) {
                tools.push_back(Define("edit_open_tab", "Submit one exact batch against the latest tab or proposed draft. Only status applied changes a real tab.",
                    {{"id", id}, {"edits", EditsSchema()}}, Json::array({"id", "edits"}),
                    WriteAction(recursive, grant, [documents](Json const& args, auto stop) {
                        return documents->Edit(TabId(args), args, stop);
                    })));
            }
            for (auto& tool : tools) tool.target = [documents](Json const& args) {
                auto id = args.value("id", std::int64_t{});
                auto tabs = documents->Tabs();
                return id > 0 && std::cmp_less_equal(id, tabs.size()) ? tabs[id - 1].title : std::string{};
            };
        }
        if (workspace) {
            auto readFile = [workspace, documents, readTab, link, cited, staging](Json const& args, std::stop_token stop, bool search) {
                auto file = workspace->OpenFile(args.at("path").get<std::string>());
                if (auto id = documents->Find(file.path)) return readTab(*id, args, stop, search);
                auto result = search
                    ? Search(args, file.Size(), [&](auto at, auto length) { return file.Read(at, length); }, stop)
                    : ReadFilePage(file, args);
                if (result.contains("error") || (search && result.at("matches").empty())) return result;
                if (staging) workspace->Observe(file);
                return cited(std::move(result), link({{}, to_string(hstring(file.path.native()))}), Offset(args));
            };
            Json path{{"type", "string"}, {"description", "Workspace-relative path"}};
            tools.push_back(Define("list_workspace", "List a page of directory entries. Omit path for the root directory.",
                {{"path", path}, {"offset", offset}}, Json::array(), [workspace](auto const& args, auto stop) { return workspace->List(args, stop); }));
            tools.push_back(Define("read_workspace_file", "Read a page of a UTF-8 text file within the approved workspace.",
                {{"path", path}, {"offset", offset}}, Json::array({"path"}), [readFile](auto const& args, auto stop) { return readFile(args, stop, false); }));
            auto search = folia::ai::agent::SearchQueryProperties();
            search["path"] = path;
            search["offset"] = offset;
            tools.push_back(Define("search_workspace_file", "Find literal text in a workspace file and return matching snippets and UTF-8 byte offsets.",
                std::move(search), Json::array({"path", "query"}),
                [readFile](auto const& args, auto stop) { return readFile(args, stop, true); }));
            tools.push_back(Define("link_workspace_file", "Get a clickable Folia link to a file. Set line to a one-based source line when known.",
                {{"path", path}, {"line", {{"type", "integer"}, {"minimum", 1}}}}, Json::array({"path"}),
                [workspace, documents, link](Json const& args, auto) -> Json {
                    auto file = workspace->OpenFile(args.at("path").get<std::string>());
                    if (auto id = documents->Find(file.path); id && documents->Proposed(*id))
                        return Error("A proposed draft has no document link until applied.");
                    if (ClassifyWorkspaceFile(file.path) == WorkspaceFileKind::Other && ReadFilePage(file, Json::object()).contains("error"))
                        return Error("This file cannot be displayed in Folia");
                    auto line = args.value("line", std::int64_t{1});
                    if (line < 1) return Error("Line numbers start at one");
                    auto uri = link({{}, to_string(hstring(file.path.native()))});
                    if (args.contains("line")) uri += "#L" + std::to_string(line);
                    return {{"link", std::move(uri)}};
                }));
            auto recursiveArgs = folia::ai::agent::SearchQueryProperties();
            recursiveArgs["path"] = path;
            recursiveArgs["cursor"] = {{"type", "string"}, {"description", "Previous next_cursor, keeping query and path unchanged."}};
            tools.push_back(Define("search_workspace", "Search literal text recursively in .md, .markdown and .txt files. Omit path for the whole workspace. Follow next_cursor even for empty pages.",
                std::move(recursiveArgs), Json::array({"query"}), [recursive, workspace, readFile](Json const& args, auto stop) {
                    return recursive->Find(args, stop,
                        [&](std::string const& path) { return workspace->Enumerate(path); },
                        [&](Json const& query) { return readFile(query, stop, true); });
                }));
            if (staging) {
                tools.push_back(Define("edit_workspace_file", "Submit a batch against the current Markdown file or its latest proposed draft. Only applied changes open a real tab.",
                    {{"path", path}, {"edits", EditsSchema()}}, Json::array({"path", "edits"}),
                    WriteAction(recursive, grant, [workspace, documents](Json const& args, auto stop) {
                        return workspace->Edit(args, *documents, stop);
                    })));
            }
        }
        if (staging) {
            tools.push_back(Define("create_document", "Submit a new unsaved Markdown draft. Use the returned ID for follow-up edits, including while proposed.",
                {{"title", {{"type", "string"}, {"description", "Suggested Markdown filename without a directory."}}},
                 {"content", {{"type", "string"}, {"description", "Initial Markdown source."}}}},
                Json::array({"title", "content"}), WriteAction(recursive, grant, [documents](Json const& args, auto stop) {
                    return documents->Create(args, stop);
                })));
            tools.back().target = [](Json const& args) { return DraftName(args.at("title").get<std::string>()); };
        }
        return tools;
    }
}
