#include "pch.h"
#include "agent/ChatWorkspace.h"
#include "workspace/WorkspaceFileKind.h"

namespace winrt::Folia::chat {
    using folia::ai::Json;
    namespace {
        std::wstring FinalPath(HANDLE handle) {
            constexpr DWORD flags = FILE_NAME_NORMALIZED | VOLUME_NAME_DOS;
            auto size = GetFinalPathNameByHandleW(handle, nullptr, 0, flags);
            if (!size) throw std::runtime_error("Unresolvable file path");
            std::wstring result(size, L'\0');
            auto length = GetFinalPathNameByHandleW(handle, result.data(), size, flags);
            if (!length || length >= size) throw std::runtime_error("Unresolvable file path");
            result.resize(length);
            return result;
        }

        std::filesystem::path StoragePath(std::wstring const& path) {
            if (path.starts_with(LR"(\\?\UNC\)")) return L"\\\\" + path.substr(8);
            if (path.starts_with(LR"(\\?\)") && path.size() > 6 && path[5] == L':') return path.substr(4);
            throw std::runtime_error("This workspace does not have a Windows storage path.");
        }

        wil::unique_hfile OpenRoot(std::filesystem::path const& path) {
            wil::unique_hfile root(CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE,
                nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr));
            if (!root) throw std::runtime_error("Could not open workspace");
            return root;
        }

