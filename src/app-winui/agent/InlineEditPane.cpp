#include "pch.h"
#include "agent/InlineEditPane.h"
#include "agent/ChatHints.h"
#include "agent/ChatPalette.h"
#include "agent/ChatReplySurface.h"
#include "ui/ControlHelpers.h"
#include "workspace/WorkspaceIcons.h"
#include <wil/resource.h>
#include <winrt/Microsoft.UI.Input.h>
#include <winrt/Microsoft.UI.Xaml.Automation.h>
#include <winrt/Windows.System.h>
#include <winrt/Windows.UI.Core.h>

namespace winrt::Folia::chat {
    using namespace Microsoft::UI::Xaml;
    using namespace Controls;
    using Automation::AutomationProperties;

    namespace {
        void Show(UIElement const& element, bool visible) {
            element.Visibility(visible ? Visibility::Visible : Visibility::Collapsed);
        }

        void Label(Button const& button, std::wstring_view key) {
            auto text = Localize(key);
            AutomationProperties::SetName(button, text);
            SetHint(button, text);
        }

        Viewbox Glyph(Symbol symbol) {
            Viewbox icon;
            icon.Width(14);
            icon.Height(14);
            icon.Child(SymbolIcon(symbol));
            return icon;
        }

        // A version is one bounded Markdown fragment. Switching presentation
        // keeps its existing renderer and never reconstructs source from it.
        struct Version {
            Border panel;
            Grid body;
            ScrollViewer viewport;
            TextBlock heading, plain;
            std::string text;
            std::shared_ptr<ChatReplySurface> rendered;

            explicit Version(wchar_t const* name) {
                auto caption = Localize(name);
                panel.Name(name);
                panel.CornerRadius({8,8,8,8});
                panel.Padding({10,6,10,8});
                ui::Rows(body, {false,true});
                body.RowSpacing(3);
                body.ColumnSpacing(8);
                heading.Style(ui::ResourceStyle(L"ChatModelPickerSecondaryLabelStyle"));
                heading.FontSize(12);
                heading.Text(caption);
                ui::Put(body, heading, 0);
                plain.Style(ui::ResourceStyle(L"ChatDiffLineStyle"));
                plain.Padding({});
                AutomationProperties::SetName(viewport, caption);
                viewport.HorizontalScrollMode(ScrollMode::Disabled);
                viewport.HorizontalScrollBarVisibility(ScrollBarVisibility::Disabled);
                viewport.HorizontalContentAlignment(HorizontalAlignment::Stretch);
                viewport.VerticalScrollBarVisibility(ScrollBarVisibility::Auto);
                ui::Put(body, viewport, 1);
                panel.Child(body);
            }

            // With little vertical space, put the label beside the scroll
            // viewport so it cannot obscure the first line of the fragment.
            void Compact(bool enabled) {
                if (enabled == (Grid::GetColumn(viewport) == 1)) return;
                body.RowDefinitions().Clear();
                body.ColumnDefinitions().Clear();
                if (enabled) ui::Columns(body, {false,true});
                else ui::Rows(body, {false,true});
                Grid::SetRow(viewport, enabled ? 0 : 1);
                Grid::SetColumn(viewport, enabled ? 1 : 0);
                panel.Padding(enabled ? Thickness{8,3,8,3} : Thickness{10,6,10,8});
            }

            void Clear() {
                viewport.Content(nullptr);
                rendered.reset();
                text.clear();
                plain.Text({});
            }

            void SetText(std::string const& value) {
                if (value == text) return;
                Clear();
                text = value;
                if (viewport.IsLoaded()) viewport.ChangeView(nullptr, 0., nullptr, true);
            }

            void Present(bool source, std::shared_ptr<ChatMarkdownAppearance const> const& appearance) {
                if (source || text.empty() || !appearance) {
                    if (plain.Text().empty())
                        plain.Text(text.empty() ? Localize(L"InlineEditEmpty") : to_hstring(text));
                    viewport.Content(plain);
                } else {
                    if (!rendered) rendered = ChatReplySurface::Create(text, appearance);
                    viewport.Content(rendered->Element());
                }
            }

