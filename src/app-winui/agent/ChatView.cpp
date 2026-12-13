#include "pch.h"
#include "agent/ChatHints.h"
#include "agent/ChatView.h"
#include "agent/ChatTextLayout.h"
#include "ui/ControlHelpers.h"
#include "workspace/WorkspaceIcons.h"
#include <shobjidl.h>
#include <winrt/Windows.ApplicationModel.DataTransfer.h>
#include <winrt/Windows.Storage.Pickers.h>
#include <winrt/Windows.System.h>
#include <winrt/Microsoft.UI.Input.h>
#include <winrt/Microsoft.UI.Xaml.Automation.h>
#include <wil/resource.h>

import folia.ai.providers;

namespace winrt::Folia::chat {
    using namespace ui;
    using namespace models;
    using namespace Microsoft::UI::Xaml;
    using namespace Microsoft::UI::Xaml::Controls;

    namespace {
        void Label(Button const& button, wchar_t const* key) {
            auto name = Localize(key);
            Automation::AutomationProperties::SetName(button, name);
            SetHint(button, name);
        }

    }

    ChatView::ChatView(Conversation conversation, ViewHost host)
        : conversation_(std::move(conversation)), host_(std::move(host)) {}

    ChatView::~ChatView() {
        edits_->changed = {};
        Stop();
    }

    void ChatView::Stop() noexcept {
        cancellation_.request_stop();
        editGrant_.request_stop();
        edits_->Stop();
    }

    void ChatView::ConnectReview() {
        edits_->changed = [weak = weak_from_this()] {
            if (auto self = weak.lock()) self->ReviewChanged();
        };
        review_.act = [weak = weak_from_this()](ReviewAction action, std::size_t file, std::size_t change) {
            auto self = weak.lock();
            if (!self) return;
            auto edits = self->edits_;
            if (action == ReviewAction::Keep || action == ReviewAction::Revert)
                edits->Resolve(file, change, action == ReviewAction::Keep);
            else if (edits->Select(file, change) && self->host_.reveal)
                self->host_.reveal(action == ReviewAction::Rewrite);
        };
    }

    bool ChatView::ContinueEditing(std::shared_ptr<EditSession> const& incoming, hstring const& draft) {
        if (busy_ || edits_->Busy() || incoming->Busy()) return false;
        if (!edits_->Incorporate(*incoming)) return false;
        if (!draft.empty()) {
            auto text = input_.Text();
            if (!text.empty()) text = text + L"\n\n";
            input_.Text(text + draft);
            input_.SelectionStart(static_cast<int>(input_.Text().size()));
        }
        KeepPreview();
        input_.Focus(FocusState::Programmatic);
        return true;
    }

    void ChatView::ReviewChanged() noexcept {
        try {
            const bool pending = review_.Pending();
            review_.Refresh(edits_->Files(), edits_->File(), edits_->Change(), edits_->Busy());
            if (edits_->Pending()) SizeReview();
            if (pending != edits_->Pending()) {
                if (edits_->Pending()) allowDirectEdits_ = false;
                ArrangeComposer();
                RefreshAccessLabel();
            }
            if (!edits_->Error().empty()) Report(edits_->Error());
            else if (pending && !busy_ && lastReviewError_) Report({});
            lastReviewError_ = !edits_->Error().empty();
            send_.IsEnabled(!edits_->Busy());
            accessChip_.IsEnabled(!edits_->Busy());
            if (host_.reviewChanged) host_.reviewChanged(pending != edits_->Pending());
        } catch (...) { ::OutputDebugStringW(L"Folia: review indicators unavailable.\n"); }
    }

    void ChatView::SizeReview() {
        if (!review_.Pending()) return;
        const auto viewport = root_.ActualHeight() - transcript_->Header().ActualHeight();
        const auto available = viewport - composer_.Margin().Bottom - inputCard_.ActualHeight() - composer_.Spacing();
        // Leave some of the preceding reply visible. On short screens the
        // review takes priority, and its own diff scrolls inside the card.
        const auto conversation = std::clamp(available - 230., 0., viewport > 0 ? viewport * .25 : 0.);
        review_.SetMaxHeight((std::max)(0., available - conversation));
    }

