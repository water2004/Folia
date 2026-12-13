#include "pch.h"
#include "agent/ChatHints.h"
#include "agent/ChatView.h"
#include "App.xaml.h"
#include "MainWindow.xaml.h"
#include "localization/Localization.h"

namespace winrt::Folia::implementation {
    using namespace Microsoft::UI::Xaml;
    using namespace Microsoft::UI::Xaml::Controls;

    namespace {
        struct ChatListEntry : implements<ChatListEntry, Windows::Foundation::IStringable> {
            ChatListEntry(std::string const& key, std::string const& name, bool pending)
                : id(key), title(name), waiting(pending) {}
            hstring ToString() const {
                auto text = to_hstring(title);
                return waiting ? Localize(L"ChatReviewPending") + L" · " + text : text;
            }
            std::string id;
            std::string title;
            bool waiting;
        };

        void UpdateTitleHint(TextBlock const& label) {
            chat::SetHint(label, label.IsTextTrimmed() ? label.Text() : hstring{});
        }

        std::string const& ChatId(Windows::Foundation::IInspectable const& item) {
            return get_self<ChatListEntry>(item.as<Windows::Foundation::IStringable>())->id;
        }
    }

    EditorGroup MainWindow::ChatDocumentGroup(std::uint64_t chatId) const {
        if (editorGroups.IsSplit()) {
            if (auto group = editorGroups.GroupOf(FindDocumentView(chatId))) return OtherEditorGroup(*group);
        }
        return editorGroups.ActiveGroup();
    }

    void MainWindow::OpenChatDocument(std::uint64_t chatDocument, std::string_view key, std::filesystem::path const& path, EditorSourceLocation location) {
        const auto destination = ChatDocumentGroup(chatDocument);
        std::uint64_t id{};
        if (auto owner = App::Current()->FindReferencedDocument(key, path, id, this)) {
            auto doc = owner->workspaceDocuments.Find(id);
            if (doc->editor) doc->editor->pendingLocation = location;
            if (owner == this && editorGroups.IsSplit()) {
                auto view = editorGroups.ViewFor(destination, id);
                ActivateView(view ? view : editorGroups.Add(destination, id));
                RefreshDocumentTabs();
            } else owner->ActivateDocument(id);
            if (owner != this) App::ActivateWorkspaceWindow(owner);
            owner->ApplyDocumentLocation();
        } else if (path.is_absolute()) {
            if (destination != editorGroups.ActiveGroup()) FocusOtherGroup();
            OpenWorkspaceFile(path, WorkspaceOpenMode::Keep, location);
        } else ShowError(Localize(L"ChatMissingReference"));
    }

    void MainWindow::ChatRowPrepared(FrameworkElement const& sender, DataContextChangedEventArgs const& args) {
        auto item = args.NewValue().try_as<Windows::Foundation::IStringable>();
        auto label = sender.as<TextBlock>();
        label.Text(item ? item.ToString() : hstring{});
        UpdateTitleHint(label);
    }

    void MainWindow::ChatTitleTrimmingChanged(TextBlock const& label, IsTextTrimmedChangedEventArgs const&) {
        UpdateTitleHint(label);
    }

