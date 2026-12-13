#include "pch.h"
#include "agent/ChatView.h"
#include "App.xaml.h"
#include "MainWindow.xaml.h"
#include "localization/Localization.h"
#include "windows/storage/WorkspaceFileOperations.h"
#include "workspace/WorkspaceFileKind.h"
#include <wil/resource.h>

import folia.markdown.utf;
import folia.core.source_patch;
import folia.platform.document_reload;

namespace winrt::Folia::implementation {
    namespace {
        using folia::ai::agent::DocumentChange;

        void CheckCancelled(std::stop_token stop) {
            if (stop.stop_requested()) throw std::runtime_error("Cancelled");
        }

        bool IsMarkdownTab(WorkspaceDocument const& document) {
            if (!document.editor) return false;
            if (document.path.empty()) return !document.editor->session.HasFile();
            return ClassifyWorkspaceFile(document.path) == WorkspaceFileKind::Markdown;
        }

        // Cancellation can withdraw a queued request. Once the UI has started
        // the operation, wait for its actual result, including a committed edit.
        template<class Action>
        auto OnDocumentThread(Microsoft::UI::Dispatching::DispatcherQueue const& queue, std::stop_token stop, Action action) {
            CheckCancelled(stop);
            if (queue.HasThreadAccess()) return action();
            using Request = std::packaged_task<std::invoke_result_t<Action>()>;
            auto started = std::make_shared<std::atomic_bool>(false);
            auto work = std::make_shared<Request>([started, stop, action = std::move(action)]() mutable {
                started->store(true);
                CheckCancelled(stop);
                return action();
            });
            auto result = work->get_future();
            if (!queue.TryEnqueue([work = std::move(work)] { (*work)(); }))
                throw std::runtime_error("The document window has closed");
            while (result.wait_for(std::chrono::milliseconds(30)) != std::future_status::ready)
                if (stop.stop_requested() && !started->load()) throw std::runtime_error("Cancelled");
            return result.get();
        }

        std::vector<folia::SourceReplacement> SourceEdits(std::span<DocumentChange const> changes) {
            std::vector<folia::SourceReplacement> edits;
            edits.reserve(changes.size());
            for (auto const& change : changes)
                edits.push_back({{change.start, change.end}, folia::utf8_to_cps(change.replacement)});
            return edits;
        }

        chat::TabSnapshot Snapshot(EditorSession& session) {
            chat::TabSnapshot result{session.DocumentSnapshotUtf8()};
            result.revision = session.ContentState();
            for (auto item : session.RenderedOutline().flat_items())
                result.outline.emplace_back(item->level, item->title_plain_text);
            return result;
        }

        // Acquire only after review. Pin the file through the UI transaction
        // so a writer cannot replace it between the version check and commit.
        struct ReviewedFile {
            wil::unique_hfile handle;
            folia::platform::reload::WatchedFileVersion version;

            explicit ReviewedFile(std::filesystem::path const& path) {
                if (path.empty()) return;
                handle.reset(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ,
                    nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
                if (!handle) {
                    auto error = GetLastError();
                    if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) return;
                    throw std::runtime_error("Could not verify the file. Close other writers and try again.");
                }
                version = folia::platform::reload::query_watched_file_version(path);
                if (!version.exists) throw std::runtime_error("Could not verify the current file version.");
            }
        };

        struct PreparedDocument {
            EditorSession session;
            EditorDocumentController::InitialContent initial;
        };