    std::shared_ptr<ChatView> ChatView::Create(Conversation conversation, ViewHost host, folia::ThemeProfile const& theme,
        MediaDisplaySettings const& media, TextLayoutOptions const& layout) {
        auto view = std::shared_ptr<ChatView>(new ChatView(std::move(conversation), std::move(host)));
        view->Build(theme, media, layout);
        return view;
    }

    void ChatView::SetTheme(folia::ThemeProfile const& theme) {
        palette_.Apply(theme.colors);
        review_.SetTheme(palette_);
        modelPicker_->SetPalette(palette_);
        transcript_->SetTheme(theme);
        if (textLayout_) textLayout_->SetTheme(theme);
    }

    void ChatView::SetTextLayout(TextLayoutOptions const& layout) {
        if (textLayout_) textLayout_->SetOptions(layout);
        transcript_->SetTextLayout(layout);
        input_.FontSize(14.0 * layout.font / 100.0);
        composer_.MaxWidth(ChatColumnMaxWidth(layout) - 8.0);
    }

    void ChatView::Build(folia::ThemeProfile const& theme, MediaDisplaySettings const& media, TextLayoutOptions const& layout) {
        const auto weak = weak_from_this();
        auto click = [weak](auto member) {
            return [weak, member](auto const&, auto const&) { if (auto view = weak.lock()) ((*view).*member)(); };
        };
        palette_.Apply(theme.colors);
        transcript_ = ChatTranscript::Create(conversation_.id, theme, media, layout);
        transcript_->SetTitle(to_hstring(conversation_.title));
        transcript_->openDocument = [weak](auto const& link, auto const& documents) {
            if (auto view = weak.lock(); view && view->host_.openDocument) view->host_.openDocument(link, documents);
        };
        transcript_->retry = [weak] { if (auto self = weak.lock()) self->StartTurn(true); };
        Put(root_, transcript_->Element(), 0);
        if (auto last = transcript_->LastReply(); last && !transcript_->EndsWithCompaction()) {
            usageModel_ = last->modelId;
            usedTokens_ = last->usage.inputTokens;
            cachedTokens_ = last->usage.cachedInputTokens;
        }
        composer_.Spacing(4);
        composer_.Margin({12, 0, 12, 10});
        empty_.Text(Localize(L"ChatEmpty"));
        empty_.FontSize(20);
        empty_.HorizontalAlignment(HorizontalAlignment::Center);
        empty_.Margin({0, 0, 0, 14});
        composer_.Children().Append(empty_);
        status_.TextWrapping(TextWrapping::Wrap);
        status_.Style(ui::ResourceStyle(L"SettingsHintTextStyle"));
        Report({});
        composer_.Children().Append(status_);
        ConnectReview();
        review_.SetTheme(palette_);
        auto resize = [weak](auto const&, auto const&) {
            if (auto view = weak.lock()) view->SizeReview();
        };
        root_.SizeChanged(resize);
        transcript_->Header().SizeChanged(resize);
        inputCard_.SizeChanged(resize);
        composer_.Children().Append(review_.Element());
        inputCard_.Style(ui::ResourceStyle(L"ChatComposerCardStyle"));
        Grid editor;
        Rows(editor, {false, false, false});
        Columns(editor, {true, false});
        editor.RowSpacing(3);
        input_.Style(ui::ResourceStyle(L"ChatComposerInputStyle"));
        auto clear = Microsoft::UI::Xaml::Media::SolidColorBrush(Microsoft::UI::Colors::Transparent());
        for (auto key : {L"TextControlBackground", L"TextControlBackgroundPointerOver", L"TextControlBackgroundFocused",
                         L"TextControlBorderBrush", L"TextControlBorderBrushPointerOver", L"TextControlBorderBrushFocused"})
            input_.Resources().Insert(box_value(hstring(key)), clear);
        input_.AcceptsReturn(true);
        input_.TextWrapping(TextWrapping::Wrap);
        input_.MinHeight(42);
        input_.MaxHeight(162);
        input_.PlaceholderText(Localize(L"ChatPrompt"));
        input_.MaxLength(maxQuestionBytes);
        extras_ = ChatComposerExtras::Create(input_, [weak] {
            if (auto view = weak.lock()) return view->host_.tabs();
            return std::vector<OpenTab>{};
        },
            [weak] { if (auto view = weak.lock()) return view->conversation_.folder; return std::filesystem::path{}; },
            [weak](hstring const& message) { if (auto view = weak.lock()) view->Report(message); });
        input_.TextChanging([weak](auto const&, auto const&) {
            if (auto view = weak.lock(); view && view->host_.keep && !view->input_.Text().empty()) view->KeepPreview();
        });
        extras_->imageAdded = [weak] { if (auto view = weak.lock()) view->KeepPreview(); };
        extras_->command = [weak](auto const& name) { if (auto self = weak.lock()) self->Command(name); };
        Put(editor, extras_->Element(), 0);
        Grid::SetColumnSpan(extras_->Element(), 2);
        Put(editor, input_, 1);
        input_.TextCompositionStarted([weak](auto const&, auto const&) { if (auto view = weak.lock()) view->composing_ = true; });
        input_.TextCompositionEnded([weak](auto const&, auto const&) { if (auto view = weak.lock()) view->composing_ = false; });
        input_.PreviewKeyDown([weak](auto const&, Input::KeyRoutedEventArgs const& args) {
            auto view = weak.lock();
            if (!view || view->composing_) return;
            using Windows::System::VirtualKey;
            auto shift = Microsoft::UI::Input::InputKeyboardSource::GetKeyStateForCurrentThread(VirtualKey::Shift);
            using Windows::UI::Core::CoreVirtualKeyStates;
            if (static_cast<unsigned>(shift) & static_cast<unsigned>(CoreVirtualKeyStates::Down)) return;
            if (view->extras_->HandleKey(args.Key())) { args.Handled(true); return; }
            if (!view->busy_ && args.Key() == VirtualKey::Enter) {
                args.Handled(true);
                view->Send();
            }
        });

        Columns(bar_, {false, false, true, false, false});
        bar_.ColumnSpacing(3);
        mention_.Style(ui::ResourceStyle(L"ChatActionStyle"));
        mention_.Content(MakeWorkspaceIcon(WorkspaceIcon::Add));
        Label(mention_, L"ChatAddContent");
        MenuFlyout attachments;
        attachments.Placement(Primitives::FlyoutPlacementMode::TopEdgeAlignedLeft);
        MenuFlyoutItem mention, image;
        mention.Icon(SymbolIcon(Symbol::Document));
        image.Icon(SymbolIcon(Symbol::Pictures));
        mention.Text(Localize(L"ChatMention")); mention.KeyboardAcceleratorTextOverride(L"@");
        image.Text(Localize(L"ChatAddImage"));
        mention.Click([weak](auto const&, auto const&) { if (auto self = weak.lock()) self->extras_->BeginMention(); });
        image.Click([weak](auto const&, auto const&) { if (auto self = weak.lock()) self->PickImages(); });
        attachments.Items().Append(mention); attachments.Items().Append(image);
        attachments.Opening([weak, image](auto const&, auto const&) {
            if (auto self = weak.lock()) {
                auto i = self->modelPicker_->SelectedIndex();
                image.IsEnabled(i >= 0 && self->routes_.at(i).model.vision);
            }
        });
        mention_.Flyout(attachments);
        Put(bar_, mention_, 0);
        accessChip_.Style(ui::ResourceStyle(L"ChatActionStyle"));
        accessChip_.Name(L"ChatAccessButton");
        accessLabel_.Style(ui::ResourceStyle(L"ChatModelPickerSecondaryLabelStyle"));
        accessLabel_.FontSize(12);
        accessLabel_.TextTrimming(TextTrimming::CharacterEllipsis);
        accessChip_.Content(accessLabel_);
        Label(accessChip_, L"ChatAccess");
        Put(bar_, accessChip_, 0, 1);
        usage_.Name(L"ChatContextUsage");
        usage_.Style(ui::ResourceStyle(L"ChatModelPickerSecondaryLabelStyle"));
        usage_.FontSize(11);
        usage_.Margin({2, 0, 4, 0});
        contextMeter_.Orientation(Orientation::Horizontal);
        contextMeter_.HorizontalAlignment(HorizontalAlignment::Right);
        contextMeter_.VerticalAlignment(VerticalAlignment::Center);
        contextRing_.Style(ui::ResourceStyle(L"FoliaProgressRingStyle"));
        ui::SetProgress(contextRing_, 0.);
        contextRing_.Width(16); contextRing_.Height(16);
        contextRing_.MinWidth(0); contextRing_.MinHeight(0);
        contextMeter_.Children().Append(contextRing_);
        contextMeter_.Children().Append(usage_);
        Put(transcript_->Header(), contextMeter_, 0, 2);
        if (host_.rename) {
            Button rename;
            rename.Style(ui::ResourceStyle(L"ChatActionStyle"));
            FontIcon pencil;
            pencil.Glyph(L"\uE70F"); pencil.FontSize(13);
            rename.Content(pencil);
            Label(rename, L"ChatRename");
            rename.Click([weak](auto const&, auto const&) { if (auto self = weak.lock()) self->host_.rename(); });
            Put(transcript_->Header(), rename, 0, 3);
        }
        modelPicker_ = std::make_unique<ChatModelPicker>(
            [weak](int index) {
                if (auto view = weak.lock(); view && !view->busy_) {
                    view->SelectModel(index);
                    view->SaveOptions();
                }
            },
            [weak](std::string level) {
                if (auto view = weak.lock(); view && !view->busy_) {
                    view->conversation_.effort = std::move(level);
                    view->SaveOptions();
                }
            },
            [weak] { if (auto view = weak.lock()) view->host_.settings(); });
        modelPicker_->SetPalette(palette_);
        Put(bar_, modelPicker_->Element(), 0, 3);
        split_.Style(ui::ResourceStyle(L"ChatActionStyle"));
        auto splitIcon = MakeWorkspaceIcon(WorkspaceIcon::SplitEditor);
        splitIcon.Width(15); splitIcon.Height(15);
        split_.Content(splitIcon);
        Label(split_, L"SplitEditor");
        split_.Visibility(host_.split ? Visibility::Visible : Visibility::Collapsed);
        split_.Click([weak](auto const&, auto const&) { if (auto self = weak.lock(); self && self->host_.split) self->host_.split(); });
        if (host_.changeTextLayout) {
            Button typography;
            typography.Name(L"ChatTextLayoutButton");
            typography.Style(ui::ResourceStyle(L"ChatActionStyle"));
            textLayout_ = ui::AttachTextLayoutFlyout(typography, layout, [weak](TextLayoutOptions const& value) {
                if (auto view = weak.lock(); view && view->host_.changeTextLayout) view->host_.changeTextLayout(value);
            });
            textLayout_->SetTheme(theme);
            Put(transcript_->Header(), typography, 0, 4);
        }
        Put(transcript_->Header(), split_, 0, 5);
        SetTextLayout(layout);
        openTabs_.Text(Localize(L"ChatAllowOpenTabs"));
        web_.Name(L"ChatWebSearch");
        for (auto const& [button, icon, key] : {std::tuple{stop_, WorkspaceIcon::Stop, L"ChatStop"},
            std::tuple{send_, WorkspaceIcon::Send, L"ChatSend"}}) {
            button.Style(ui::ResourceStyle(L"ChatSendStyle"));
            button.Background(palette_.accent);
            button.Foreground(palette_.onAccent);
            button.Content(MakeWorkspaceIcon(icon, palette_.onAccent));
            Label(button, key);
        }
        SetHint(send_, Localize(L"ChatSendKeys"));
        Put(bar_, stop_, 0, 4);
        Put(bar_, send_, 0, 4);
        Put(editor, bar_, 2);
        Grid::SetColumnSpan(bar_, 2);
        inputCard_.Child(editor);
        composer_.Children().Append(inputCard_);
        Put(root_, composer_, 0);
        composer_.SizeChanged([weak](auto const&, auto const& args) {
            if (auto view = weak.lock()) {
                view->transcript_->SetInset(args.NewSize().Height + 10);
                bool narrow = args.NewSize().Width < 450;
                view->usage_.Visibility(narrow ? Visibility::Collapsed : Visibility::Visible);
                view->accessLabel_.MaxWidth(narrow ? (std::max)(48., args.NewSize().Width * .22) : 150.);
                view->modelPicker_->Element().MaxWidth((std::max)(60., (std::min)(230., args.NewSize().Width * 0.44)));
            }
        });
        openTabs_.IsChecked(conversation_.openTabs);
        web_.IsChecked(conversation_.search);
        SetFolder(conversation_.folder);
        openTabs_.Click([weak](auto const&, auto const&) {
            if (auto self = weak.lock(); self && !self->busy_) {
                self->allowDirectEdits_ = false;
                self->SaveOptions();
            }
        });
        web_.Click([weak](auto const&, auto const&) {
            if (auto view = weak.lock(); view && !view->busy_) {
                view->conversation_.search = view->web_.IsChecked();
                view->SaveOptions();
            }
        });
        readPages_.Text(Localize(L"ChatAllowPageRead"));
        readPages_.Click([weak](auto const&, auto const&) {
            if (auto view = weak.lock(); view && !view->busy_) {
                view->conversation_.readPages = view->readPages_.IsChecked();
                view->SaveOptions();
            }
        });
        send_.Click(click(&ChatView::Send));
        stop_.Click([weak](auto const&, auto const&) {
            if (auto view = weak.lock()) view->CancelTurn();
        });
        RefreshProfiles();
        RefreshAccessLabel();
        SetBusy(false);
        ArrangeComposer();
    }

