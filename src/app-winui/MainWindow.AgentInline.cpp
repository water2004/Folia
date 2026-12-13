#include "pch.h"
#include "MainWindow.xaml.h"
#include "agent/ChatView.h"
#include "agent/ChatReplySurface.h"
#include "agent/InlineEditPane.h"
#include "localization/Localization.h"
#include "workspace/WorkspaceIcons.h"
#include "settings/views/ShortcutSettingsComponents.h"
#include <winrt/Microsoft.UI.Xaml.Automation.h>

namespace winrt::Folia::implementation {
    using namespace Microsoft::UI::Xaml;
    using namespace Microsoft::UI::Xaml::Controls;

    // A hidden editor keeps its exact selection and draft. A session owned
    // by a chat follows that chat instead, including across focus changes.
    struct MainWindow::InlineWorkspace {
        struct Draft {
            std::shared_ptr<chat::EditSession> edits;
            std::optional<chat::EditTarget> target;
            chat::EditModel model;
            hstring prompt, modelLabel;
        };
        std::unordered_map<std::uint64_t, Draft> drafts;
        std::unique_ptr<chat::InlineEditPane> pane;
        std::shared_ptr<chat::EditSession> active;
        std::uint64_t document{}, chat{};
        Grid parent{nullptr};
        bool compare{}, submitted{}, resolving{};
        double anchor{};
        void Hide() {
            if (!active) return;
            if (!chat && drafts.contains(document)) drafts.at(document).prompt = pane->Prompt();
            pane->Element().Visibility(Visibility::Collapsed);
            active.reset();
            compare = submitted = resolving = false;
            document = chat = 0;
            pane->Display({}, {}, {}, false, false, 0, 0);
            pane->Prompt({});
            pane->Report({});
        }
    };

    void MainWindow::RegisterAgentEditing() {
        inlineWorkspace = std::make_shared<InlineWorkspace>();
        // Both document toolbars use the same menu as the editor context menu.
        auto entries = [this](MenuFlyout const& menu, bool other) {
            auto item = [&](wchar_t const* key, bool side) {
                MenuFlyoutItem command;
                command.Text(Localize(key));
                command.Click(WindowEvent([this, other, side](auto const&, auto const&) {
                    if (other && !FocusOtherGroup()) return;
                    if (side) OpenAgentBeside();
                    else BeginInlineEdit();
                }));
                menu.Items().Append(command);
                return command;
            };
            auto edit = item(L"InlineEditTitle", false);
            auto beside = item(L"AgentBeside", true);
            menu.Opening(WindowEvent([this, edit, beside, other](auto const&, auto const&) {
                for (auto const& binding : appSettings.shortcutBindings) {
                    if (binding.action_id != "agent.inline" && binding.action_id != "agent.beside") continue;
                    auto label = binding.gesture ? settings_ui::ShortcutGestureLabel(binding.gesture) : hstring{};
                    (binding.action_id == "agent.inline" ? edit : beside).KeyboardAcceleratorTextOverride(label);
                }
                auto view = other ? editorGroups.Selected(OtherEditorGroup(editorGroups.ActiveGroup())) : SelectedEditorView();
                edit.IsEnabled(!readingViews.contains(view));
            }));
        };
        documentContextMenu.Items().Append(MenuFlyoutSeparator());
        entries(documentContextMenu, false);
        auto attach = [&](Button const& button, bool other) {
            button.Content(MakeWorkspaceIcon(WorkspaceIcon::Chat));
            auto label = Localize(L"AgentEditing");
            Automation::AutomationProperties::SetName(button, label);
            ToolTipService::SetToolTip(button, box_value(label));
            MenuFlyout menu;
            menu.MenuFlyoutPresenterStyle(documentContextMenu.MenuFlyoutPresenterStyle());
            entries(menu, other);
            menu.Opening(WindowEvent([this, other](auto const&, auto const&) {
                (other ? otherDocumentTools : documentTools).HoldOpen(true);
            }));
            menu.Closed(WindowEvent([this, other](auto const&, auto const&) {
                (other ? otherDocumentTools : documentTools).HoldOpen(false);
            }));
            button.Flyout(menu);
        };
        attach(AgentEditButton(), false);
        attach(OtherAgentEditButton(), true);
        auto resize = WindowEvent([this](auto const&, auto const&) { PositionInlineEdit(); });
        DocumentPages().SizeChanged(resize);
        OtherDocumentViewport().SizeChanged(resize);
    }