        // The workspace tool keeps the authorized file handle open for this
        // entire operation. Parse the bytes it read, including its BOM policy.
        PreparedDocument PrepareDocument(std::filesystem::path const& path, std::string const& bytes,
            std::string const& title, std::span<DocumentChange const> changes, std::stop_token stop) {
            CheckCancelled(stop);
            PreparedDocument prepared;
            auto& [session, initial] = prepared;
            if (path.empty()) {
                if (!bytes.empty()) throw std::invalid_argument("A draft starts with an empty document");
                if (!title.empty()) {
                    auto name = to_hstring(title);
                    if (!folia::platform::ValidWorkspaceEntryName(name) ||
                        ClassifyWorkspaceFile(std::wstring(name)) != WorkspaceFileKind::Markdown)
                        throw std::invalid_argument("Use a valid file name without a folder for a new draft");
                    session.SetDraftName(std::move(name));
                }
                initial.fingerprint = folia::platform::reload::fingerprint_document_content({});
            } else {
                if (!path.is_absolute() || ClassifyWorkspaceFile(path) != WorkspaceFileKind::Markdown)
                    throw std::invalid_argument("Choose a Markdown file in the workspace");
                initial.version = folia::platform::reload::query_watched_file_version(path);
                if (!initial.version.exists || initial.version.size != bytes.size())
                    throw std::runtime_error("File changed before opening. Read it again");
                auto file = Windows::Storage::StorageFile::GetFileFromPathAsync(path.native()).get();
                auto decoded = folia::encoding::DocumentEncodingService::Decode(
                    {reinterpret_cast<std::uint8_t const*>(bytes.data()), bytes.size()}, "UTF-8");
                initial.fingerprint = folia::platform::reload::fingerprint_document_content(decoded.utf8);
                session.Open(file, to_hstring(decoded.utf8), std::move(decoded.encoding), std::move(decoded.candidates),
                    [stop](folia::ParseProgress) { CheckCancelled(stop); });
            }
            initial.contentState = session.ContentState();
            CheckCancelled(stop);
            if (!session.ApplyDocumentEdits(SourceEdits(changes)))
                throw std::runtime_error("Could not apply the requested document changes");
            return prepared;
        }
    }

    bool MainWindow::AgentDocumentReady(std::shared_ptr<WorkspaceDocument> const& document) {
        if (!document || !IsMarkdownTab(*document)) return false;
        auto const& editor = *document->editor;
        return editor.loaded && !editor.opening && !editor.controller.IsLoading();
    }

    chat::OpenTab MainWindow::ChatDocumentFor(WorkspaceDocument const& document) {
        chat::OpenTab tab;
        tab.documentId = document.id;
        tab.document = {document.referenceKey, to_string(hstring(document.path.native()))};
        tab.title = to_string(LocalizedDocumentName(document));
        if (!document.editor->loaded) return tab;

        auto queue = DispatcherQueue();
        auto resolve = [weak = get_weak(), id = document.id, path = document.path] {
            auto window = weak.get();
            auto current = window && !window->windowClosed ? window->workspaceDocuments.Find(id) : nullptr;
            if (!AgentDocumentReady(current) || current->path != path)
                throw std::runtime_error("The tab moved, closed or is reloading. Refresh the list of tabs");
            return current;
        };
        tab.read = [queue, resolve](std::stop_token stop) {
            return OnDocumentThread(queue, stop, [resolve] { return Snapshot(resolve()->editor->session); });
        };
        tab.revision = [queue, resolve](std::stop_token stop) {
            return OnDocumentThread(queue, stop, [resolve] { return resolve()->editor->session.ContentState(); });
        };
        tab.apply = [queue, resolve, path = document.path](std::uint64_t revision, std::span<DocumentChange const> changes,
            std::stop_token stop) {
            CheckCancelled(stop);
            auto edits = SourceEdits(changes);
            ReviewedFile file(path);
            OnDocumentThread(queue, stop, [resolve, revision, disk = file.version, edits = std::move(edits), stop] {
                auto current = resolve();
                auto& session = current->editor->session;
                if (session.ContentState() != revision)
                    throw std::runtime_error("Document changed since review. Read it again and prepare a new edit");
                using Status = EditorDocumentController::ExternalEditStatus;
                switch (current->editor->controller.CheckExternalEdit(disk)) {
                case Status::Busy: throw std::runtime_error("Document is busy. Wait for file operations to finish.");
                case Status::FileChanged: throw std::runtime_error(to_string(Localize(L"ChatEditFileChanged")));
                case Status::Ready: break;
                }
                auto owners = App::Current()->DocumentWindows(current->id);
                for (auto const& owner : owners) {
                    if (owner->closePending || owner->closingDocument || owner->relocatingFiles ||
                        (owner->IsActiveDocument(current->id) && owner->textInputController.IsComposing()))
                        throw std::runtime_error("The editor is busy. Wait for typing or file operations to finish");
                }
                const auto previous = session.Selection();
                CheckCancelled(stop);
                if (!session.ApplyDocumentEdits(edits))
                    throw std::runtime_error("Could not apply changes. Read the document again");
                // An edit has committed. A view failing to refresh must not
                // cause a retry, or prevent another window from updating.
                for (auto const& owner : owners) {
                    try { owner->RefreshEditedDocument(current->id, previous); }
                    catch (...) { ::OutputDebugStringW(L"Folia: failed to refresh an edited document view.\n"); }
                }
            });
        };
        return tab;
    }