    void MainWindow::RegisterAgentChats() {
        ChatSidebarTitle().Text(Localize(L"ChatSessions"));
        NewChatButton().Click(WindowEvent([this](auto const&, auto const&) { OpenAgentChat(); }));
        ChatList().ItemClick(WindowEvent([this](auto const&, ItemClickEventArgs const& args) {
            OpenAgentChat(ChatId(args.ClickedItem()));
        }));
        ChatList().AddHandler(UIElement::DoubleTappedEvent(), box_value(Input::DoubleTappedEventHandler(WindowEvent([this](auto const&, Input::DoubleTappedRoutedEventArgs const& args) {
            for (auto node = args.OriginalSource().try_as<DependencyObject>(); node && node != ChatList(); node = Media::VisualTreeHelper::GetParent(node)) {
                if (auto row = node.try_as<ListViewItem>()) {
                    if (auto item = ChatList().ItemFromContainer(row)) {
                        OpenAgentChat(ChatId(item), WorkspaceOpenMode::Keep);
                        args.Handled(true);
                    }
                    break;
                }
            }
        }))), true);
        ChatList().ContainerContentChanging(WindowEvent([this](auto const&, ContainerContentChangingEventArgs const& args) {
            auto row = args.ItemContainer();
            if (args.InRecycleQueue() || !args.Item()) {
                row.ContextFlyout(nullptr);
                return;
            }
            auto const& id = ChatId(args.Item());
            MenuFlyout menu;
            menu.MenuFlyoutPresenterStyle(DocumentActionsButton().Flyout().as<MenuFlyout>().MenuFlyoutPresenterStyle());
            for (auto const& [action, remove] : {std::pair{L"ChatRename", false}, std::pair{L"ChatDelete", true}}) {
                MenuFlyoutItem item;
                item.Text(Localize(action));
                item.Click(WindowEvent([this, id, remove](auto const&, auto const&) { ManageAgentChat(id, remove); }));
                menu.Items().Append(item);
            }
            row.ContextFlyout(menu);
        }));
    }

    void MainWindow::RefreshChatList() {
        try {
            auto active = workspaceDocuments.Active();
            auto selected = ChatList().SelectedItem();
            auto id = active->kind == WorkspaceTabKind::Chat ? active->chatId : selected ? ChatId(selected) : std::string{};
            auto chats = chat::Conversations();
            auto items = ChatList().Items();
            items.Clear();
            chatListIndex.clear();
            for (auto const& conversation : chats) {
                chatListIndex.emplace(conversation.id, static_cast<int>(items.Size()));
                auto doc = workspaceDocuments.FindChat(conversation.id);
                items.Append(make<ChatListEntry>(conversation.id, conversation.title, doc && ChatReviewPending(doc->id)));
            }
            SelectChatListItem(id);
        } catch (std::exception const& e) { ShowError(to_hstring(e.what())); }
        catch (hresult_error const& e) { ShowError(e.message()); }
    }

    void MainWindow::SelectChatListItem(std::string const& id) {
        auto found = chatListIndex.find(id);
        ChatList().SelectedIndex(found == chatListIndex.end() ? -1 : found->second);
    }

    void MainWindow::OpenAgentChat(std::string id, WorkspaceOpenMode mode) {
        if (windowClosed || closePending || closingDocument) return;
        try {
            chat::Conversation conversation;
            const bool created = id.empty();
            if (created) conversation = chat::NewConversation(to_string(Localize(L"ChatNew")));
            else {
                if (auto existing = App::Current()->FindChatWindow(id); existing && existing != this) {
                    auto tab = existing->workspaceDocuments.FindChat(id);
                    if (mode == WorkspaceOpenMode::Keep && existing->workspaceDocuments.Keep(tab->id)) existing->UpdateDocumentTab(tab->id);
                    existing->ActivateDocument(tab->id);
                    existing->Activate();
                    return;
                }
                conversation = chat::LoadConversation(id);
            }
            textInputController.FocusLeave();
            auto result = workspaceDocuments.OpenChat(conversation.id, conversation.title, created ? WorkspaceOpenMode::Keep : mode,
                [this, created](auto candidate) { return !created && CanReplaceWorkspacePreview(candidate); });
            if (result.created) PresentWorkspaceTab(result);
            else {
                ActivateDocument(result.document->id);
                UpdateDocumentTab(result.document->id);
            }
            if (created) RefreshChatList();
            else SelectChatListItem(conversation.id);
        } catch (std::exception const& e) { ShowError(to_hstring(e.what())); }
        catch (hresult_error const& e) { ShowError(e.message()); }
    }