    void MainWindow::BeginInlineEdit() try {
        if (!HasActiveEditor() || IsReadingActive() || textInputController.IsComposing() ||
            closingDocument || closePending || windowClosed || relocatingFiles) return;
        auto document = workspaceDocuments.Active();
        if (!AgentDocumentReady(document)) return;
        auto id = document->id;
        auto& state = *inlineWorkspace;
        auto other = editorGroups.Find(editorGroups.Selected(OtherEditorGroup(editorGroups.ActiveGroup())));
        auto page = other ? AgentPageFor(workspaceDocuments.Find(other->document)) : nullptr;
        if (state.active && state.document == id && state.active->Pending()) {
            state.pane->Focus();
            return;
        }
        if (page) {
            auto session = page->Edits();
            auto files = session->Files();
            for (std::size_t i = 0; i < files.size(); ++i) {
                if (files[i].tab.documentId != id) continue;
                session->Select(i, session->File() == i ? session->Change() : 0);
                ShowAgentChange(other->document, true);
                return;
            }
        }
        auto& draft = state.drafts[id];
        if (!draft.edits || (!draft.edits->Pending() && !draft.edits->Busy())) {
            auto target = document->editor->session.CaptureAgentTarget();
            auto tab = ChatDocumentFor(*document);
            if (!target || !tab.apply) { ShowError(Localize(L"InlineEditUnavailable")); return; }
            auto original = std::make_shared<std::string const>(std::move(target->source));
            draft.target = chat::EditTarget{chat::ProposeTab(tab, target->revision, std::move(original), {}),
                target->firstByte, target->lastByte};
            draft.model = page ? page->SelectedModel() : chat::EditModel{};
            draft.modelLabel.clear();
            for (auto const& choice : models::AvailableModels()) {
                if (!draft.model.id.empty() && draft.model.id != choice.model.id) continue;
                draft.model.id = choice.model.id;
                draft.modelLabel = to_hstring(choice.label);
                break;
            }
            draft.edits = std::make_shared<chat::EditSession>();
            draft.edits->changed = [weak = get_weak(), id] {
                if (auto w = weak.get(); w && !w->windowClosed && w->workspaceDocuments.Find(id)) {
                    auto& state = *w->inlineWorkspace;
                    auto entry = state.drafts.find(id);
                    if (entry == state.drafts.end()) return;
                    if (entry->second.edits->Pending()) entry->second.target.reset();
                    if (state.document == id) w->RefreshInlineReview(0);
                    w->UpdateDocumentTab(id);
                }
            };
        }
        workspaceDocuments.Keep(id);
        UpdateDocumentTab(id);
        if (inlineCompletion) inlineCompletion->Cancel();
        latexCompletionController.Cancel();
        ShowInlineEdit(id, 0, true);
    } catch (hresult_error const& e) { ShowError(e.message()); }
    catch (std::exception const& e) { ShowError(to_hstring(e.what())); }

    void MainWindow::ShowAgentChange(std::uint64_t chatId, bool focus) {
        auto found = agentChatViews.find(chatId);
        if (found == agentChatViews.end()) return;
        auto edits = found->second->Edits();
        if (!edits->Pending()) return;
        auto const& proposal = edits->Files()[edits->File()];
        auto const& change = proposal.plan.changes[edits->Change()];
        auto id = proposal.tab.documentId;
        // No file is opened just to preview a draft. A stale or closed tab
        // can still be inspected or discarded without changing the editor.
        auto revealed = id && RevealAgentEdit(chatId, id, proposal.revision, change.firstByte, change.lastByte);
        bool beside = revealed && IsActiveDocument(id);
        if (!beside && !IsActiveDocument(chatId)) ActivateDocument(chatId);
        ShowInlineEdit(beside ? id : chatId, chatId, focus);
        if (id && !revealed) inlineWorkspace->pane->Report(Localize(L"InlineEditConflict"));
    }