            void Theme(folia::Color color, ChatPalette const& palette, bool changed) {
                panel.Background(Media::SolidColorBrush({color.a,color.r,color.g,color.b}));
                heading.Foreground(palette.muted);
                if (changed) rendered.reset();
                else if (rendered) rendered->RefreshAppearance();
            }
        };
    }

    struct InlineEditPane::View : std::enable_shared_from_this<View> {
        explicit View(InlineEditPane& pane) : owner(pane) {}

        InlineEditPane& owner;
        Border card;
        Viewbox pencil = Glyph(Symbol::Edit);
        Grid preview, composer, footer;
        Version before{L"InlineEditBefore"}, after{L"InlineEditAfter"};
        TextBlock title, counter, message;
        ScrollViewer notice;
        TextBox input;
        Button previous, next, transfer, close, send, stop, source, compare, revert, keep;
        std::shared_ptr<ChatMarkdownAppearance const> appearance;
        bool reviewing = false, comparing = false, showingSource = false;
        bool busy = false, composing = false, dispatching = false, focusPending = false;
        bool stacked = false, narrow = false;
        std::size_t index = 0, count = 0;

        void Bind(Button const& button, wchar_t const* name, wchar_t const* key, InlineAction action) {
            button.Name(name);
            button.Style(ui::ResourceStyle(L"ChatModelPickerButtonStyle"));
            button.Padding({6,0,6,0});
            Label(button, key);
            button.Click([weak = weak_from_this(), action](auto const& sender, auto const&) {
                if (auto self = weak.lock())
                    self->Dispatch(sender.template as<Button>(), action);
            });
        }

        void Dispatch(Button const& button, InlineAction action) {
            if (dispatching || !button.IsEnabled() || button.Visibility() != Visibility::Visible || !owner.act)
                return;
            auto callback = owner.act;
            dispatching = true;
            auto done = wil::scope_exit([this] { dispatching = false; });
            if (action == InlineAction::Stop) stop.IsEnabled(false);
            callback(action);
        }