    fire_and_forget MainWindow::ManageAgentChat(std::string id, bool remove) {
        auto owner = get_strong();
        try {
            auto conversation = chat::LoadConversation(id);
            ContentDialog dialog;
            dialog.XamlRoot(Root().XamlRoot());
            dialog.Title(box_value(Localize(remove ? L"ChatDelete" : L"ChatRename")));
            dialog.PrimaryButtonText(Localize(remove ? L"ChatDelete" : L"Save"));
            dialog.CloseButtonText(Localize(L"Cancel"));
            TextBox name;
            if (remove) dialog.Content(box_value(Localize(L"ChatDeleteConfirm")));
            else {
                name.Text(to_hstring(conversation.title));
                name.MaxLength(90);
                dialog.Content(name);
            }
            if (co_await dialog.ShowAsync() != ContentDialogResult::Primary || windowClosed) co_return;
            if (remove) {
                if (auto existing = App::Current()->FindChatWindow(id)) {
                    auto tab = existing->workspaceDocuments.FindChat(id);
                    if (existing->closingDocument || existing->closePending || !tab) {
                        ShowError(Localize(L"ChatCloseBusy"));
                        co_return;
                    }
                    if (auto view = existing->agentChatViews.find(tab->id); view != existing->agentChatViews.end())
                        view->second->Stop();
                    // The explicit delete confirmation also covers an unsaved reply.
                    existing->CloseEditorViewAsync(existing->FindDocumentView(tab->id), TabCloseReason::DeleteConversation);
                    if (existing->workspaceDocuments.FindChat(id)) {
                        ShowError(Localize(L"ChatCloseBusy"));
                        co_return;
                    }
                }
                chat::DeleteConversation(id);
            } else if (!name.Text().empty()) {
                conversation = chat::RenameConversation(id, to_string(name.Text()));
                if (auto existing = App::Current()->FindChatWindow(id)) {
                    auto tab = existing->workspaceDocuments.FindChat(id);
                    existing->workspaceDocuments.Keep(tab->id);
                    tab->chatTitle = conversation.title;
                    if (auto found = existing->agentChatViews.find(tab->id); found != existing->agentChatViews.end())
                        found->second->SetTitle(conversation.title);
                    existing->UpdateDocumentTab(tab->id);
                    if (existing->IsActiveDocument(tab->id)) existing->UpdateDocumentInfo();
                }
            }
            RefreshChatList();
        } catch (std::exception const& error) { if (!windowClosed) ShowError(to_hstring(error.what())); }
        catch (hresult_error const& error) { if (!windowClosed) ShowError(error.message()); }
    }

    Windows::Foundation::IAsyncOperation<bool> MainWindow::ConfirmChatCloseAsync(std::uint64_t id) {
        auto found = agentChatViews.find(id);
        if (found == agentChatViews.end()) co_return true;
        auto page = found->second;
        if (page->ReviewPending() && !co_await ConfirmDiscardEditsAsync()) co_return false;
        if (page->SavePendingReply()) co_return true;
        auto lifetime = get_strong();
        auto tab = workspaceDocuments.Find(id);
        if (!tab || windowClosed) co_return false;
        ContentDialog dialog;
        dialog.XamlRoot(Root().XamlRoot());
        dialog.Title(box_value(Localize(L"ChatUnsavedReplyTitle")));
        dialog.Content(box_value(LocalizeFormat(L"ChatUnsavedReplyMessage", {to_hstring(tab->chatTitle)})));
        dialog.PrimaryButtonText(Localize(L"ChatDiscardReply"));
        dialog.CloseButtonText(Localize(L"Cancel"));
        dialog.DefaultButton(ContentDialogButton::Close);
        co_return co_await dialog.ShowAsync() == ContentDialogResult::Primary && !windowClosed;
    }

    bool MainWindow::ChatReviewPending(std::uint64_t id) const {
        auto view = agentChatViews.find(id);
        return view != agentChatViews.end() && view->second->ReviewPending();
    }