    void MainWindow::ShowInlineEdit(std::uint64_t id, std::uint64_t chatId, bool focus) {
        auto& state = *inlineWorkspace;
        if (!state.pane) {
            state.pane = std::make_unique<chat::InlineEditPane>();
            state.pane->act = [weak = get_weak()](auto action) {
                if (auto window = weak.get()) window->InlineAction(action);
            };
            auto element = state.pane->Element();
            Canvas::SetZIndex(element, 30);
            element.SizeChanged(WindowEvent([this](auto const&, auto const&) { PositionInlineEdit(); }));
        }
        auto session = chatId ? agentChatViews.at(chatId)->Edits() : state.drafts.at(id).edits;
        if (session != state.active || state.document != id) {
            state.Hide();
            state.active = std::move(session);
            state.chat = chatId;
            state.document = id;
            state.resolving = state.active->Resolving();
            state.pane->Prompt(chatId ? hstring{} : state.drafts.at(id).prompt);
        }
        state.anchor = 0;
        if (HasActiveEditor() && !IsReadingActive()) {
            auto& editor = *workspaceDocuments.Active()->editor;
            if (auto caret = editorRenderer.CaretBounds(editor.session.Selection().active))
                state.anchor = EditorSurface().TransformToVisual(DocumentPages()).TransformPoint({caret->left, caret->bottom}).Y;
        }
        UpdateInlineEdit(true);
        if (focus) {
            state.pane->Focus();
            DispatcherQueue().TryEnqueue([weak = get_weak(), id, chatId] {
                if (auto w = weak.get(); w && !w->windowClosed && w->IsActiveDocument(id)) {
                    auto& state = *w->inlineWorkspace;
                    if (state.active && state.document == id && state.chat == chatId) state.pane->Focus();
                }
            });
        }
    }

    bool MainWindow::InInlineEdit(Windows::Foundation::IInspectable const& source) const {
        if (!inlineWorkspace || !inlineWorkspace->active) return false;
        for (auto node = source.try_as<DependencyObject>(); node; node = Media::VisualTreeHelper::GetParent(node))
            if (node == inlineWorkspace->pane->Element()) return true;
        return false;
    }

    void MainWindow::PositionInlineEdit() {
        if (!inlineWorkspace || !inlineWorkspace->active) return;
        auto& s = *inlineWorkspace;
        if (!s.parent) return;
        auto panel = s.pane->Element();
        double height = (std::max)(0., s.parent.ActualHeight() - 24.);
        panel.MaxHeight(height);
        panel.MaxWidth(s.compare ? (std::max)(0., s.parent.ActualWidth() - 24.) : 760.);
        panel.HorizontalAlignment(HorizontalAlignment::Stretch);
        if (s.compare || s.active->Pending()) {
            panel.VerticalAlignment(s.compare ? VerticalAlignment::Stretch : VerticalAlignment::Bottom);
            panel.Margin({12,12,12,12});
            return;
        }
        panel.VerticalAlignment(VerticalAlignment::Top);
        const auto room = (std::max)(0., height - panel.ActualHeight());
        double top = s.anchor + 8;
        if (top > room) top = s.anchor - panel.ActualHeight() - 36;
        panel.Margin({12, 12 + std::clamp(top, 0., room), 12, 12});
    }