        void Build() {
            card.Name(L"InlineEditPane");
            card.Style(ui::ResourceStyle(L"ChatComposerCardStyle"));
            card.CornerRadius({13,13,13,13});
            Grid layout;
            ui::Rows(layout, {false,true,false,false,false});
            card.Child(layout);
            Grid header;
            ui::Columns(header, {false,true,false,false,false,false,false});
            pencil.Margin({7,0,6,0});
            ui::Put(header, pencil, 0);
            title.Style(ui::ResourceStyle(L"ChatModelPickerLabelStyle"));
            ui::Put(header, title, 0, 1);
            counter.Style(ui::ResourceStyle(L"ChatModelPickerSecondaryLabelStyle"));
            counter.FontSize(12);
            counter.Margin({3,0,3,0});
            Bind(previous, L"InlineEditPrevious", L"ChatDiffPrevious", InlineAction::Previous);
            Bind(next, L"InlineEditNext", L"ChatDiffNext", InlineAction::Next);
            Bind(transfer, L"InlineEditTransfer", L"InlineEditTransfer", InlineAction::Transfer);
            Bind(close, L"InlineEditClose", L"InlineEditCollapse", InlineAction::Close);
            previous.Content(MakeWorkspaceIcon(WorkspaceIcon::ChevronLeft));
            next.Content(MakeWorkspaceIcon(WorkspaceIcon::ChevronRight));
            transfer.Content(MakeWorkspaceIcon(WorkspaceIcon::Chat));
            close.Content(Glyph(Symbol::Cancel));
            ui::Put(header, previous, 0, 2);
            ui::Put(header, counter, 0, 3);
            ui::Put(header, next, 0, 4);
            ui::Put(header, transfer, 0, 5);
            ui::Put(header, close, 0, 6);
            ui::Put(layout, header, 0);

            preview.Name(L"InlineEditVersions");
            preview.Margin({0,4,0,6});
            preview.ColumnSpacing(6);
            preview.RowSpacing(6);
            ui::Columns(preview, {true,true});
            ui::Put(preview, before.panel, 0);
            ui::Put(preview, after.panel, 0, 1);
            ui::Put(layout, preview, 1);

            notice.MaxHeight(56);
            notice.VerticalScrollBarVisibility(ScrollBarVisibility::Auto);
            message.Style(ui::ResourceStyle(L"ChatModelPickerSecondaryLabelStyle"));
            message.TextWrapping(TextWrapping::Wrap);
            message.IsTextSelectionEnabled(true);
            message.Margin({7,3,10,5});
            AutomationProperties::SetLiveSetting(message, Automation::Peers::AutomationLiveSetting::Polite);
            notice.Content(message);
            Show(notice, false);
            ui::Put(layout, notice, 2);
            BuildComposer();
            ui::Put(layout, composer, 3);
            BuildFooter();
            ui::Put(layout, footer, 4);

            auto weak = weak_from_this();
            card.SizeChanged([weak](auto const&, SizeChangedEventArgs const& e) {
                if (auto self = weak.lock()) self->Resize(e.NewSize().Width);
            });
            preview.SizeChanged([weak](auto const&, SizeChangedEventArgs const& e) {
                if (auto self = weak.lock()) {
                    // Base this on the available height, not on how the
                    // fragment wraps after its heading has moved.
                    auto available = self->card.MaxHeight() - self->card.ActualHeight() + e.NewSize().Height;
                    bool compact = available < (self->stacked ? 126 : 60);
                    self->before.Compact(compact);
                    self->after.Compact(compact);
                }
            });
            card.PreviewKeyDown([weak](auto const&, Input::KeyRoutedEventArgs const& e) {
                auto self = weak.lock();
                if (!self || self->composing || e.Key() != Windows::System::VirtualKey::Escape) return;
                e.Handled(true);
                if (self->busy) self->Dispatch(self->stop, InlineAction::Stop);
                else if (self->comparing) self->Dispatch(self->compare, InlineAction::Compare);
                else self->Dispatch(self->close, InlineAction::Close);
            });
            card.Loaded([weak](auto const&, auto const&) {
                if (auto self = weak.lock(); self && self->focusPending) self->Focus();
            });
            Present();
        }

        void BuildComposer() {
            ui::Columns(composer, {true,false});
            input.Name(L"InlineEditPrompt");
            input.Style(ui::ResourceStyle(L"ChatComposerInputStyle"));
            auto clear = Media::SolidColorBrush(Microsoft::UI::Colors::Transparent());
            for (auto key : {L"TextControlBackground", L"TextControlBackgroundPointerOver", L"TextControlBackgroundFocused",
                             L"TextControlBorderBrush", L"TextControlBorderBrushPointerOver", L"TextControlBorderBrushFocused"})
                input.Resources().Insert(box_value(hstring(key)), clear);
            input.MinHeight(42);
            input.MaxHeight(102);
            input.TextWrapping(TextWrapping::Wrap);
            input.AcceptsReturn(true);
            ui::Put(composer, input, 0);
            Bind(send, L"InlineEditSend", L"ChatSendKeys", InlineAction::Send);
            Bind(stop, L"InlineEditStop", L"ChatStop", InlineAction::Stop);
            for (auto const& button : {send,stop}) {
                button.Style(ui::ResourceStyle(L"ChatSendStyle"));
                button.Padding({});
                button.VerticalAlignment(VerticalAlignment::Bottom);
                button.Margin({0,0,1,2});
                ui::Put(composer, button, 0, 1);
            }

            auto weak = weak_from_this();
            input.TextChanging([weak](auto const&, auto const&) {
                if (auto self = weak.lock()) self->UpdateSend();
            });
            input.TextCompositionStarted([weak](auto const&, auto const&) {
                if (auto self = weak.lock()) self->composing = true;
            });
            input.TextCompositionEnded([weak](auto const&, auto const&) {
                if (auto self = weak.lock()) self->composing = false;
            });
            input.PreviewKeyDown([weak](auto const&, Input::KeyRoutedEventArgs const& e) {
                auto self = weak.lock();
                using Windows::System::VirtualKey;
                if (!self || self->composing || e.Key() != VirtualKey::Enter) return;
                auto shift = Microsoft::UI::Input::InputKeyboardSource::GetKeyStateForCurrentThread(VirtualKey::Shift);
                if ((shift & Windows::UI::Core::CoreVirtualKeyStates::Down) != Windows::UI::Core::CoreVirtualKeyStates::None) return;
                e.Handled(true);
                if (!e.KeyStatus().WasKeyDown) self->Dispatch(self->send, InlineAction::Send);
            });
        }