    void ChatView::SetTitle(std::string title) {
        conversation_.title = std::move(title);
        transcript_->SetTitle(to_hstring(conversation_.title));
    }

    void ChatView::Activate() {
        if (!busy_) RefreshProfiles();
        input_.Focus(FocusState::Programmatic);
    }

    void ChatView::RefreshProfiles() {
        routes_.clear();
        std::vector<hstring> choices;
        int active = -1;
        for (auto& choice : AvailableModels()) {
            choices.push_back(to_hstring(choice.label));
            if (choice.model.id == conversation_.model) active = static_cast<int>(routes_.size());
            auto tools = ResolveHostedTools(choice.model, choice.provider);
            routes_.push_back({std::move(choice.model), tools.search.has_value(), tools.pages});
        }
        if (active < 0 && conversation_.model.empty() && !routes_.empty()) active = 0;
        modelPicker_->SetModels(choices, active);
        SelectModel(active);
    }

    void ChatView::SelectModel(int index) {
        auto route = index >= 0 ? &routes_.at(index) : nullptr;
        auto chosen = route ? &route->model : nullptr;
        if (chosen && conversation_.model != chosen->id) {
            conversation_.model = chosen->id;
            conversation_.effort.clear();
        }
        const bool hostedSearch = route && route->hostedSearch;
        auto pages = route ? route->pages : folia::ai::PageAccess::None;
        web_.Text(Localize(pages == folia::ai::PageAccess::WithSearch ? L"ChatSearchAndBrowse" :
            hostedSearch ? L"ChatAllowSearch" : L"ChatSearchUnavailable"));
        const bool independent = folia::ai::SeparatePageTool(pages);
        readPages_.Visibility(independent ? Visibility::Visible : Visibility::Collapsed);
        readPages_.IsChecked(independent && conversation_.readPages);
        readPages_.IsEnabled(independent && !busy_);
        web_.IsEnabled(hostedSearch && !busy_);
        extras_->SetVision(chosen && chosen->vision);
        web_.IsChecked(hostedSearch && conversation_.search);
        if (chosen) modelPicker_->SetReasoning(chosen->efforts, chosen->ResolveEffort(conversation_.effort));
        else modelPicker_->SetReasoning({}, {});
        UpdateUsage();
    }

