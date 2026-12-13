#include "pch.h"
#include "agent/ChatView.h"
#include "App.xaml.h"
#include "MainWindow.xaml.h"
#include "editor/reading/ReadingView.h"
#include "localization/Localization.h"

namespace winrt::Folia::implementation {
    namespace {
        // Apply the initial width only when opening a new right-hand group.
        double DocumentFraction(double width) {
            if (width <= 0.) return .62;
            const auto chatWidth = std::clamp(width * .38, 360., 520.);
            return (std::max)(.5, 1. - chatWidth / width);
        }
    }

    std::shared_ptr<chat::ChatView> MainWindow::OpenAgentBeside() {
        if (windowClosed || closePending || closingDocument || relocatingFiles ||
            !AgentDocumentReady(workspaceDocuments.Active()) || textInputController.IsComposing()) return {};
        try {
            const auto source = workspaceDocuments.Active()->id;
            const auto side = OtherEditorGroup(editorGroups.ActiveGroup());
            const auto selected = editorGroups.Selected(side);
            std::shared_ptr<WorkspaceDocument> companion;
            for (auto const& view : editorGroups.Views(side)) {
                auto candidate = workspaceDocuments.Find(view.document);
                if (!candidate || candidate->kind != WorkspaceTabKind::Chat) continue;
                if (view.id == selected) {
                    companion = candidate;
                    break;
                }
                if (!companion || candidate->lastActivated > companion->lastActivated) companion = candidate;
            }

            const bool created = !companion;
            if (created) {
                auto conversation = chat::NewConversation(to_string(Localize(L"ChatNew")));
                // Opening beside the source must leave every preview intact.
                companion = workspaceDocuments.OpenChat(conversation.id, conversation.title, WorkspaceOpenMode::Keep,
                    [](auto) { return false; }).document;
            }
            std::shared_ptr<chat::ChatView> page;
            try {
                page = AgentPageFor(companion);
            } catch (...) {
                if (created) {
                    workspaceDocuments.Remove(companion->id);
                    chat::DeleteConversation(companion->chatId);
                }
                throw;
            }
            workspaceDocuments.Keep(companion->id);
            if (!editorGroups.IsSplit()) splitFraction = DocumentFraction(DocumentColumn().ActualWidth());
            textInputController.FocusLeave();
            // ActivateView saves the existing editor viewport/selection and
            // schedules input focus once the chat has moved into its host.
            ActivateView(editorGroups.Add(side, companion->id));
            RefreshDocumentTabs();
            if (created) RefreshChatList();
            page->ReferenceTab(source);
            return page;
        } catch (std::exception const& error) { ShowError(to_hstring(error.what())); }
        catch (hresult_error const& error) { ShowError(error.message()); }
        return {};
    }

    bool MainWindow::RevealAgentEdit(std::uint64_t chatId, std::uint64_t documentId, std::uint64_t revision,
        std::size_t firstByte, std::size_t lastByte) try {
        if (windowClosed || closePending || closingDocument || relocatingFiles || firstByte > lastByte) return false;
        auto conversation = workspaceDocuments.Find(chatId);
        if (!conversation || conversation->kind != WorkspaceTabKind::Chat) return false;

        // A tab may have moved since the proposal was prepared. Follow its
        // document identity only, never reopen a path or substitute a new tab.
        auto windows = App::Current()->DocumentWindows(documentId);
        if (windows.empty()) return false;
        auto owner = windows.front().get();
        for (auto const& window : windows) {
            if (window.get() == this) owner = this;
            if (window->IsActiveDocument(documentId) && window->textInputController.IsComposing()) return false;
        }
        if (owner->windowClosed || owner->closePending || owner->closingDocument || owner->relocatingFiles ||
            owner->textInputController.IsComposing()) return false;
        auto document = owner->workspaceDocuments.Find(documentId);
        if (!AgentDocumentReady(document) || document->editor->session.ContentState() != revision) return false;
        auto view = owner->FindDocumentView(documentId);
        if (!view) return false;

        if (owner == this) {
            auto chatView = FindDocumentView(chatId);
            if (!chatView) return false;
            if (!editorGroups.IsSplit()) {
                // Both tabs are in the same strip. Give the existing chat its
                // own group without duplicating the target document.
                auto entry = *editorGroups.Find(chatView);
                editorGroups.Remove(chatView);
                editorGroups.Insert(EditorGroup::Right, entry, 0);
                splitFraction = DocumentFraction(DocumentColumn().ActualWidth());
            }
            const auto side = ChatDocumentGroup(chatId);
            if (auto existing = editorGroups.ViewFor(side, documentId)) view = existing;
            else view = editorGroups.Move(view, side, editorGroups.Views(side).size());
            if (!view) return false;
            editorGroups.Select(chatView);
        } else App::ActivateWorkspaceWindow(owner);

        owner->ActivateView(view);
        if (owner == this) RefreshDocumentTabs();
        if (!owner->IsActiveDocument(documentId) || !AgentDocumentReady(document)) return false;
        owner->ClaimDocumentPresentation();
        auto& session = document->editor->session;
        if (session.ContentState() != revision) return false;
        if (auto reading = owner->ActiveReadingView()) {
            auto selection = session.RenderedAgentTarget(firstByte, lastByte);
            if (!selection) return false;
            reading->RevealSelection(*selection);
        } else {
            if (!session.RevealAgentTarget(firstByte, lastByte)) return false;
            if (owner->inlineCompletion) owner->inlineCompletion->Cancel();
            owner->latexCompletionController.Cancel();
            owner->keyboardController.CancelSnippetSession();
            owner->keyboardController.ResetCaretGoal();
            owner->textInputController.NotifySelectionChanged();
            const auto start = session.Selection().anchor;
            if (auto cell = session.TableAddress(start))
                if (auto offset = owner->editorRenderer.RevealTableColumn(*cell))
                    session.SetTableScrollOffset(cell->table_id, *offset);
            owner->RenderEditorSurface();
            owner->ScrollDocumentPresentation(start, EditorScrollAlignment::Start);
        }
        owner->FocusDocumentPresentation();
        return true;
    } catch (hresult_error const& error) {
        ::OutputDebugStringW(error.message().c_str());
        return false;
    } catch (std::exception const& error) {
        ::OutputDebugStringA(error.what());
        return false;
    }
}
