#pragma once

#include "agent/ChatDocumentTools.h"
#include "agent/ChatWorkspaceSearch.h"
#include <wil/resource.h>

namespace winrt::Folia::chat {
    class ChatWorkspace {
        using Json = folia::ai::Json;
        struct Version {
            DWORD volume, high, low;
            LONGLONG size, modified, changed;
            bool operator==(Version const&) const = default;
        };
    public:
        struct File {
            wil::unique_hfile handle;
            std::filesystem::path path;
            Version version;
            // Offsets in tool calls and citations refer to the decoded source.
            std::size_t bom{};
            std::size_t Size() const { return static_cast<std::size_t>(version.size) - bom; }
            std::string Read(std::size_t offset, std::size_t length) const;
        };
        explicit ChatWorkspace(std::filesystem::path const&);
        File OpenFile(std::string const& relative, DWORD sharing = FILE_SHARE_READ | FILE_SHARE_WRITE) const;
        bool Allows(std::filesystem::path const&) const;
        WorkspaceDirectory Enumerate(std::string const& relative) const;
        Json List(Json const&, std::stop_token, std::wstring_view prefix = {}) const;
        void Observe(File const&);
        Json Edit(Json const&, TurnDocuments&, std::stop_token);

    private:
        ChatWorkspace(std::array<DWORD, 3> id, std::wstring path) : rootId_(id), path_(std::move(path)) {}
        static Version Identify(HANDLE);
        struct OpenedPath { wil::unique_hfile handle; std::wstring resolved; };
        OpenedPath Open(std::string const& relative, DWORD access, DWORD sharing) const;
        std::array<DWORD, 3> rootId_{};
        std::wstring path_;
        std::map<std::filesystem::path, Version> observed_;
    };
}