    void ChatView::RefreshAccessLabel() {
        auto const& folder = conversation_.folder;
        auto label = Localize(conversation_.readOnly ? L"ChatModeRead" :
            allowDirectEdits_ && !edits_->Pending() ? L"ChatModeDirect" : L"ChatModeReview");
        auto hint = label + L"\n" + Localize(openTabs_.IsChecked() ? L"ChatOpenTabs" : L"ChatMentionsOnly");
        if (!folder.empty()) {
            hint = hint + L"\n" + hstring(folder.native());
            label = label + L" · " + hstring(folder.filename().empty() ? folder.native() : folder.filename().native());
        }
        accessLabel_.Text(label);
        accessLabel_.Foreground(allowDirectEdits_ ? palette_.accent : palette_.muted);
        SetHint(accessChip_, hint);
        Automation::AutomationProperties::SetName(accessChip_, Localize(L"ChatAccess") + L" · " + label);
    }

    void ChatView::UpdateUsage() {
        auto index = modelPicker_->SelectedIndex();
        contextMeter_.Visibility(index < 0 ? Visibility::Collapsed : Visibility::Visible);
        if (index < 0) return;
        auto const& model = routes_.at(index).model;
        auto used = usageModel_ == model.id ? usedTokens_ : std::nullopt;
        auto limit = model.maxInputTokens;
        auto compact = [](std::uint64_t n) {
            if (n < 1000) return to_hstring(n);
            return to_hstring(std::format("{:.1f}k", n / 1000.));
        };
        auto label = used ? compact(*used) : hstring(L"—");
        if (limit) label = label + L" / " + compact(*limit);
        ui::SetProgress(contextRing_, used && limit && *limit ? static_cast<double>(*used) / *limit : 0.);
        usage_.Text(label);
        auto hint = LocalizeFormat(L"ChatUsageHint", {used ? to_hstring(*used) : Localize(L"ChatNotReported"),
            limit ? to_hstring(*limit) : Localize(L"ChatNotConfigured")});
        if (used && cachedTokens_) hint = hint + L"\n" + LocalizeFormat(L"ChatCachedUsage", {to_hstring(*cachedTokens_)});
        SetHint(contextMeter_, hint);
        Automation::AutomationProperties::SetName(contextMeter_, hint);
    }