        void BuildFooter() {
            ui::Columns(footer, {false,true,false,false});
            footer.ColumnSpacing(4);
            footer.Margin({0,4,0,0});
            source.Name(L"InlineEditSource");
            source.Style(ui::ResourceStyle(L"ChatModelPickerButtonStyle"));
            source.Click([weak = weak_from_this()](auto const&, auto const&) {
                if (auto self = weak.lock()) {
                    self->showingSource = !self->showingSource;
                    self->ShowVersions();
                }
            });
            ui::Put(footer, source, 0);
            Bind(compare, L"InlineEditCompare", L"InlineEditCompare", InlineAction::Compare);
            compare.HorizontalAlignment(HorizontalAlignment::Left);
            ui::Put(footer, compare, 0, 1);
            Bind(revert, L"InlineEditRevert", L"InlineEditRevert", InlineAction::Revert);
            Bind(keep, L"InlineEditKeep", L"InlineEditKeep", InlineAction::Keep);
            for (auto const& button : {revert,keep}) {
                button.Content(box_value(AutomationProperties::GetName(button)));
                button.Padding({12,0,12,0});
            }
            ui::Put(footer, revert, 0, 2);
            ui::Put(footer, keep, 0, 3);
        }

        void Resize(double width) {
            if (stacked != (width < 560)) {
                stacked = !stacked;
                preview.ColumnDefinitions().Clear();
                preview.RowDefinitions().Clear();
                if (stacked) ui::Rows(preview, {true,true});
                else ui::Columns(preview, {true,true});
                Grid::SetRow(after.panel, stacked ? 1 : 0);
                Grid::SetColumn(after.panel, stacked ? 0 : 1);
                SizePreview();
            }
            if (narrow != (width < 340)) {
                narrow = !narrow;
                UpdateCompare();
            }
        }

        void SizePreview() {
            if (comparing) preview.ClearValue(FrameworkElement::MaxHeightProperty());
            else preview.MaxHeight(stacked ? 300 : 220);
        }

        void UpdateCompare() {
            Label(compare, comparing ? L"InlineEditReturn" : L"InlineEditCompare");
            if (narrow) compare.Content(MakeWorkspaceIcon(comparing ? WorkspaceIcon::ChevronLeft : WorkspaceIcon::SplitEditor));
            else compare.Content(box_value(AutomationProperties::GetName(compare)));
        }

        void UpdateSend() {
            auto hasText = std::wstring_view(input.Text()).find_first_not_of(L" \r\n\t") != std::wstring_view::npos;
            send.IsEnabled(!busy && !comparing && hasText);
            send.Opacity(hasText ? 1 : .45);
        }

        void UpdateActions() {
            bool deciding = reviewing && count && index < count && !busy;
            previous.IsEnabled(deciding && index > 0);
            next.IsEnabled(deciding && index+1 < count);
            keep.IsEnabled(deciding);
            revert.IsEnabled(deciding);
            compare.IsEnabled(reviewing && !busy);
            transfer.IsEnabled(!busy);
            close.IsEnabled(!busy);
            Show(stop, busy);
            Show(send, !busy);
            UpdateSend();
        }

