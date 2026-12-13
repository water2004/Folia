#include "pch.h"
#include "agent/ChatWorkspace.h"
#include "agent/ChatWorkspaceSearch.h"
#include "storage/RecordId.h"
#include "support/folia_test.hpp"

namespace {
    using namespace boost::ut;
    using folia::ai::Json;
    using winrt::Folia::chat::ChatWorkspace;
    using winrt::Folia::chat::ChatWorkspaceSearch;
    using winrt::Folia::chat::WorkspaceDirectory;

    Json FileList(std::initializer_list<char const*> names) {
        auto entries = Json::array();
        for (auto name : names) entries.push_back({{"name", name}, {"directory", false}});
        return entries;
    }

    WorkspaceDirectory OneBatch(Json entries) {
        return {[entries = std::move(entries)]() mutable { return std::exchange(entries, Json::array()); }};
    }

    suite agent_workspace_search_tests = [] {
        "workspace search resumes directory pages and nested files with exact paths and citations"_test = [] {
            ChatWorkspaceSearch workspace;
            std::vector<std::string> locations;
            auto list = [&](std::string const& path) -> WorkspaceDirectory {
                locations.push_back(path);
                if (path == "notes/chapter") return OneBatch(FileList({"one.MD", "two.markdown"}));
                if (path != "notes") throw std::runtime_error("Not part of the requested directory");
                return {[batch = 0]() mutable {
                    if (++batch == 2) return FileList({"last.txt"});
                    if (batch > 2) return Json::array();
                    auto entries = FileList({"ignore.png"});
                    entries.push_back({{"name", "loop"}, {"directory", true}, {"reparse", true}});
                    entries.push_back({{"name", "chapter"}, {"directory", true}});
                    entries.push_back({{"name", "lost.txt"}, {"directory", false}});
                    return entries;
                }};
            };
            std::vector<std::string> files;
            auto search = [&](Json const& args) -> Json {
                auto path = args.at("path").get<std::string>();
                auto offset = args.at("offset").get<std::size_t>();
                files.push_back(path + ":" + std::to_string(offset));
                expect(args.at("query") == R"(\nu)");
                if (path == "notes/lost.txt") throw std::runtime_error("Removed during search");
                bool first = path == "notes/chapter/one.MD" && !offset;
                auto hits = Json::array();
                for (std::size_t i = 0; i < (first ? 11u : 2u); ++i)
                    hits.push_back({{"offset", offset + i}, {"snippet", R"(\nu)"}, {"link", "folia-doc:example"}});
                return {{"matches", std::move(hits)}, {"next_offset", first ? Json(4000) : Json(nullptr)}};
            };
            auto args = Json{{"path", "notes"}, {"query", R"(\nu)"}};
            std::vector<Json> hits;
            std::size_t skipped = 0;
            for (int page = 0; page < 20; ++page) {
                auto result = workspace.Find(args, {}, list, search);
                if (!expect(!result.contains("error"))) break;
                for (auto const& item : result.at("matches")) hits.push_back(item);
                skipped += result.at("skipped").get<std::size_t>();
                if (result.at("next_cursor").is_null()) break;
                args["cursor"] = result.at("next_cursor");
                auto wrong = args;
                wrong["path"] = "elsewhere";
                expect(workspace.Find(wrong, {}, list, search).contains("error"));
            }
            expect(locations == std::vector<std::string>{"notes", "notes/chapter"});
            expect(files == std::vector<std::string>{"notes/chapter/one.MD:0", "notes/chapter/one.MD:4000",
                "notes/chapter/two.markdown:0", "notes/lost.txt:0", "notes/last.txt:0"});
            expect(skipped == 2_u);
            if (expect(hits.size() == 17_u)) {
                expect(hits[11].at("offset") == 4000);
                expect(hits[12].at("offset") == 4001);
                expect(hits[12].at("path") == "notes/chapter/one.MD");
                expect(hits[13].at("path") == "notes/chapter/two.markdown");
                expect(hits[16].at("path") == "notes/last.txt");
                expect(hits[16].at("link") == "folia-doc:example");
            }
            expect(workspace.Find(args, {}, list, search).contains("error"));
        };

        "workspace search yields pages on sparse matches and invalidates a continued or superseded cursor"_test = [] {
            ChatWorkspaceSearch workspace;
            std::size_t calls = 0;
            auto list = [](std::string const&) { return OneBatch(FileList({"big.md"})); };
            auto search = [&](Json const& args) -> Json {
                auto offset = args.at("offset").get<std::size_t>();
                expect(offset == calls);
                return {{"matches", Json::array()}, {"next_offset", ++calls}};
            };
            auto args = Json{{"query", "needle"}};
            auto first = workspace.Find(args, {}, list, search);
            expect(first.at("matches").empty() && first.at("next_cursor").is_string());
            auto resume = Json{{"cursor", first.at("next_cursor")}};
            auto second = workspace.Find(resume, {}, list, search);
            expect(second.at("next_cursor") != first.at("next_cursor"));
            expect(workspace.Find(resume, {}, list, search).contains("error"));
            calls = 0;
            workspace.Find(args, {}, list, search);
            expect(workspace.Find({{"cursor", second.at("next_cursor")}}, {}, list, search).contains("error"));
        };

        "workspace search checks literal control characters and aborts enumeration on stop"_test = [] {
            ChatWorkspaceSearch workspace;
            std::stop_source cancellation;
            std::size_t directories = 0, files = 0;
            auto list = [&](std::string const&) {
                ++directories;
                return OneBatch(FileList({"first.md", "second.md"}));
            };
            auto search = [&](Json const& args) -> Json {
                ++files;
                expect(args.at("match_control_characters") == true);
                cancellation.request_stop();
                return {{"matches", Json::array()}, {"next_offset", nullptr}};
            };
            auto args = Json{{"query", "\nu"}};
            expect(workspace.Find(args, {}, list, search).contains("error"));
            expect(directories == 0_u);
            args["match_control_characters"] = true;
            auto result = workspace.Find(args, cancellation.get_token(), list, search);
            expect(result.contains("error"));
            expect(directories == 1_u && files == 1_u);
        };

        "workspace search advances native directory batches once across many pages"_test = [] {
            ChatWorkspaceSearch workspace;
            unsigned opened = 0, batches = 0, files = 0;
            std::weak_ptr<int> active;
            auto list = [&](std::string const&) -> WorkspaceDirectory {
                ++opened;
                auto counter = std::make_shared<int>();
                active = counter;
                return {[&, counter] {
                    ++batches;
                    auto entries = Json::array();
                    if (*counter < 800)
                        for (int i = 0; i < 8; ++i)
                            entries.push_back({{"name", std::to_string((*counter)++) + ".md"}, {"directory", false}});
                    return entries;
                }};
            };
            auto search = [&](Json const& args) -> Json {
                expect(args.at("path") == std::to_string(files++) + ".md");
                return {{"matches", Json::array({Json{{"offset", 0}, {"snippet", "needle"}}})}, {"next_offset", nullptr}};
            };
            Json args{{"query", "needle"}};
            std::size_t hits = 0;
            for (unsigned i = 0; i < 810; ++i) {
                auto page = workspace.Find(args, {}, list, search);
                if (!expect(!page.contains("error"))) break;
                hits += page.at("matches").size();
                if (page.at("next_cursor").is_null()) break;
                expect(!active.expired());
                args["cursor"] = page.at("next_cursor");
            }
            expect(opened == 1_u && batches == 101_u);
            expect(files == 800_u && hits == 800_u && active.expired());
        };

        "workspace search does not pin the root or reuse its cursor after a rename"_test = [] {
            auto folder = std::filesystem::temp_directory_path() / ("folia-agent-move-" + winrt::Folia::records::NewId());
            auto moved = folder;
            moved += "-moved";
            std::filesystem::create_directory(folder);
            auto cleanup = wil::scope_exit([&] {
                DeleteFileW((folder / "notes.md").c_str());
                DeleteFileW((moved / "notes.md").c_str());
                RemoveDirectoryW(folder.c_str());
                RemoveDirectoryW(moved.c_str());
            });
            std::ofstream(folder / "notes.md") << "needle";
            ChatWorkspace source(folder);
            ChatWorkspaceSearch workspace;
            auto open = [&](std::string const& path) { return source.Enumerate(path); };
            auto search = [](Json const&) -> Json {
                return {{"matches", Json::array({Json{{"snippet", "needle"}}})}, {"next_offset", 1}};
            };
            auto first = workspace.Find({{"query", "needle"}}, {}, open, search);
            if (!expect(first.contains("next_cursor") && first.at("next_cursor").is_string())) return;
            if (!expect(MoveFileW(folder.c_str(), moved.c_str()) != 0)) return;
            std::filesystem::create_directory(folder);
            std::ofstream(folder / "notes.md") << "different folder";
            Json resume{{"cursor", first.at("next_cursor")}};
            expect(workspace.Find(resume, {}, open, search).contains("error"));
            expect(workspace.Find(resume, {}, open, search).contains("error"));
            expect(workspace.Find({{"query", "needle"}}, {}, open, search).contains("error"));
        };
    };
}