    void ChatView::ArrangeComposer() {
        bool empty = transcript_->Empty() && !edits_->Pending();
        empty_.Visibility(empty ? Visibility::Visible : Visibility::Collapsed);
        composer_.VerticalAlignment(empty ? VerticalAlignment::Center : VerticalAlignment::Bottom);
    }

    void ChatView::KeepPreview() {
        if (auto keep = std::exchange(host_.keep, {})) keep();
    }

    void ChatView::SaveOptions() {
        if (busy_) return;
        conversation_.openTabs = openTabs_.IsChecked();
        RefreshAccessLabel();
        try { SaveConversationOptions(conversation_); KeepPreview(); }
        catch (std::exception const& error) { Report(to_hstring(error.what())); }
    }

    void ChatView::SetFolder(std::filesystem::path path) {
        if (busy_) return;
        if (conversation_.folder != path) allowDirectEdits_ = false;
        conversation_.folder = std::move(path);
        BuildAccessMenu();
    }

    void ChatView::BuildAccessMenu() {
        auto const& folder = conversation_.folder;
        if (auto previous = accessChip_.Flyout().try_as<MenuFlyout>()) previous.Items().Clear();
        MenuFlyout menu;
        menu.Placement(Primitives::FlyoutPlacementMode::TopEdgeAlignedLeft);
        const auto weak = weak_from_this();
        RadioMenuFlyoutItem read, review, direct;
        auto mode = [&](RadioMenuFlyoutItem const& item, wchar_t const* key, bool readOnly, bool automatic) {
            item.Text(Localize(key));
            item.GroupName(to_hstring(conversation_.id));
            item.Click([weak, readOnly, automatic](auto const&, auto const&) {
                if (auto self = weak.lock(); self && !self->busy_) {
                    self->conversation_.readOnly = readOnly;
                    self->allowDirectEdits_ = automatic;
                    self->SaveOptions();
                }
            });
            menu.Items().Append(item);
        };
        mode(read, L"ChatModeRead", true, false);
        mode(review, L"ChatReviewEach", false, false);
        mode(direct, L"ChatDirectSession", false, true);
        menu.Opening([weak, read, review, direct](auto const&, auto const&) {
            if (auto self = weak.lock()) {
                direct.IsEnabled(!self->edits_->Pending());
                read.IsChecked(self->conversation_.readOnly);
                review.IsChecked(!self->conversation_.readOnly && !self->allowDirectEdits_);
                direct.IsChecked(self->allowDirectEdits_);
            }
        });
        menu.Items().Append(MenuFlyoutSeparator());
        menu.Items().Append(openTabs_);
        MenuFlyoutSubItem workspace;
        workspace.Text(folder.empty() ? Localize(L"ChatWorkspace") : hstring(folder.native()));
        menu.Items().Append(workspace);
        menu.Items().Append(MenuFlyoutSeparator());
        menu.Items().Append(web_);
        menu.Items().Append(readPages_);
        auto add = [&](wchar_t const* label, auto action) {
            MenuFlyoutItem item;
            item.Text(Localize(label));
            item.Click([weak, action](auto const&, auto const&) {
                if (auto view = weak.lock()) action(*view);
            });
            workspace.Items().Append(item);
        };
        add(L"ChatNoWorkspace", [](auto& view) { view.SetFolder({}); view.SaveOptions(); });
        add(L"ChatUseCurrentFolder", [](auto& view) {
            auto folder = view.host_.currentFolder();
            if (folder.empty()) view.Report(Localize(L"ChatNoCurrentFolder"));
            else { view.SetFolder(std::move(folder)); view.SaveOptions(); }
        });
        add(L"ChatChooseFolder", [](auto& view) { view.PickFolder(); });
        accessChip_.Flyout(menu);
        RefreshAccessLabel();
    }

