#pragma once

import std;
import folia.ai.model;

namespace winrt::Folia::chat {
    // An iterator returns one native batch at a time. An empty array marks
    // exhaustion. A resumed search must validate retained directory handles
    // before returning any buffered results.
    struct WorkspaceDirectory {
        std::function<folia::ai::Json()> next;
        std::function<bool()> current;
    };

    // A turn owns one resumable search. Both callbacks use the same workspace
    // access checks and document snapshots as the individual file tools.
    class ChatWorkspaceSearch {
        using Json = folia::ai::Json;
        using OpenDirectory = std::function<WorkspaceDirectory(std::string const&)>;
        using Page = std::function<Json(Json const&)>;

    public:
        Json Find(Json const& args, std::stop_token stop, OpenDirectory const& open, Page const& search);

    private:
        struct Directory {
            std::string path;
            WorkspaceDirectory reader;
            std::deque<Json> entries;
        };

        void AdvanceFile(Page const& search, std::size_t& skipped);
        bool ReadDirectory(OpenDirectory const& open, std::size_t& skipped);
        void AdvanceDirectory(std::size_t& skipped);

        std::string cursor_;
        std::string query_;
        bool controls_{};
        std::vector<Directory> directories_;
        std::string file_;
        std::size_t fileOffset_{};
        std::deque<Json> pending_;
    };
}