        void ShowVersions() {
            Label(source, showingSource ? L"InlineEditPreview" : L"SourceMode");
            source.Content(MakeWorkspaceIcon(showingSource ? WorkspaceIcon::Reading : WorkspaceIcon::Source));
            before.Present(showingSource, appearance);
            after.Present(showingSource, appearance);
        }

        void Present() {
            auto stepping = reviewing && count > 1;
            Show(previous, stepping);
            Show(next, stepping);
            Show(counter, stepping);
            if (stepping) counter.Text(to_hstring(index + 1) + L" / " + to_hstring(count));
            Show(preview, reviewing);
            Show(footer, reviewing);
            Show(composer, !comparing);
            card.VerticalAlignment(comparing ? VerticalAlignment::Stretch : VerticalAlignment::Top);
            auto hint = Localize(reviewing ? L"InlineEditFollowUp" : L"InlineEditPrompt");
            input.PlaceholderText(hint);
            AutomationProperties::SetName(input, hint);
            if (reviewing) {
                SizePreview();
                UpdateCompare();
                ShowVersions();
            } else {
                showingSource = false;
                before.Clear();
                after.Clear();
            }
            UpdateActions();
        }

        void Focus() {
            focusPending = !card.IsLoaded();
            if (focusPending) return;
            if (comparing) compare.Focus(FocusState::Programmatic);
            else input.Focus(FocusState::Programmatic);
        }
    };

    InlineEditPane::InlineEditPane() : view_(std::make_shared<View>(*this)) {
        view_->Build();
    }

    FrameworkElement InlineEditPane::Element() const { return view_->card; }

    void InlineEditPane::SetAppearance(std::shared_ptr<ChatMarkdownAppearance const> appearance, ChatPalette const& palette) {
        if (!appearance) throw hresult_invalid_argument();
        auto& v = *view_;
        bool changed = v.appearance != appearance;
        v.appearance = std::move(appearance);
        v.card.Background(palette.surface);
        v.card.BorderBrush(palette.border);
        v.pencil.Child().as<SymbolIcon>().Foreground(palette.accent);
        v.title.Foreground(palette.accent);
        v.counter.Foreground(palette.accent);
        v.message.Foreground(palette.muted);
        v.keep.Background(palette.accent);
        v.keep.Foreground(palette.onAccent);
        v.send.Content(MakeWorkspaceIcon(WorkspaceIcon::Send, palette.onAccent));
        v.stop.Content(MakeWorkspaceIcon(WorkspaceIcon::Stop, palette.onAccent));
        v.send.Background(palette.accent);
        v.stop.Background(palette.accent);
        auto const& colors = v.appearance->theme.colors;
        v.before.Theme(colors.callout_caution_bg, palette, changed);
        v.after.Theme(colors.callout_tip_bg, palette, changed);
        if (changed && v.reviewing) v.ShowVersions();
    }

    void InlineEditPane::Display(hstring const& label, std::string const& before, std::string const& after,
            bool reviewing, bool compare, std::size_t index, std::size_t count) {
        auto& v = *view_;
        v.title.Text(label);
        SetHint(v.title, label);
        v.reviewing = reviewing;
        v.comparing = reviewing && compare;
        v.index = index;
        v.count = count;
        if (reviewing) {
            v.before.SetText(before);
            v.after.SetText(after);
        }
        v.Present();
    }

    void InlineEditPane::SetBusy(bool busy) {
        view_->busy = busy;
        view_->stop.IsEnabled(busy);
        view_->UpdateActions();
    }

    void InlineEditPane::Report(hstring const& message) {
        view_->message.Text(message);
        Show(view_->notice, !message.empty());
    }

    hstring InlineEditPane::Prompt() const { return view_->input.Text(); }

    void InlineEditPane::Prompt(hstring const& text) {
        view_->input.Text(text);
        view_->input.Select(static_cast<int>(text.size()), 0);
        view_->UpdateSend();
    }

    void InlineEditPane::Focus() { view_->Focus(); }
}