    void MainWindow::UpdateInlineEdit(bool appearance) {
        if (!inlineWorkspace || !inlineWorkspace->active || windowClosed) return;
        auto& s = *inlineWorkspace;
        auto& pane = *s.pane;
        auto session = s.active;
        auto element = pane.Element();
        auto other = editorGroups.Find(editorGroups.Selected(OtherEditorGroup(editorGroups.ActiveGroup())));
        bool front = IsActiveDocument(s.document);
        Grid host = front ? DocumentPages() :
            other && other->document == s.document ? OtherDocumentViewport() : nullptr;
        if (!host) { element.Visibility(Visibility::Collapsed); return; }
        if (s.parent != host) {
            if (s.parent) {
                std::uint32_t index{};
                if (s.parent.Children().IndexOf(element, index)) s.parent.Children().RemoveAt(index);
            }
            s.parent = host;
            host.Children().Append(element);
        }
        if (appearance) {
            auto style = std::make_shared<chat::ChatMarkdownAppearance>();
            style->media = appSettings.media;
            style->textLayout = appSettings.textLayouts.reading;
            style->SetTheme(themeProfile);
            chat::ChatPalette colors;
            colors.Apply(themeProfile.colors);
            pane.SetAppearance(std::move(style), colors);
        }
        element.Visibility(Visibility::Visible);
        if (session->Pending()) {
            auto files = session->Files();
            auto const& doc = files[session->File()];
            auto const& change = doc.plan.changes[session->Change()];
            std::size_t count = 0, index = session->Change();
            for (std::size_t i = 0; i < files.size(); ++i) {
                if (i < session->File()) index += files[i].plan.changes.size();
                count += files[i].plan.changes.size();
            }
            auto before = doc.original->substr(change.firstByte, change.lastByte - change.firstByte);
            pane.Display(to_hstring(doc.tab.title.empty() ? doc.title : doc.tab.title),
                before, change.replacement, true, s.compare, index, count);
        } else if (!s.chat && s.drafts.contains(s.document)) {
            auto const& draft = s.drafts.at(s.document);
            auto const& target = draft.target;
            if (!target) { s.Hide(); return; }
            auto label = Localize(target->firstByte == target->lastByte ? L"InlineEditInsert" : L"InlineEditSelection");
            if (!draft.modelLabel.empty()) label = label + L"  ·  " + draft.modelLabel;
            pane.Display(label, {}, {}, false, false, 0, 0);
        } else { s.Hide(); return; }
        pane.SetBusy(session->Busy());
        pane.Report(session->Error());
        PositionInlineEdit();
    }

    void MainWindow::RefreshInlineReview(std::uint64_t chatId) {
        if (!inlineWorkspace || !inlineWorkspace->active || inlineWorkspace->chat != chatId) return;
        auto& s = *inlineWorkspace;
        auto edits = s.active;
        bool advance = std::exchange(s.resolving, edits->Resolving()) && !edits->Busy() && edits->Pending()
            && edits->Error().empty() && s.pane->Element().Visibility() == Visibility::Visible;
        if (!edits->Busy()) {
            if (s.submitted && edits->Error().empty() && edits->Pending()) s.pane->Prompt({});
            s.submitted = false;
            if (!edits->Pending() && (chatId || !s.drafts.at(s.document).target)) {
                auto id = s.document;
                s.Hide();
                if (!chatId) s.drafts.erase(id);
                if (IsActiveDocument(id) && HasActiveEditor()) FocusDocumentPresentation();
                return;
            }
        }
        if (advance && chatId) ShowAgentChange(chatId, false);
        else UpdateInlineEdit();
    }

    bool MainWindow::NavigateEdit(int direction) {
        if (!inlineWorkspace) return false;
        auto& state = *inlineWorkspace;
        auto id = state.chat;
        auto edits = state.active;
        if (!edits || !edits->Pending() || state.pane->Element().Visibility() != Visibility::Visible) {
            auto doc = workspaceDocuments.Active();
            auto other = editorGroups.Find(editorGroups.Selected(OtherEditorGroup(editorGroups.ActiveGroup())));
            id = doc->kind == WorkspaceTabKind::Chat ? doc->id : other ? other->document : 0;
            if (!ChatReviewPending(id)) return false;
            edits = agentChatViews.at(id)->Edits();
            auto files = edits->Files();
            if (direction > 0) edits->Select(0, 0);
            else edits->Select(files.size() - 1, files.back().plan.changes.size() - 1);
        } else edits->Step(direction);
        if (id) ShowAgentChange(id, false);
        return true;
    }