    fire_and_forget ChatView::PickFolder() {
        auto weak = weak_from_this();
        try {
            Windows::Storage::Pickers::FolderPicker picker;
            picker.as<IInitializeWithWindow>()->Initialize(host_.window);
            picker.FileTypeFilter().Append(L"*");
            auto folder = co_await picker.PickSingleFolderAsync();
            if (auto view = weak.lock(); view && folder) {
                view->SetFolder(std::wstring(folder.Path()));
                view->SaveOptions();
            }
        } catch (hresult_error const& error) {
            if (auto view = weak.lock()) view->Report(error.message());
        }
    }

    void ChatView::Report(hstring const& message) {
        status_.Text(message);
        status_.Visibility(message.empty() ? Visibility::Collapsed : Visibility::Visible);
    }

    void ChatView::SetBusy(bool busy) {
        busy_ = busy;
        edits_->SetGenerating(busy);
        modelPicker_->SetEnabled(!busy);
        extras_->SetSending(busy);
        for (auto const& control : {accessChip_, mention_, send_}) control.IsEnabled(!busy);
        auto index = modelPicker_->SelectedIndex();
        web_.IsEnabled(!busy && index >= 0 && routes_.at(index).hostedSearch);
        readPages_.IsEnabled(!busy && index >= 0 && folia::ai::SeparatePageTool(routes_.at(index).pages));
        send_.Visibility(busy ? Visibility::Collapsed : Visibility::Visible);
        stop_.Visibility(busy ? Visibility::Visible : Visibility::Collapsed);
    }