        std::array<DWORD, 3> RootId(HANDLE root) {
            BY_HANDLE_FILE_INFORMATION info{};
            if (!GetFileInformationByHandle(root, &info) || !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
                throw std::runtime_error("Could not identify workspace directory");
            return {info.dwVolumeSerialNumber, info.nFileIndexHigh, info.nFileIndexLow};
        }

        // A successful native call advances the handle by a whole batch,
        // independent of how many entries the caller chooses to display.
        bool VisitBatch(HANDLE handle, auto&& visit) {
            alignas(FILE_ID_BOTH_DIR_INFO) std::array<std::byte, 16384> data;
            if (!GetFileInformationByHandleEx(handle, FileIdBothDirectoryInfo, data.data(), static_cast<DWORD>(data.size()))) {
                if (GetLastError() == ERROR_NO_MORE_FILES) return false;
                throw std::runtime_error("Could not list workspace directory");
            }
            std::size_t position = 0;
            for (;;) {
                auto const& entry = *reinterpret_cast<FILE_ID_BOTH_DIR_INFO const*>(data.data() + position);
                auto name = std::wstring_view(entry.FileName, entry.FileNameLength / sizeof(wchar_t));
                if (name != L"." && name != L"..") visit(name, entry);
                if (!entry.NextEntryOffset) break;
                position += entry.NextEntryOffset;
            }
            return true;
        }

        Json EntryInfo(std::wstring_view name, FILE_ID_BOTH_DIR_INFO const& entry) {
            Json item{{"name", to_string(hstring(name))}, {"directory", (entry.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0}};
            if ((entry.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && IsReparseTagNameSurrogate(entry.EaSize))
                item["reparse"] = true;
            return item;
        }

        struct DirectoryStream {
            wil::unique_hfile handle;
            std::wstring path;
            FILE_BASIC_INFO initial{};

            DirectoryStream(wil::unique_hfile file, std::wstring resolved)
                : handle(std::move(file)), path(std::move(resolved)) {
                if (!GetFileInformationByHandleEx(handle.get(), FileBasicInfo, &initial, sizeof(initial)) ||
                    !(initial.FileAttributes & FILE_ATTRIBUTE_DIRECTORY))
                    throw std::runtime_error("Choose a directory in the workspace");
            }

            bool Current() const {
                FILE_BASIC_INFO info{};
                FILE_STANDARD_INFO state{};
                if (!GetFileInformationByHandleEx(handle.get(), FileBasicInfo, &info, sizeof(info)) ||
                    !GetFileInformationByHandleEx(handle.get(), FileStandardInfo, &state, sizeof(state)) ||
                    state.DeletePending || info.ChangeTime.QuadPart != initial.ChangeTime.QuadPart) return false;
                try { return FinalPath(handle.get()) == path; }
                catch (std::runtime_error const&) { return false; }
            }

            Json Next() const {
                Json entries = Json::array();
                auto append = [&](auto name, auto const& entry) { entries.push_back(EntryInfo(name, entry)); };
                while (entries.empty() && VisitBatch(handle.get(), append)) {}
                if (!Current()) throw std::runtime_error("Workspace directory changed during search");
                return entries;
            }
        };

        std::string ReadSource(HANDLE file, std::stop_token stop) {
            std::string bytes;
            std::array<char, 64 * 1024> buffer;
            for (;;) {
                if (stop.stop_requested()) throw std::runtime_error("Cancelled");
                DWORD count{};
                if (!ReadFile(file, buffer.data(), static_cast<DWORD>(buffer.size()), &count, nullptr))
                    throw std::runtime_error("Could not read the document.");
                if (!count) return bytes;
                if (std::string_view(buffer.data(), count).contains('\0'))
                    throw std::invalid_argument("Choose a UTF-8 text document.");
                bytes.append(buffer.data(), count);
            }
        }
    }

    ChatWorkspace::ChatWorkspace(std::filesystem::path const& path) {
        auto root = OpenRoot(path);
        rootId_ = RootId(root.get());
        path_ = FinalPath(root.get());
    }

    ChatWorkspace::OpenedPath ChatWorkspace::Open(std::string const& relative, DWORD access, DWORD sharing) const {
        if (relative.empty() || relative.size() > 2'000 || relative.find_first_of(":\0", 0, 2) != relative.npos)
            throw std::invalid_argument("Invalid workspace path");
        std::filesystem::path tail(std::wstring(to_hstring(relative)));
        if (tail.has_root_path() || std::ranges::any_of(tail, [](auto const& part) { return part == L".."; }))
            throw std::invalid_argument("Use a relative path inside the workspace");
        tail = tail.lexically_normal().make_preferred();
        auto path = std::filesystem::path(path_);
        if (tail != L".") path /= tail;
        // Guard the approved root only while resolving a child. A review or
        // an idle search cursor must not prevent moving the folder in Explorer.
        auto root = OpenRoot(path_);
        if (RootId(root.get()) != rootId_ || FinalPath(root.get()) != path_)
            throw std::runtime_error("The selected workspace changed");
        wil::unique_hfile file(CreateFileW(path.c_str(), access, sharing,
            nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr));
        if (!file) throw std::runtime_error("Could not open workspace path");
        auto actual = FinalPath(file.get());
        // Use the resolved path of the same handle subsequently read. Case-sensitive
        // comparison also prevents aliasing siblings in a case-sensitive NTFS directory.
        if (actual != path_ && !(actual.starts_with(path_) &&
            (path_.ends_with(L'\\') || (actual.size() > path_.size() && actual[path_.size()] == L'\\'))))
            throw std::runtime_error("Path outside workspace");
        return {std::move(file), std::move(actual)};
    }

    ChatWorkspace::File ChatWorkspace::OpenFile(std::string const& relative, DWORD sharing) const {
        auto [file, resolved] = Open(relative, GENERIC_READ, sharing);
        FILE_STANDARD_INFO info{};
        if (GetFileType(file.get()) != FILE_TYPE_DISK ||
            !GetFileInformationByHandleEx(file.get(), FileStandardInfo, &info, sizeof(info)) || info.Directory)
            throw std::invalid_argument("Choose a file inside the workspace.");
        auto path = StoragePath(resolved);
        auto version = Identify(file.get());
        File result{std::move(file), std::move(path), version};
        if (version.size >= 3 && result.Read(0, 3) == "\xef\xbb\xbf") result.bom = 3;
        return result;
    }

    bool ChatWorkspace::Allows(std::filesystem::path const& resolved) const {
        try {
            auto relative = resolved.lexically_relative(StoragePath(path_));
            if (relative.empty()) return false;
            return OpenFile(to_string(hstring(relative.native()))).path == resolved;
        } catch (std::exception const&) { return false; }
        catch (hresult_error const&) { return false; }
    }

    std::string ChatWorkspace::File::Read(std::size_t offset, std::size_t length) const {
        if (offset > Size() || length > MAXDWORD) throw std::invalid_argument("Invalid file range");
        LARGE_INTEGER start{};
        start.QuadPart = static_cast<LONGLONG>(offset + bom);
        std::string text((std::min)(length, Size() - offset), '\0');
        DWORD count{};
        if (!SetFilePointerEx(handle.get(), start, nullptr, FILE_BEGIN) ||
            !ReadFile(handle.get(), text.data(), static_cast<DWORD>(text.size()), &count, nullptr) || count != text.size())
            throw std::runtime_error("Could not read workspace file");
        return text;
    }

    WorkspaceDirectory ChatWorkspace::Enumerate(std::string const& relative) const {
        auto [handle, resolved] = Open(relative, FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE);
        auto cursor = std::make_shared<DirectoryStream>(std::move(handle), std::move(resolved));
        return {[cursor] { return cursor->Next(); }, [cursor] { return cursor->Current(); }};
    }

    Json ChatWorkspace::List(Json const& args, std::stop_token stop, std::wstring_view prefix) const {
        auto file = Open(args.value("path", "."), FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE);
        Json content = Json::array();
        auto start = args.value("offset", std::int64_t{});
        if (start < 0) throw std::invalid_argument("Negative directory offset");
        std::size_t index = 0;
        bool more = false;
        auto append = [&](std::wstring_view name, auto const& entry) {
            bool matches = prefix.empty() || (name.size() >= prefix.size() &&
                CompareStringOrdinal(name.data(), static_cast<int>(prefix.size()), prefix.data(), static_cast<int>(prefix.size()), TRUE) == CSTR_EQUAL);
            if (!matches || std::cmp_less(index++, start)) return;
            if (content.size() == 40) more = true;
            else content.push_back(EntryInfo(name, entry));
        };
        while (!stop.stop_requested() && !more && VisitBatch(file.handle.get(), append)) {}
        return {{"entries", std::move(content)}, {"next_offset", more ? Json(start + 40) : Json(nullptr)}};
    }

    ChatWorkspace::Version ChatWorkspace::Identify(HANDLE file) {
        BY_HANDLE_FILE_INFORMATION id{};
        FILE_BASIC_INFO info{};
        LARGE_INTEGER size{};
        if (!GetFileInformationByHandle(file, &id) || !GetFileSizeEx(file, &size) ||
            !GetFileInformationByHandleEx(file, FileBasicInfo, &info, sizeof(info)))
            throw std::runtime_error("Could not establish a stable file version.");
        return {id.dwVolumeSerialNumber, id.nFileIndexHigh, id.nFileIndexLow,
            size.QuadPart, info.LastWriteTime.QuadPart, info.ChangeTime.QuadPart};
    }

    void ChatWorkspace::Observe(File const& file) {
        if (file.version != Identify(file.handle.get())) {
            observed_.erase(file.path);
            throw std::runtime_error("The file changed while reading. Read it again.");
        }
        observed_.insert_or_assign(file.path, file.version);
    }

    Json ChatWorkspace::Edit(Json const& args, TurnDocuments& documents, std::stop_token stop) {
        auto relative = args.at("path").get<std::string>();
        auto file = OpenFile(relative);
        if (ClassifyWorkspaceFile(file.path) != WorkspaceFileKind::Markdown)
            return {{"error", "Choose a Markdown file in the workspace."}};
        if (auto id = documents.Find(file.path)) {
            file.handle.reset();
            return documents.Edit(*id, args, stop);
        }
        auto read = observed_.find(file.path);
        if (read == observed_.end() || read->second != file.version)
            return {{"error", "Read the current workspace file before proposing a change."}};
        const auto version = read->second;
        LARGE_INTEGER start{};
        if (!SetFilePointerEx(file.handle.get(), start, nullptr, FILE_BEGIN))
            throw std::runtime_error("Could not read workspace file");
        auto bytes = ReadSource(file.handle.get(), stop);
        if (Identify(file.handle.get()) != version)
            return {{"error", "The file changed while reading. Read it again."}};
        // Do not hold a lock while the user reviews the proposal. Reopen
        // inside the approved folder and deny writes/renames while Folia
        // takes ownership of this exact version as an unsaved document.
        file.handle.reset();
        return documents.EditFile(file.path, std::move(bytes), args, stop,
            [workspace = ChatWorkspace(rootId_, path_), relative, path = file.path, version]
            (StageDocument const& stage, std::string const& original, auto changes, std::stop_token token) {
                auto current = workspace.OpenFile(relative, FILE_SHARE_READ);
                if (current.path != path || current.version != version)
                    throw std::runtime_error("The file changed during review. Read it again.");
                return stage(current.path, original, {}, changes, token);
            });
    }

    std::vector<std::string> FindWorkspaceMentions(std::filesystem::path const& root, std::string const& prefix, std::stop_token stop) {
        auto slash = prefix.find_last_of('/');
        auto parent = slash == prefix.npos ? std::string{} : prefix.substr(0, slash + 1);
        auto leaf = to_hstring(prefix.substr(parent.size()));
        auto entries = ChatWorkspace(root).List({{"path", parent.empty() ? "." : parent}}, stop, leaf);
        std::vector<std::string> matches;
        for (auto const& item : entries.value("entries", Json::array()))
            matches.push_back(parent + item.at("name").get<std::string>() + (item.at("directory").get<bool>() ? "/" : ""));
        return matches;
    }
}