    void MainWindow::InlineAction(chat::InlineAction action) try {
        using enum chat::InlineAction;
        auto& s = *inlineWorkspace;
        if (!s.active || windowClosed) return;
        auto session = s.active;
        auto& pane = *s.pane;
        switch (action) {
        case Send: {
            if (session->Busy()) return;
            auto model = s.chat ? agentChatViews.at(s.chat)->SelectedModel() : s.drafts.at(s.document).model;
            if (model.id.empty()) { pane.Report(Localize(L"ChatNeedsProvider")); return; }
            auto instruction = to_string(pane.Prompt());
            if (instruction.find_first_not_of(" \t\r\n") == instruction.npos) return;
            s.submitted = true;
            session->Rewrite(std::move(model), std::move(instruction),
                session->Pending() ? std::nullopt : s.drafts.at(s.document).target);
            break;
        }
        case Stop:
            s.submitted = false;
            if (s.chat && session->Generating()) agentChatViews.at(s.chat)->CancelTurn();
            else session->Stop();
            break;
        case Compare:
            s.compare = !s.compare;
            PositionInlineEdit();
            UpdateInlineEdit();
            pane.Focus();
            break;
        case Keep:
        case Revert:
            session->Resolve(session->File(), session->Change(), action == Keep);
            break;
        case Previous:
        case Next:
            NavigateEdit(action == Previous ? -1 : 1);
            break;
        case Close: {
            auto id = s.document;
            bool standalone = !s.chat;
            s.Hide();
            if (standalone && !session->Pending() && !session->Busy()) s.drafts.erase(id);
            if (IsActiveDocument(id) && HasActiveEditor()) FocusDocumentPresentation();
            break;
        }
        case Transfer: {
            if (session->Busy()) return;
            auto id = s.document;
            auto chat = s.chat;
            auto draft = pane.Prompt();
            if (!chat && !session->Pending()) {
                auto const& target = *s.drafts.at(id).target;
                auto selection = target.document.original->substr(target.firstByte, target.lastByte - target.firstByte);
                if (!selection.empty()) {
                    auto label = LocalizeFormat(L"InlineEditExcerpt", {to_hstring(target.document.tab.title)});
                    draft = label + L"\n" + to_hstring(selection) + L"\n\n" + draft;
                }
            }
            std::shared_ptr<chat::ChatView> page;
            if (chat) {
                page = agentChatViews.at(chat);
                ActivateDocument(chat);
            } else {
                if (!IsActiveDocument(id)) ActivateDocument(id);
                page = OpenAgentBeside();
            }
            if (!page || !page->ContinueEditing(session, draft)) {
                pane.Report(Localize(L"InlineEditTransferBusy"));
                return;
            }
            s.Hide();
            if (!chat) s.drafts.erase(id);
            break;
        }
        }
    } catch (hresult_error const& e) { ShowError(e.message()); }
    catch (std::exception const& e) { ShowError(to_hstring(e.what())); }

    bool MainWindow::InlinePending(std::uint64_t id) const {
        if (!inlineWorkspace) return false;
        auto it = inlineWorkspace->drafts.find(id);
        return it != inlineWorkspace->drafts.end() && it->second.edits &&
            (it->second.edits->Busy() || it->second.edits->Pending());
    }

    void MainWindow::ReleaseInlineEdits() {
        if (!inlineWorkspace) return;
        auto& s = *inlineWorkspace;
        if (s.active && (windowClosed || !workspaceDocuments.Find(s.document) ||
            (s.chat && !workspaceDocuments.Find(s.chat)))) s.Hide();
        std::erase_if(s.drafts, [&](auto const& item) {
            if (!windowClosed && workspaceDocuments.Find(item.first)) return false;
            if (auto edits = item.second.edits) edits->Stop();
            return true;
        });
    }

    Windows::Foundation::IAsyncOperation<bool> MainWindow::ConfirmDiscardEditsAsync() {
        auto lifetime = get_strong();
        ContentDialog dialog;
        dialog.XamlRoot(Root().XamlRoot());
        dialog.Title(box_value(Localize(L"AgentDiscardTitle")));
        dialog.Content(box_value(Localize(L"AgentDiscardMessage")));
        dialog.PrimaryButtonText(Localize(L"AgentDiscard"));
        dialog.CloseButtonText(Localize(L"Cancel"));
        dialog.DefaultButton(ContentDialogButton::Close);
        co_return co_await dialog.ShowAsync() == ContentDialogResult::Primary && !windowClosed;
    }
}