    void ChatView::Command(std::string const& name) {
        if (name == "/new" && host_.newChat) host_.newChat();
        else if (name == "/model" && !busy_) modelPicker_->Open();
        else if (name == "/access" && !busy_) accessChip_.Flyout().ShowAt(accessChip_);
        else if (name == "/compact" && !busy_ && !edits_->Busy()) CompactContext();
        else if (name == "/latest") transcript_->Latest();
    }

    fire_and_forget ChatView::PickImages() {
        auto weak = weak_from_this();
        try {
            Windows::Storage::Pickers::FileOpenPicker picker;
            picker.as<IInitializeWithWindow>()->Initialize(host_.window);
            for (auto ext : {L".png", L".jpg", L".jpeg", L".webp", L".bmp"}) picker.FileTypeFilter().Append(ext);
            auto files = co_await picker.PickMultipleFilesAsync();
            if (auto view = weak.lock(); view && files.Size()) {
                auto items = single_threaded_vector<Windows::Storage::IStorageItem>();
                for (auto file : files) items.Append(file.as<Windows::Storage::IStorageItem>());
                Windows::ApplicationModel::DataTransfer::DataPackage data;
                data.SetStorageItems(items);
                view->extras_->PasteImages(data.GetView());
            }
        } catch (hresult_error const& error) { if (auto view = weak.lock()) view->Report(error.message()); }
    }
}
