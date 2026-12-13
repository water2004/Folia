#include "pch.h"
#include "agent/ChatWorkspaceSearch.h"
#include "storage/RecordId.h"
#include "workspace/WorkspaceFileKind.h"

import folia.ai.agent.search_query;

namespace winrt::Folia::chat {
    namespace {
        using folia::ai::Json;

        // Bound each tool receipt and the work required to produce a page,
        // including searches that match nothing in a large directory.
        constexpr std::size_t matchesPerPage = 12;
        constexpr std::size_t readsPerPage = 128;

        Json ReadPage(auto&& read) {
            try {
                return read();
            } catch (std::runtime_error const&) {
                return {{"error", "Workspace item unavailable"}};
            } catch (std::invalid_argument const&) {
                return {{"error", "Invalid workspace path"}};
            } catch (hresult_error const&) {
                return {{"error", "Workspace item unavailable"}};
            }
        }
    }

    bool ChatWorkspaceSearch::ReadDirectory(OpenDirectory const& open, std::size_t& skipped) {
        auto& directory = directories_.back();
        auto page = ReadPage([&] {
            if (!directory.reader.next) directory.reader = open(directory.path);
            return directory.reader.next();
        });
        if (page.contains("error")) {
            if (directories_.size() == 1) return false;
            ++skipped;
            directories_.pop_back();
        } else if (page.empty()) directories_.pop_back();
        else for (auto& entry : page) directory.entries.push_back(std::move(entry));
        return true;
    }

    void ChatWorkspaceSearch::AdvanceDirectory(std::size_t& skipped) {
        auto& directory = directories_.back();
        auto entry = std::move(directory.entries.front());
        directory.entries.pop_front();
        if (entry.value("reparse", false)) {
            ++skipped;
            return;
        }
        auto const& name = entry.at("name").get_ref<std::string const&>();
        auto path = directory.path == "." ? name : directory.path + "/" + name;
        if (entry.at("directory").get<bool>()) {
            directories_.push_back({std::move(path)});
        } else {
            auto kind = ClassifyWorkspaceFile(std::filesystem::path(std::wstring(to_hstring(name))));
            if (kind == WorkspaceFileKind::Markdown || kind == WorkspaceFileKind::Text) {
                file_ = std::move(path);
                fileOffset_ = 0;
            }
        }
    }

    void ChatWorkspaceSearch::AdvanceFile(Page const& search, std::size_t& skipped) {
        auto page = ReadPage([&] {
            return search({{"path", file_}, {"offset", fileOffset_},
                {"query", query_}, {"match_control_characters", controls_}});
        });
        if (page.contains("error")) {
            ++skipped;
            file_.clear();
            return;
        }
        for (auto& match : page.at("matches")) {
            match["path"] = file_;
            pending_.push_back(std::move(match));
        }
        auto const& next = page.at("next_offset");
        if (next.is_null()) file_.clear();
        else fileOffset_ = next.get<std::size_t>();
    }

    folia::ai::Json ChatWorkspaceSearch::Find(Json const& args, std::stop_token stop,
        OpenDirectory const& open, Page const& search) {
        if (auto cursor = args.find("cursor"); cursor != args.end()) {
            if (cursor_.empty() || *cursor != cursor_)
                return {{"error", "Search cursor expired. Start a new workspace search."}};
            if ((args.contains("query") && args.at("query") != query_) ||
                (args.contains("path") && args.at("path") != directories_.front().path) ||
                (args.contains("match_control_characters") && args.at("match_control_characters") != controls_))
                return {{"error", "Use the same search parameters with this cursor."}};
            for (auto const& directory : directories_) {
                if (directory.reader.current && !directory.reader.current()) {
                    *this = {};
                    return {{"error", "Workspace directory changed. Start a new search."}};
                }
            }
        } else {
            auto query = folia::ai::agent::ReadSearchQuery(args);
            if (!query) return {{"error", query.error()}};
            if (query->empty() || query->size() > 512)
                return {{"error", "Use a literal query of 1 to 512 UTF-8 bytes"}};
            auto path = args.value("path", ".");
            *this = {};
            query_ = *query;
            controls_ = args.value("match_control_characters", false);
            directories_.push_back({std::move(path)});
        }
        cursor_.clear();

        auto matches = Json::array();
        std::size_t reads = 0, skipped = 0;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(250);
        while (!stop.stop_requested() && matches.size() < matchesPerPage) {
            if (!pending_.empty()) {
                matches.push_back(std::move(pending_.front()));
                pending_.pop_front();
                continue;
            }
            if (reads >= readsPerPage || (reads && std::chrono::steady_clock::now() >= deadline)) break;
            if (!file_.empty()) {
                AdvanceFile(search, skipped);
                ++reads;
            } else {
                if (directories_.empty()) break;
                if (!directories_.back().entries.empty()) {
                    AdvanceDirectory(skipped);
                    continue;
                }
                if (!ReadDirectory(open, skipped)) {
                    *this = {};
                    return {{"error", "Could not list the requested workspace directory"}};
                }
                ++reads;
            }
        }
        if (stop.stop_requested()) {
            *this = {};
            return {{"error", "Cancelled"}};
        }
        if (!directories_.empty()) cursor_ = records::NewId();
        return {{"matches", std::move(matches)}, {"skipped", skipped},
            {"next_cursor", cursor_.empty() ? Json(nullptr) : Json(cursor_)}};
    }
}