    void MainWindow::RefreshEditedDocument(std::uint64_t id, folia::TextSelection const& previous) {
        auto document = workspaceDocuments.Find(id);
        if (windowClosed || !document) return;
        workspaceDocuments.Keep(id);
        // Restore the adjusted caret when a background tab becomes active.
        // A second view may have a different selection and its own viewport.
        for (auto group : {EditorGroup::Left, EditorGroup::Right})
            if (auto view = editorGroups.Find(editorGroups.ViewFor(group, id)); view && view->selection == previous)
                view->selection = document->editor->session.Selection();
        if (!IsActiveDocument(id)) {
            UpdateDocumentTab(id);
            QueueOtherGroupRender();
            return;
        }
        if (inlineCompletion) inlineCompletion->Cancel();
        latexCompletionController.Cancel();
        keyboardController.CancelSnippetSession();
        keyboardController.ResetCaretGoal();
        UpdateDocumentInfo(false);
        sidebarController.Refresh();
        textInputController.NotifyTextChanged();
        if (FindReplaceBar().Visibility() == Microsoft::UI::Xaml::Visibility::Visible) RefreshSearch(false);
        else RenderEditorSurface();
    }

    void MainWindow::BindChatDocuments(chat::ViewHost& host, std::uint64_t chatId) {
        host.tabs = [weak = get_weak()] {
            std::vector<chat::OpenTab> tabs;
            if (auto window = weak.get(); window && !window->windowClosed) {
                for (auto const& document : window->workspaceDocuments.Items())
                    if (IsMarkdownTab(*document)) tabs.push_back(window->ChatDocumentFor(*document));
            }
            std::unordered_map<std::string, unsigned> counts;
            for (auto const& tab : tabs) ++counts[tab.title];
            for (auto& tab : tabs)
                if (counts.at(tab.title) > 1) tab.title += " (#" + std::to_string(tab.documentId) + ")";
            return tabs;
        };
        host.stageDocument = [weak = get_weak(), queue = DispatcherQueue(), chatId](std::filesystem::path const& path,
            std::string const& bytes, std::string const& title, std::span<DocumentChange const> changes, std::stop_token stop) {
            auto prepared = PrepareDocument(path, bytes, title, changes, stop);
            return OnDocumentThread(queue, stop, [weak, chatId, path, stop, prepared = std::move(prepared)]() mutable {
                auto window = weak.get();
                if (!window || window->windowClosed || window->closingDocument || window->closePending ||
                    window->relocatingFiles || !window->workspaceDocuments.Find(chatId))
                    throw std::runtime_error("The conversation window is no longer available");
                if (!path.empty()) {
                    std::uint64_t existing{};
                    if (App::Current()->FindReferencedDocument({}, path, existing))
                        throw std::runtime_error("File is already open. Read and edit its open tab instead");
                    if (prepared.initial.version != folia::platform::reload::query_watched_file_version(path))
                        throw std::runtime_error("File changed before opening. Read it again");
                }
                CheckCancelled(stop);
                auto document = window->workspaceDocuments.New();
                auto rollback = wil::scope_exit([&] {
                    window->editorGroups.ForgetDocument(document->id);
                    window->workspaceDocuments.Remove(document->id);
                });
                auto& editor = *document->editor;
                editor.session = std::move(prepared.session);
                window->workspaceDocuments.RefreshPath(document->id);
                window->AttachDocumentController(document, prepared.initial);
                editor.controller.SuspendPresentation();
                editor.presenter = nullptr;
                auto tab = window->ChatDocumentFor(*document);
                window->editorGroups.Add(window->ChatDocumentGroup(chatId), document->id);
                window->RefreshDocumentTabs();
                rollback.release();
                return tab;
            });
        };
    }
}