    void MainWindow::RefreshChatReview(std::string const& chatId) {
        if (windowClosed) return;
        // A conversation stays in the sidebar after its tab closes or moves.
        auto doc = workspaceDocuments.FindChat(chatId);
        auto row = chatListIndex.find(chatId);
        if (row == chatListIndex.end()) return;
        auto index = static_cast<std::uint32_t>(row->second);
        auto items = ChatList().Items();
        if (index >= items.Size()) return;
        auto item = items.GetAt(index).as<Windows::Foundation::IStringable>();
        auto entry = get_self<ChatListEntry>(item);
        bool waiting = doc && ChatReviewPending(doc->id);
        if (entry->id != chatId || entry->waiting == waiting) return;
        auto selected = ChatList().SelectedIndex();
        items.SetAt(index, make<ChatListEntry>(chatId, entry->title, waiting));
        if (selected == row->second) ChatList().SelectedIndex(selected);
    }

    chat::ViewHost MainWindow::ChatHostFor(std::shared_ptr<WorkspaceDocument> const& document) {
        auto window = get_weak();
        chat::ViewHost host;
        host.window = WindowHandle();
        host.changeTextLayout = [window](TextLayoutOptions const& value) {
            if (auto main = window.get(); main && !main->windowClosed) main->ChangeTextLayout(TextLayoutTarget::Chat, value);
        };
        BindChatDocuments(host, document->id);
        host.reviewChanged = [window, chatId = document->chatId, id = document->id](bool pendingChanged) {
            if (auto main = window.get(); main && !main->windowClosed) {
                if (pendingChanged) {
                    main->UpdateDocumentTab(id);
                    main->RefreshChatReview(chatId);
                }
                main->RefreshInlineReview(id);
            }
        };
        host.reveal = [window, id = document->id](bool focus) {
            if (auto main = window.get()) main->ShowAgentChange(id, focus);
        };
        host.currentFolder = [window] {
            if (auto main = window.get()) return main->folderExplorer.RootPath();
            return std::filesystem::path{};
        };
        host.openDocument = [window, chatId = document->id](auto const& link, auto const& docs) {
            if (auto main = window.get()) {
                auto target = chat::ResolveDocumentLink(link, docs);
                if (!target) { main->ShowError(Localize(L"ChatMissingReference")); return; }
                auto const& [ref, location] = *target;
                main->OpenChatDocument(chatId, ref.tabKey, std::wstring(to_hstring(ref.path)), location);
            }
        };
        host.split = [window] { if (auto main = window.get()) main->SplitEditor(); };
        host.newChat = [window] { if (auto main = window.get()) main->OpenAgentChat(); };
        host.rename = [window, id = document->chatId] { if (auto main = window.get()) main->ManageAgentChat(id, false); };
        host.settings = [window] {
            if (auto main = window.get()) {
                main->OpenSettingsTab();
                if (main->settingsView) main->settingsView->Navigate(SettingsView::Page::Providers);
            }
        };
        host.keep = [window, id = document->id] {
            if (auto main = window.get(); main && main->workspaceDocuments.Keep(id)) main->UpdateDocumentTab(id);
        };
        host.changed = [window, id = document->id](chat::Conversation const& conversation) {
            if (auto main = window.get()) {
                if (auto tab = main->workspaceDocuments.Find(id)) {
                    tab->chatTitle = conversation.title;
                    main->UpdateDocumentTab(id);
                    if (main->IsActiveDocument(id)) main->UpdateDocumentInfo();
                    if (main->workspacePane == WorkspacePane::Chats) main->RefreshChatList();
                }
            }
        };
        return host;
    }

    void MainWindow::TakeChatPage(MainWindow& source, std::shared_ptr<WorkspaceDocument> const& document) {
        auto page = source.agentChatViews.extract(document->id);
        if (page.empty()) return;
        auto& chat = page.mapped();
        for (auto const& host : {source.AgentChatHost(), source.OtherAgentChatHost()}) {
            if (host.Content() == chat->Element()) {
                host.Content(nullptr);
                host.UpdateLayout();
            }
        }
        chat->Rehost(ChatHostFor(document));
        chat->SetTheme(themeProfile);
        chat->SetMediaDisplaySettings(appSettings.media);
        chat->SetTextLayout(appSettings.textLayouts.chat);
        agentChatViews.insert(std::move(page));
    }

    std::shared_ptr<chat::ChatView> MainWindow::AgentPageFor(std::shared_ptr<WorkspaceDocument> const& document) {
        if (!document || document->kind != WorkspaceTabKind::Chat) return {};
        if (auto found = agentChatViews.find(document->id); found != agentChatViews.end()) return found->second;
        auto page = chat::ChatView::Create(chat::LoadConversation(document->chatId), ChatHostFor(document), themeProfile,
            appSettings.media, appSettings.textLayouts.chat);
        agentChatViews.emplace(document->id, page);
        return page;
    }

    void MainWindow::UpdateAgentChatPages() {
        UpdateInlineEdit();
        auto assign = [](ContentControl const& host, std::shared_ptr<chat::ChatView> const& view) {
            auto desired = view ? view->Element().as<Windows::Foundation::IInspectable>() : nullptr;
            if (host.Content() != desired) host.Content(desired);
            host.Visibility(view ? Visibility::Visible : Visibility::Collapsed);
        };
        if (agentChatViews.empty() && workspaceDocuments.Active()->kind != WorkspaceTabKind::Chat) return;
        auto active = workspaceDocuments.Active();
        auto passiveView = editorGroups.Find(editorGroups.Selected(OtherEditorGroup(editorGroups.ActiveGroup())));
        auto passive = passiveView ? workspaceDocuments.Find(passiveView->document) : nullptr;
        try {
            auto activePage = AgentPageFor(active);
            auto passivePage = AgentPageFor(passive);
            if (activePage) activePage->ShowSplit(!editorGroups.IsSplit());
            if (passivePage) passivePage->ShowSplit(false);
            auto front = AgentChatHost();
            auto back = OtherAgentChatHost();
            const bool entering = activePage && front.Content() != activePage->Element();
            if (passivePage && front.Content() == passivePage->Element()) front.Content(nullptr);
            if (activePage && back.Content() == activePage->Element()) back.Content(nullptr);
            assign(front, activePage);
            assign(back, passivePage);
            if (entering) {
                SelectChatListItem(active->chatId);
                DispatcherQueue().TryEnqueue([page = std::weak_ptr(activePage), window = get_weak(), id = active->id] {
                    if (auto main = window.get(); main && main->IsActiveDocument(id))
                        if (auto view = page.lock()) view->Activate();
                });
            }
        } catch (std::exception const& e) { ShowError(to_hstring(e.what())); }
        catch (hresult_error const& e) { ShowError(e.message()); }
    }

    void MainWindow::UpdateAgentChatTheme() {
        UpdateInlineEdit(true);
        for (auto const& [_, chat] : agentChatViews) chat->SetTheme(themeProfile);
    }

    void MainWindow::UpdateAgentChatMedia() {
        UpdateInlineEdit(true);
        for (auto const& [_, chat] : agentChatViews) chat->SetMediaDisplaySettings(appSettings.media);
    }

    void MainWindow::ReleaseClosedAgentChats() {
        ReleaseInlineEdits();
        std::erase_if(agentChatViews, [&](auto const& item) {
            if (workspaceDocuments.Find(item.first)) return false;
            item.second->Stop();
            return true;
        });
        if (agentChatViews.empty() && workspaceDocuments.Active()->kind != WorkspaceTabKind::Chat) {
            AgentChatHost().Content(nullptr);
            AgentChatHost().Visibility(Visibility::Collapsed);
            OtherAgentChatHost().Content(nullptr);
            OtherAgentChatHost().Visibility(Visibility::Collapsed);
        } else UpdateAgentChatPages();
    }
}
