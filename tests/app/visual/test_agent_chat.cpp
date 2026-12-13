#include "pch.h"
#include "app/support/TestPaths.h"
#include "agent/ChatHints.h"
#include "agent/ChatReplySurface.h"
#include "agent/InlineEditPane.h"
#include "agent/ChatEditReview.h"
#include "agent/ChatFiles.h"
#include "agent/ChatStore.h"
#include "settings/storage/ModelCatalog.h"
#include "storage/JsonRecords.h"
#include "agent/ChatTools.h"
#include "agent/ChatComposerExtras.h"
#include "agent/ChatView.h"
#include <winrt/Windows.ApplicationModel.DataTransfer.h>
#include <winrt/Windows.System.h>
#include "support/folia_test.hpp"
#include "App.xaml.h"
#include "MainWindow.xaml.h"
#include "visual_window.h"
#include "MouseInput.h"
#include "../support/CompletionHttpServer.h"
#include "../support/DocumentControllerFixture.h"
#include "localization/Localization.h"
#include <wil/resource.h>
#include <microsoft.ui.xaml.window.h>
#include <dwmapi.h>
#pragma comment(lib, "gdi32.lib")
#include <winrt/Microsoft.UI.Xaml.Automation.Peers.h>
#include <winrt/Microsoft.UI.Xaml.Automation.Provider.h>

namespace winrt::Folia::implementation {
    struct AgentChatWindowTestAccess {
        static auto Impl(Microsoft::UI::Xaml::Window const& window) {
            return get_self<MainWindow>(window.as<winrt::Folia::MainWindow>());
        }
        static void ChatTheme(MainWindow* shell, folia::ThemeProfile const& theme) {
            shell->agentChatViews.at(Active(shell)->id)->SetTheme(theme);
        }
        static auto const& Theme(MainWindow* shell) { return shell->themeProfile; }
        static auto Media(MainWindow* shell) { return shell->appSettings.media; }
        static void SetMedia(MainWindow* shell, MediaDisplaySettings const& media) { shell->UpdateMediaSettings(media); }
        static void Inline(MainWindow* shell) { shell->BeginInlineEdit(); }
        static bool Undo(MainWindow* shell) { return shell->ExecuteEditorCommand(folia::Command{folia::CommandKind::Undo}); }
        static auto Host(MainWindow* shell) { return shell->AgentChatHost(); }
        static auto Sidebar(MainWindow* shell) { return shell->ChatList(); }
        static void RefreshSidebar(MainWindow* shell) { shell->RefreshChatList(); }
        static auto Active(MainWindow* shell) { return shell->workspaceDocuments.Active(); }
        static bool Waiting(MainWindow* shell) { return shell->ChatReviewPending(Active(shell)->id); }
        static void DiscardFixture(MainWindow* shell) { shell->closeApproved = true; }
        static void Open(MainWindow* shell, std::string id, WorkspaceOpenMode mode = WorkspaceOpenMode::Preview) {
            shell->OpenAgentChat(std::move(id), mode);
        }
        static auto LastTab(MainWindow* shell) {
            return shell->workspaceDocuments.Find(shell->editorGroups.Views(shell->editorGroups.ActiveGroup()).back().document);
        }
        static auto TabCount(MainWindow* shell) { return shell->editorGroups.Views(shell->editorGroups.ActiveGroup()).size(); }
        static void KeepActive(MainWindow* shell) { shell->workspaceDocuments.Keep(Active(shell)->id); }
        static void Dark(MainWindow* shell) {
            shell->appSettings.themeId = "folia.dark";
            shell->UpdateTheme();
        }
        static std::string ThemeId(MainWindow* shell) { return shell->appSettings.themeId; }
        static void ThemeId(MainWindow* shell, std::string const& id) {
            shell->appSettings.themeId = id;
            shell->UpdateTheme();
        }
        static void Close(MainWindow* shell) { shell->CloseDocumentAsync(Active(shell)->id); }
        static void CloseRightView(MainWindow* shell) {
            shell->CloseEditorViewAsync(shell->editorGroups.Selected(EditorGroup::Right));
        }
        static bool MoveActive(MainWindow* source, MainWindow* target) {
            return target->TransferTab(source->tabItems.at(source->SelectedEditorView()), 0);
        }
        static bool Split(MainWindow* shell) { return shell->editorGroups.IsSplit(); }
        static std::uint64_t Companion(MainWindow* shell) {
            auto& groups = shell->editorGroups;
            auto view = groups.Find(groups.Selected(OtherEditorGroup(groups.ActiveGroup())));
            return view ? view->document : 0;
        }
        static void OpenReference(MainWindow* shell, std::uint64_t source, std::string_view key, std::filesystem::path const& path, std::size_t line) {
            shell->OpenChatDocument(source, key, path, {EditorSourceLocation::Kind::Line, line});
        }
        static void CloseId(MainWindow* shell, std::uint64_t id) { shell->CloseDocumentAsync(id); }
        static void ShowSidebar(MainWindow* shell) { shell->SelectWorkspacePane(MainWindow::WorkspacePane::Chats); }
        static auto Layouts(MainWindow* shell) { return shell->appSettings.textLayouts; }
        static void ResetLayouts(MainWindow* shell, TextLayoutProfiles const& layouts) {
            App::Current()->ChangeTextLayouts(*shell, layouts);
        }
        static auto ReadingLayout(MainWindow* shell) { return shell->editorRenderer.CaptureLayoutPreparationContext().textLayout; }
        static auto SplitReadingLayout(MainWindow* shell) {
            return shell->otherEditorRenderer ? shell->otherEditorRenderer->CaptureLayoutPreparationContext().textLayout : TextLayoutOptions{};
        }
    };
}

namespace {
    using namespace boost::ut;
    using namespace winrt::Microsoft::UI::Xaml;
    using namespace winrt::Microsoft::UI::Xaml::Controls;
    using namespace winrt::Folia;
    using document_tests::Pump;
    using Access = winrt::Folia::implementation::AgentChatWindowTestAccess;
    using folia::ai::Json;

    template<class Control, class Predicate>
    Control Find(DependencyObject const& root, Predicate const& matches) {
        if (!root) return nullptr;
        if (auto item = root.try_as<Control>())
            if (matches(item)) return item;
        for (int i = 0; i < Media::VisualTreeHelper::GetChildrenCount(root); ++i)
            if (auto item = Find<Control>(Media::VisualTreeHelper::GetChild(root, i), matches)) return item;
        return nullptr;
    }

    void Invoke(Button const& button) {
        Automation::Peers::ButtonAutomationPeer peer(button);
        peer.GetPattern(Automation::Peers::PatternInterface::Invoke).as<Automation::Provider::IInvokeProvider>().Invoke();
    }

    std::size_t Capture(Window const& window, std::filesystem::path const& name, std::optional<std::uint32_t> sample = {}) {
        // Composite the actual window for visual inspection, including the Direct2D reply.
        HWND hwnd{};
        window.as<IWindowNative>()->get_WindowHandle(&hwnd);
        RECT bounds{};
        GetWindowRect(hwnd, &bounds);
        int w = bounds.right - bounds.left, h = bounds.bottom - bounds.top;
        auto screen = GetDC(nullptr);
        auto dc = CreateCompatibleDC(screen);
        BITMAPINFO info{};
        info.bmiHeader = {sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB};
        void* bits{};
        auto dib = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
        auto old = SelectObject(dc, dib);
        window.Content().as<FrameworkElement>().UpdateLayout();
        // Wait for popup transitions and the D2D composition commit before sampling the HWND.
        auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(450);
        Pump([&] { return std::chrono::steady_clock::now() >= until; });
        DwmFlush();
        std::size_t matches = 0;
        if (PrintWindow(hwnd, dc, 2) && bits) {
            if (sample) {
                auto pixels = std::span(static_cast<std::uint32_t const*>(bits), static_cast<std::size_t>(w) * h);
                matches = std::ranges::count_if(pixels, [&](auto pixel) { return (pixel & 0xffffff) == *sample; });
            }
            if (!name.empty()) {
            winrt::Windows::Storage::Streams::Buffer pixels(w*h*4);
            pixels.Length(w*h*4);
            std::memcpy(pixels.data(), bits, pixels.Length());
            for (std::uint32_t i = 3; i < pixels.Length(); i += 4) pixels.data()[i] = 255;
            visual_tests::SavePng(app_tests::RepositoryRoot()
                / "build/tests/agent-chat" / name, w, h, pixels);
            }
        }
        SelectObject(dc, old); DeleteObject(dib); DeleteDC(dc); ReleaseDC(nullptr, screen);
        return matches;
    }

    suite agent_chat_tests = [] {
        "inline editor preserves the draft and locks decisions while a request is pending"_test = [] {
            using Action = chat::InlineAction;
            auto window = visual_tests::Window();
            auto shell = Access::Impl(window);
            auto conversation = chat::NewConversation("Inline edit");
            Access::Open(shell, conversation.id);
            auto host = Access::Host(shell);
            Pump([&] { return host.Content() != nullptr; });
            auto previous = host.Content();
            auto restore = wil::scope_exit([&] {
                host.Content(previous);
                Access::Close(shell);
                chat::DeleteConversation(conversation.id);
            });
            auto appearance = std::make_shared<chat::ChatMarkdownAppearance>();
            appearance->SetTheme(Access::Theme(shell));
            chat::ChatPalette palette;
            palette.Apply(appearance->theme.colors);
            chat::InlineEditPane pane;
            pane.SetAppearance(appearance, palette);
            std::vector<Action> actions;
            pane.act = [&](Action action) {
                actions.push_back(action);
                if (action == Action::Send || action == Action::Keep) pane.SetBusy(true);
            };
            pane.Display(L"Selection", {}, {}, false, false, 0, 0);
            auto card = pane.Element();
            card.MaxWidth(288);
            card.MaxHeight(440);
            host.Content(card);
            Pump([&] { return card.IsLoaded() && card.ActualWidth() > 0; });
            auto button = [&](wchar_t const* name) {
                return Find<Button>(card, [&](auto const& item) { return item.Name() == name; });
            };
            auto send = button(L"InlineEditSend"), stop = button(L"InlineEditStop");
            auto keep = button(L"InlineEditKeep"), revert = button(L"InlineEditRevert");
            auto source = button(L"InlineEditSource"), compare = button(L"InlineEditCompare");
            auto prev = button(L"InlineEditPrevious"), next = button(L"InlineEditNext");
            auto versions = Find<Grid>(card, [](auto const& item) { return item.Name() == L"InlineEditVersions"; });
            expect(versions.Visibility() == Visibility::Collapsed);
            pane.Prompt(L"   ");
            expect(!send.IsEnabled());
            pane.Prompt(L"Check the equation");
            Invoke(send);
            Pump([&] { return !actions.empty(); });
            expect(actions.back() == Action::Send && !send.IsEnabled() && stop.IsEnabled());
            Invoke(stop);
            Pump([&] { return actions.size() == 2; });
            expect(actions.back() == Action::Stop && !stop.IsEnabled());
            pane.SetBusy(false);

            std::string original = "\\[\na^2+b^2=c\n\\]\n";
            std::string revision = "\\[\na^2+b^2=c^2\n\\]\n";
            pane.Display(L"Selection", original, revision, true, false, 0, 2);
            Pump([&] { return versions.ActualHeight() > 0 && versions.RowDefinitions().Size() == 2; });
            auto first = versions.Children().GetAt(0);
            auto viewport = Find<ScrollViewer>(first, [](auto const&) { return true; });
            auto paper = viewport.Content().as<Canvas>();
            expect(!prev.IsEnabled() && next.IsEnabled());
            Invoke(source);
            Pump([&] { return viewport.Content().try_as<TextBlock>() != nullptr; });
            expect(winrt::to_string(viewport.Content().as<TextBlock>().Text()) == original);
            Invoke(source);
            Pump([&] { return viewport.Content() == paper; });
            Invoke(compare);
            Pump([&] { return actions.size() == 3; });
            expect(actions.back() == Action::Compare);
            pane.Display(L"Selection", original, revision, true, true, 1, 2);
            card.MaxWidth(650);
            card.Width(650);
            Pump([&] { return versions.ColumnDefinitions().Size() == 2; });
            expect(prev.IsEnabled() && !next.IsEnabled());
            expect(pane.Prompt() == L"Check the equation" && !send.IsEnabled());
            Invoke(keep);
            Pump([&] { return actions.size() == 4; });
            expect(actions.back() == Action::Keep && !keep.IsEnabled() && !revert.IsEnabled() && !prev.IsEnabled());
        };

        "toolbar and settings apply separate reading and chat text layouts"_test = [] {
            auto window = visual_tests::Window();
            auto originalSize = window.AppWindow().Size();
            auto shell = Access::Impl(window);
            auto original = Access::Layouts(shell);
            auto theme = Access::ThemeId(shell);
            auto conversation = chat::NewConversation("Typography");
            auto cleanup = wil::scope_exit([&] {
                chat::DeleteConversation(conversation.id);
                Access::ResetLayouts(shell, original);
                if (theme != Access::ThemeId(shell)) Access::ThemeId(shell, theme);
                window.AppWindow().Resize(originalSize);
            });
            Access::ResetLayouts(shell, {});
            window.AppWindow().Resize({1500, 980});
            auto root = window.Content().as<Grid>();
            auto findSlider = [](DependencyObject const& page, std::wstring_view name) {
                return Find<Slider>(page, [&](auto const& item) { return item.Name() == name; });
            };
            auto reader = root.FindName(L"ReadingTextLayoutButton").as<Button>();
            Pump([&] { return reader.IsLoaded() && reader.ActualWidth() > 0; });
            app_tests::MouseInput mouse(window);
            auto flyout = reader.Flyout().as<Flyout>();
            flyout.ShowAt(reader);
            auto font = findSlider(flyout.Content(), L"TextLayoutFontSlider");
            auto leading = findSlider(flyout.Content(), L"TextLayoutLineSpacingSlider");
            auto paragraphSpacing = findSlider(flyout.Content(), L"TextLayoutParagraphSpacingSlider");
            auto mathSpacing = findSlider(flyout.Content(), L"TextLayoutMathSpacingSlider");
            auto margin = findSlider(flyout.Content(), L"TextLayoutMarginSlider");
            Pump([&] { return flyout.IsOpen() && font.IsLoaded() && font.ActualWidth() >= 250; });
            expect(font.Value() == 100.0 && leading.Value() == 100.0 && margin.Value() == 100.0);
            expect(paragraphSpacing.Value() == 100.0 && mathSpacing.Value() == 100.0);
            auto thumb = Find<Primitives::Thumb>(font, [](auto const& item) { return item.Name() == L"HorizontalThumb"; });
            if (!expect(static_cast<bool>(thumb))) return;
            Capture(window, "text-layout-reading-default.png");
            {
                auto waitForInput = [] {
                    auto ready = std::chrono::steady_clock::now() + std::chrono::milliseconds(60);
                    Pump([&] { return std::chrono::steady_clock::now() >= ready; });
                };
                mouse.Move(thumb, {static_cast<float>(thumb.ActualWidth() / 2.0), static_cast<float>(thumb.ActualHeight() / 2.0)});
                waitForInput();
                mouse.Left(true);
                waitForInput();
                mouse.Move(font, {static_cast<float>(font.ActualWidth() - 4), static_cast<float>(font.ActualHeight() / 2.0)});
                waitForInput();
                mouse.Left(false);
                Pump([&] { return font.Value() == 160.0; });
            }
            leading.Value(140);
            margin.Value(150);
            paragraphSpacing.Value(65);
            mathSpacing.Value(45);
            TextLayoutOptions const reading{.font = 160, .lineSpacing = 140, .margin = 150,
                .paragraphSpacing = 65, .mathSpacing = 45};
            Pump([&] { return Access::ReadingLayout(shell) == reading; });
            expect(Access::Layouts(shell).chat == TextLayoutOptions{});
            Capture(window, "text-layout-reading.png");
            flyout.Hide();
            Pump([&] { return !flyout.IsOpen(); });

            auto split = root.FindName(L"SplitEditorButton").as<Button>();
            Invoke(split);
            Pump([&] { return Access::Split(shell) && Access::SplitReadingLayout(shell) == reading; });
            Access::CloseRightView(shell);
            Pump([&] { return !Access::Split(shell); });

            chat::AppendEntry(conversation.id, {folia::ai::MessageRole::User, "A readable question"});
            chat::AppendEntry(conversation.id, {folia::ai::MessageRole::Assistant,
                "## A readable reply\n\nThe typography controls adjust this Markdown reply and the question independently of the reading pane. "
                "The same values are available in Settings. A longer paragraph makes the new line spacing easy to see."
                "\n\n\\[\na^2+b^2=c^2\n\\]\n\nThe equation has its own spacing."});
            Access::Open(shell, conversation.id);
            auto host = Access::Host(shell);
            Button chatButton{nullptr};
            StackPanel chatColumn{nullptr};
            TextBlock question{nullptr};
            Pump([&] {
                chatButton = Find<Button>(host, [](auto const& item) { return item.Name() == L"ChatTextLayoutButton"; });
                chatColumn = Find<StackPanel>(host, [](auto const& item) { return item.Name() == L"ChatTextColumn"; });
                question = Find<TextBlock>(host, [](auto const& item) { return item.Text() == L"A readable question"; });
                return chatButton && chatButton.IsLoaded() && question && chatColumn && chatColumn.ActualWidth() > 0;
            });
            auto chatFlyout = chatButton.Flyout().as<Flyout>();
            chatFlyout.ShowAt(chatButton);
            auto chatFont = findSlider(chatFlyout.Content(), L"TextLayoutFontSlider");
            auto chatMargin = findSlider(chatFlyout.Content(), L"TextLayoutMarginSlider");
            Pump([&] { return chatFlyout.IsOpen() && chatFont.IsLoaded(); });
            expect(chatFont.Value() == 100.0);
            chatFont.Value(140);
            chatMargin.Value(125);
            Pump([&] { return question.FontSize() == 21.0 && chatColumn.Padding().Left == 22.5; });
            Capture(window, "text-layout-chat.png");
            auto singleLineHeight = question.ActualHeight();
            auto reply = Find<Canvas>(host, [](auto const& item) { return item.Name() == L"ChatMarkdownReply"; });
            expect(fatal(static_cast<bool>(reply)));
            auto originalReplyHeight = reply.Height();
            chatFlyout.Hide();
            Pump([&] { return !chatFlyout.IsOpen(); });

            Invoke(root.FindName(L"SettingsButton").as<Button>());
            auto settingsHost = root.FindName(L"SettingsViewHost").as<ContentControl>();
            Button category{nullptr};
            Pump([&] {
                category = Find<Button>(settingsHost, [](auto const& item) { return item.Name() == L"SettingsCategoryTextLayout"; });
                return category && category.IsLoaded();
            });
            Invoke(category);
            StackPanel settingsChat{nullptr}, settingsReading{nullptr};
            Pump([&] {
                auto findProfile = [&](wchar_t const* name) { return Find<StackPanel>(settingsHost, [&](auto const& item) { return item.Name() == name; }); };
                settingsChat = findProfile(L"ChatTextLayout");
                settingsReading = findProfile(L"ReadingTextLayout");
                return settingsChat && settingsReading && settingsChat.IsLoaded();
            });
            expect(findSlider(settingsReading, L"TextLayoutFontSlider").Value() == 160.0);
            expect(findSlider(settingsChat, L"TextLayoutFontSlider").Value() == 140.0);
            expect(findSlider(settingsReading, L"TextLayoutParagraphSpacingSlider").Value() == 65.0);
            expect(findSlider(settingsReading, L"TextLayoutMathSpacingSlider").Value() == 45.0);
            findSlider(settingsChat, L"TextLayoutLineSpacingSlider").Value(155);
            findSlider(settingsChat, L"TextLayoutParagraphSpacingSlider").Value(155);
            findSlider(settingsChat, L"TextLayoutMathSpacingSlider").Value(135);
            TextLayoutOptions const chatLayout{.font = 140, .lineSpacing = 155, .margin = 125,
                .paragraphSpacing = 155, .mathSpacing = 135};
            Pump([&] { return LoadAppSettings().settings.textLayouts == TextLayoutProfiles{reading, chatLayout}; });
            Capture(window, "text-layout-settings.png");
            auto reopened = winrt::Folia::implementation::App::Current()->CreateMainWindow();
            expect(Access::Layouts(Access::Impl(reopened)) == TextLayoutProfiles{reading, chatLayout});
            reopened.Close();
            Access::Open(shell, conversation.id);
            Pump([&] { return chatButton.IsLoaded() && chatColumn.ActualWidth() > 0; });
            Access::Dark(shell);
            chatFlyout.ShowAt(chatButton);
            FlyoutPresenter presenter{nullptr};
            Pump([&] {
                auto ancestor = chatFlyout.Content().as<DependencyObject>();
                while (ancestor && !presenter) {
                    presenter = ancestor.try_as<FlyoutPresenter>();
                    ancestor = Media::VisualTreeHelper::GetParent(ancestor);
                }
                return chatFlyout.IsOpen() && presenter && presenter.IsLoaded();
            });
            expect(findSlider(chatFlyout.Content(), L"TextLayoutLineSpacingSlider").Value() == 155.0);
            expect(findSlider(chatFlyout.Content(), L"TextLayoutParagraphSpacingSlider").Value() == 155.0);
            expect(findSlider(chatFlyout.Content(), L"TextLayoutMathSpacingSlider").Value() == 135.0);
            auto background = presenter.Background().try_as<Media::SolidColorBrush>();
            auto const& dark = Access::Theme(shell).colors;
            const winrt::Windows::UI::Color darkSurface{255, dark.shell_layer_bg.r, dark.shell_layer_bg.g, dark.shell_layer_bg.b};
            expect(background && background.Color() == darkSurface);
            auto title = Find<TextBlock>(chatFlyout.Content(), [](auto const& text) { return text.Text() == Localize(L"TextLayout"); });
            auto ink = title ? title.Foreground().try_as<Media::SolidColorBrush>() : nullptr;
            const winrt::Windows::UI::Color darkInk{255, dark.shell_fg.r, dark.shell_fg.g, dark.shell_fg.b};
            expect(ink && ink.Color() == darkInk);
            Capture(window, "text-layout-chat-dark.png");
            expect(std::abs(question.ActualHeight() - singleLineHeight) < 0.2);
            expect(reply.Height() > originalReplyHeight);
            chatFlyout.Hide();
            Pump([&] { return !chatFlyout.IsOpen(); });
            Access::Close(shell);
        };

        "agent Mermaid uses the reading theme on open and repaints the existing reply on setting changes"_test = [] {
            auto window = visual_tests::Window();
            auto shell = Access::Impl(window);
            auto original = Access::Media(shell);
            auto media = original;
            media.mermaidTheme = "forest";
            Access::SetMedia(shell, media);
            auto conversation = chat::NewConversation("Diagram theme");
            chat::AppendEntry(conversation.id, {folia::ai::MessageRole::User, "Diagram"});
            chat::AppendEntry(conversation.id, {folia::ai::MessageRole::Assistant,
                "```mermaid\nflowchart LR\n A[Start] --> B[Finish]\n```"});
            Access::Open(shell, conversation.id);
            auto restore = wil::scope_exit([&] {
                Access::Close(shell); Access::SetMedia(shell, original); chat::DeleteConversation(conversation.id);
            });
            auto forest = [&] { return Capture(window, {}, 0xcde498) > 120; };
            Pump(forest);
            expect(forest()) << "forest node fill on the rendered conversation";
            media.mermaidTheme = "dark";
            Access::SetMedia(shell, media);
            Pump([&] { return !forest(); });
            expect(!forest()) << "old node fill removed";
            media.mermaidTheme = "forest";
            Access::SetMedia(shell, media);
            Pump(forest);
            expect(forest()) << "same visible reply repainted";
        };

        "agent workspace tools page only the approved root and reject absolute and parent paths"_test = [] {
            auto folder = std::filesystem::temp_directory_path() / ("folia-agent-tool-" + records::NewId());
            std::filesystem::create_directory(folder);
            auto file = folder / "test.md";
            auto cleanup = wil::scope_exit([&] { DeleteFileW(file.c_str()); RemoveDirectoryW(folder.c_str()); });
            std::ofstream(file, std::ios::binary) << std::string(2999, 'a') << "你好";
            chat::ChatTranscript::Documents docs;
            auto tools = chat::MakeTools(std::nullopt, folder, [&](auto const& ref) { docs.push_back(ref); });
            expect(tools.size() == 5_u);
            expect(tools.at(4).definition.name == "search_workspace");
            auto directory = tools[0].invoke(Json::object(), {});
            expect(directory["entries"][0]["name"] == "test.md");
            auto page = tools[1].invoke(Json{{"path", "test.md"}}, {});
            expect(page["next_offset"].get<std::size_t>() == 2999_u);
            auto next = tools[1].invoke(Json{{"path", "test.md"}, {"offset", page["next_offset"]}}, {});
            expect(next["text"] == "你好");
            auto hits = tools[2].invoke(Json{{"path", "test.md"}, {"query", "你好"}}, {});
            expect(hits["matches"].at(0)["offset"].get<std::size_t>() == 2999_u);
            auto across = tools[4].invoke(Json{{"query", "你好"}}, {});
            if (across.at("matches").empty() && !across.at("next_cursor").is_null())
                across = tools[4].invoke(Json{{"query", "你好"}, {"cursor", across.at("next_cursor")}}, {});
            if (expect(across.at("matches").size() == 1_u)) {
                auto const& hit = across.at("matches").front();
                expect(hit.at("path") == "test.md" && hit.at("offset") == 2999);
                expect(hit.at("snippet").get<std::string>().contains("你好"));
                expect(hit.at("link") == hits.at("matches").front().at("link"));
            }
            auto uri = page.at("link").get<std::string>();
            auto target = chat::ResolveDocumentLink(hits.at("matches")[0].at("link").get<std::string>(), docs);
            expect(docs.size() == 1_u && target.has_value());
            if (target) {
                expect(target->location.kind == EditorSourceLocation::Kind::Utf8Byte && target->location.value == 2999_u);
                expect(std::filesystem::equivalent(file, std::wstring(winrt::to_hstring(target->document.path))));
            }
            auto linked = tools[3].invoke(Json{{"path", "test.md"}, {"line", 3}}, {});
            expect(linked.at("link") == uri + "#L3");
            auto line = chat::ResolveDocumentLink(linked.at("link").get<std::string>(), docs);
            expect(line.has_value() && line->location.value == 3_u);
            expect(!chat::ResolveDocumentLink(uri + "#L0", docs) && !chat::ResolveDocumentLink(uri + "#B-4", docs));
            expect(!chat::ResolveDocumentLink(uri, {}) && !chat::ResolveDocumentLink("file:///D:/notes.md", docs));
            auto matches = chat::FindWorkspaceMentions(folder, "Te", {});
            expect(matches.size() == 1_u && matches.front() == "test.md");
            constexpr std::size_t searchPage = 8 * 1024 * 1024;
            {
                std::ofstream output(file, std::ios::binary);
                std::string block(64 * 1024, 'x');
                for (std::size_t bytes = 0; bytes < searchPage; bytes += block.size()) output << block;
                output << "needle at the end";
            }
            auto first = tools[2].invoke(Json{{"path", "test.md"}, {"query", "needle"}}, {});
            expect(first["matches"].empty() && first["next_offset"] == searchPage);
            auto tail = tools[2].invoke(Json{{"path", "test.md"}, {"query", "needle"}, {"offset", first["next_offset"]}}, {});
            expect(tail["matches"].at(0)["offset"] == searchPage);
            expect(tools[1].invoke(Json{{"path", "test.md"}, {"offset", searchPage}}, {})["text"] == "needle at the end");
            expect(throws([&] { (void)tools[1].invoke(Json{{"path", "../test.md"}}, {}); }));
            expect(throws([&] { (void)tools[1].invoke(Json{{"path", winrt::to_string(winrt::hstring(file.native()))}}, {}); }));
        };

        "agent large open documents support lazy reads, outlines, and searches across chunk boundaries"_test = [] {
            int snapshots = 0;
            std::vector<chat::OpenTab> tabs{{"Notes", 42, [&](std::stop_token) {
                ++snapshots;
                return chat::TabSnapshot{std::string(131070, 'a') + "中文 needle at the end", {{2, "Results"}}};
            }}};
            auto tools = chat::MakeTools(tabs, {});
            expect(snapshots == 0_i);
            expect(tools[0].invoke(Json::object(), {})["tabs"].size() == 1_u);
            auto hits = tools[2].invoke(Json{{"id", 1}, {"query", "中文 needle"}}, {});
            auto offset = hits["matches"].at(0).at("offset");
            expect(offset.get<std::size_t>() == 131070_u);
            expect(tools[1].invoke(Json{{"id", 1}, {"offset", offset}}, {})["text"] == "中文 needle at the end");
            expect(tools[3].invoke(Json{{"id", 1}}, {})["headings"].at(0)["heading"] == "Results");
            expect(snapshots == 1_i);
        };

        "agent text search keeps LaTeX and real line breaks distinct"_test = [] {
            const std::string source = "Unix\nu here\nWindows\r\nu here\nMath: \\nu\n";
            auto folder = std::filesystem::temp_directory_path() / ("folia-agent-search-" + records::NewId());
            std::filesystem::create_directory(folder);
            auto file = folder / "test.md";
            auto cleanup = wil::scope_exit([&] { DeleteFileW(file.c_str()); RemoveDirectoryW(folder.c_str()); });
            std::ofstream(file, std::ios::binary) << source;
            std::vector<chat::OpenTab> tabs{{"Notes", 1, [&](std::stop_token) { return chat::TabSnapshot{source}; }}};
            auto tools = chat::MakeTools(tabs, folder);
            auto check = [&](std::string_view name, Json const& subject) {
                auto tool = std::ranges::find_if(tools, [&](auto const& item) { return item.definition.name == name; });
                if (!expect(tool != tools.end())) return;
                auto search = [&](std::string_view json) {
                    auto args = Json::parse(json);
                    args.update(subject);
                    return tool->invoke(args, {});
                };
                expect(search(R"({"query":"\nu"})").contains("error"));
                auto latex = search(R"({"query":"\\nu"})").at("matches");
                if (expect(latex.size() == 1_u)) expect(latex[0]["offset"] == source.find(R"(\nu)"));
                auto unixLine = search(R"({"query":"Unix\nu","match_control_characters":true})").at("matches");
                if (expect(unixLine.size() == 1_u)) expect(unixLine[0]["offset"] == 0);
                auto windowsLine = search(R"({"query":"Windows\r\nu","match_control_characters":true})").at("matches");
                if (expect(windowsLine.size() == 1_u)) expect(windowsLine[0]["offset"] == source.find("Windows"));
            };
            check("search_open_tab", {{"id", 1}});
            check("search_workspace_file", {{"path", "test.md"}});

            auto conversation = chat::NewConversation("Literal search");
            auto removeConversation = wil::scope_exit([&] { chat::DeleteConversation(conversation.id); });
            chat::AppendEntry(conversation.id, {folia::ai::MessageRole::User, source});
            auto recall = chat::ConversationHistoryTool(conversation.id);
            expect(recall.invoke(Json::parse(R"({"query":"\nu"})"), {}).contains("error"));
            expect(recall.invoke(Json::parse(R"({"query":"\\nu"})"), {}).at("matches").size() == 1_u);
            expect(recall.invoke(Json::parse(R"({"query":"Windows\r\nu","match_control_characters":true})"), {})
                .at("matches").size() == 1_u);
        };

        "agent streams native Markdown through unstable tails and preserves selection"_test = [] {
            EditorSession session;
            auto stream = session.BeginMarkdownStream();
            auto append = [&](std::string_view part) { session.AppendMarkdown(stream, part); };
            append("中文 **bold**\r\n\r\n");
            auto selection = session.Selection().active;
            selection.source_offset = 3;
            auto end = selection; end.source_offset = 11;
            session.SetSelection(selection, end);
            auto original = session.SelectedDisplayText();
            expect(!original.empty());
            std::string expected = "中文 **bold**\r\n\r\n";
            for (std::string_view part : {"## Ke", "ep\n\n", "| Name |", " Value |\n|---|---|", "\n| a | 2 |\n\n",
                    "$\nx^", "2\n$\n\n", "```cpp\na", "uto a=1;\n```\n"}) {
                append(part);
                expected += part;
                expect(session.SelectedDisplayText() == original);
            }
            expect(stream.accepted == stream.source.size());
            expect(session.TextUtf8() == expected);
            EditorSession reference;
            reference.SetText(winrt::to_hstring(expected));
            expect(session.RenderModel().blocks.size() == reference.RenderModel().blocks.size());
            session.JumpToSourceLocation({EditorSourceLocation::Kind::Line, 3});
            expect(session.Selection().active.container_id != selection.container_id);
            session.EnterSourceMode();
            session.JumpToSourceLocation({EditorSourceLocation::Kind::Utf8Byte, 6});
            expect(session.CaptureReloadViewState().active == 2_u);
        };

        "agent composer pastes a real bitmap and grants only selected mentions"_test = [] {
            try {
                using namespace winrt::Windows::ApplicationModel::DataTransfer;
                using winrt::Windows::System::VirtualKey;
                using winrt::Windows::Storage::Streams::RandomAccessStreamReference;
                auto shell = Access::Impl(visual_tests::Window());
                auto fixture = chat::NewConversation("Composer fixture");
                Access::Open(shell, fixture.id);
                auto host = Access::Host(shell);
                auto previous = host.Content();
                auto restore = wil::scope_exit([&] { host.Content(previous); Access::Close(shell); chat::DeleteConversation(fixture.id); });
                StackPanel composer;
                TextBox input;
                composer.Children().Append(input);
                host.Content(composer);
                Pump([&] { return input.IsLoaded(); });
                winrt::hstring notice;
                chat::OpenTab tab{"Project notes.md", 7, [](auto) { return chat::TabSnapshot{}; }};
                auto extras = chat::ChatComposerExtras::Create(input, [&] { return std::vector{tab}; },
                    [] { return std::filesystem::path{}; }, [&](auto const& message) { notice = message; });
                composer.Children().Append(extras->Element());
                std::string command;
                extras->command = [&](std::string const& value) { command = value; };
                input.Text(L"/mod"); input.Select(4, 0);
                expect(extras->HandleKey(VirtualKey::Enter)) << "slash accepts prefix";
                expect(command == "/model" && input.Text().empty()) << "slash clears input and chooses model";
                extras->BeginMention();
                expect(extras->HandleKey(VirtualKey::Tab)) << "mention accepts via Tab";
                expect(std::wstring_view(input.Text()).starts_with(L"@\"Project notes.md\"")) << winrt::to_string(input.Text());
                expect(extras->Mentions(tab)) << "explicit tab mention grants access";
                input.Text(L"@\"Project notes.md\"other");
                expect(!extras->Mentions(tab));
                auto path = app_tests::RepositoryRoot()
                    / "src/app-winui/Assets/Square44x44Logo.scale-200.png";
                auto file = document_tests::Await(winrt::Windows::Storage::StorageFile::GetFileFromPathAsync(path.make_preferred().native()));
                DataPackage data;
                data.SetBitmap(RandomAccessStreamReference::CreateFromFile(file));
                extras->PasteImages(data.GetView());
                expect(notice == Localize(L"ChatNeedsVision"));
                extras->SetVision(true);
                extras->PasteImages(data.GetView());
                Pump([&] { return !extras->Pasting(); });
                expect(fatal(extras->Images().size() == 1_u));
                auto conversation = chat::NewConversation("Attachment test");
                auto cleanup = wil::scope_exit([&] { chat::DeleteConversation(conversation.id); });
                auto id = chat::StoreImage(conversation.id, extras->Images()[0].png);
                chat::Entry message{folia::ai::MessageRole::User, "describe"};
                message.images = {id};
                chat::AppendEntry(conversation.id, message);
                auto history = chat::LoadHistory(conversation.id);
                folia::ai::agent::Options options{"fixture"};
                options.loadImage = [&](auto const& stored) { return chat::LoadImage(conversation.id, stored); };
                bool imageSent = false;
                auto request = [&](folia::ai::ModelRequest const& wire, auto, auto const&) {
                    auto const& parts = wire.messages.back().content;
                    imageSent = parts.size() == 2 && parts.back().kind == folia::ai::ContentKind::Image;
                    folia::ai::ModelResult result;
                    result.message.content.push_back({folia::ai::ContentKind::Text, "Test"});
                    return result;
                };
                folia::ai::agent::Run(history, options, {}, request, {}, {});
                expect(imageSent);
                extras->Clear();
                expect(extras->Images().empty());
            } catch (winrt::hresult_error const& e) {
                throw std::runtime_error(winrt::to_string(e.message()));
            }
        };

        "agent journal pages older turns without gaps and restores the latest context checkpoint"_test = [] {
            auto conversation = chat::NewConversation("Journal test");
            auto cleanup = wil::scope_exit([&] { chat::DeleteConversation(conversation.id); });
            auto const& id = conversation.id;
            for (int t = 0; t < 11; ++t) {
                chat::AppendEntry(id, {folia::ai::MessageRole::User, std::to_string(t)});
                chat::Entry entry{folia::ai::MessageRole::Assistant, std::string(20000, 'a') + std::to_string(t)};
                entry.reasoning = "saved summary";
                entry.activities.push_back({"search_open_tab", "Notes", false, "match"});
                entry.steps.push_back({entry.markdown.size(), entry.reasoning.size(), 1});
                entry.usage.inputTokens = 201;
                entry.usage.cachedInputTokens = 124;
                if (t == 9) {
                    auto checkpoint = chat::LoadHistory(id);
                    checkpoint.summary = "Earlier turns";
                    checkpoint.summarized = 16;
                    chat::AppendEntry(id, entry, &checkpoint);
                } else chat::AppendEntry(id, entry);
            }
            auto recent = chat::ReadHistoryPage(id);
            expect(recent.entries.size() == 8_u && recent.entries.front().markdown == "7");
            auto older = chat::ReadHistoryPage(id, recent.before);
            expect(older.entries.size() == 8_u && older.entries.front().markdown == "3");
            auto first = chat::ReadHistoryPage(id, older.before);
            expect(first.entries.size() == 6_u && first.entries.front().markdown == "0" && first.before == 0);
            auto context = chat::LoadHistory(id);
            expect(context.entries.size() == 6_u && context.retired == 16_u);
            expect(context.summary == "Earlier turns" && context.entries.front().markdown == "8");
            expect(recent.entries.back().activities.front().detail == "match");
            expect(recent.entries.back().usage.inputTokens.value_or(0) == 201_u);
            expect(recent.entries.back().usage.cachedInputTokens.value_or(0) == 124_u);
            context.summary = "All eleven turns";
            context.summarized = context.entries.size();
            chat::AppendCompaction(id, context);
            auto reopened = chat::LoadHistory(id);
            expect(reopened.entries.empty() && reopened.retired == 22_u && reopened.summary == "All eleven turns");
            auto visible = chat::ReadHistoryPage(id);
            expect(visible.entries.size() == 8_u && visible.compactions == std::vector<std::size_t>{8});
            chat::AppendEntry(id, {folia::ai::MessageRole::User, "Next"});
            expect(chat::LoadHistory(id).entries.front().markdown == "Next");
            auto recall = chat::ConversationHistoryTool(id);
            auto results = recall.invoke(Json{{"query", std::string(64, 'a') + "0"}}, {});
            auto match = results.at("matches").at(0);
            auto original = recall.invoke(Json{{"message", match.at("message")}, {"offset", std::uint64_t{19990}}}, {});
            expect(original.at("text").get<std::string>().starts_with(std::string(10, 'a')));
            expect(original.at("next_offset").is_null());
            expect(recall.invoke(Json{{"query", "saved summary"}}, {}).at("matches").empty());
        };

        "agent transcript pages on demand and preserves the reading position during output"_test = [] {
            auto conversation = chat::NewConversation("Paging fixture");
            auto cleanup = wil::scope_exit([&] { chat::DeleteConversation(conversation.id); });
            std::string markdown;
            for (int paragraph = 0; paragraph < 24; ++paragraph) markdown += "A paragraph of the long reply.\n\n";
            for (int i = 0; i < 9; ++i) {
                chat::AppendEntry(conversation.id, {folia::ai::MessageRole::User, "Question " + std::to_string(i)});
                chat::AppendEntry(conversation.id, {folia::ai::MessageRole::Assistant, markdown});
            }
            auto shell = Access::Impl(visual_tests::Window());
            Access::Open(shell, conversation.id);
            auto host = Access::Host(shell);
            auto close = wil::scope_exit([&] { Access::Close(shell); });
            Pump([&] { return host.Content() != nullptr; });
            auto root = host.Content().as<Grid>();
            auto findText = [&](auto title) {
                return Find<TextBlock>(root, [&](auto const& item) { return item.Text() == title; });
            };
            auto action = [&](auto key) {
                return Find<Button>(root, [&](auto const& item) {
                    return Automation::AutomationProperties::GetName(item) == Localize(key);
                });
            };
            auto scroll = Find<ScrollViewer>(root, [](auto const& item) { return item.Name() == L"ConversationScroll"; });
            Pump([&] { return root.IsLoaded() && scroll.ScrollableHeight() > 150 && scroll.VerticalOffset() > 60; });
            expect(findText(L"Question 8") && !findText(L"Question 4"));
            Invoke(action(L"ChatOlderMessages"));
            Pump([&] { return findText(L"Question 4") && !findText(L"Question 8"); });
            Pump([&] { return scroll.VerticalOffset() < 1; });
            Capture(visual_tests::Window(), "history.png");
            expect(scroll.VerticalOffset() < 1.);
            auto firstQuestion = findText(L"Question 1");
            auto firstReply = Find<Canvas>(root, [](auto const& canvas) {
                return std::wstring_view(Automation::AutomationProperties::GetName(canvas)).starts_with(L"A paragraph");
            });
            if (!expect(firstQuestion && firstReply)) return;
            auto visible = [&](FrameworkElement const& item) {
                auto origin = item.TransformToVisual(scroll).TransformPoint({0,0});
                return origin.X >= 0 && origin.X + item.ActualWidth() <= scroll.ActualWidth() + 1 &&
                       origin.Y >= 0 && origin.Y < scroll.ActualHeight();
            };
            auto centered = [&] {
                auto left = firstReply.TransformToVisual(scroll).TransformPoint({0,0}).X;
                auto right = scroll.ActualWidth() - firstReply.ActualWidth() - left;
                return std::abs(left - right) < 3;
            };
            if (!visible(firstQuestion) || !visible(firstReply) || !centered()) {
                auto q = firstQuestion.TransformToVisual(scroll).TransformPoint({0,0});
                auto r = firstReply.TransformToVisual(scroll).TransformPoint({0,0});
                throw std::runtime_error(std::format("Page layout: viewport {}x{}, question ({},{}), reply ({},{}) width {}",
                    scroll.ActualWidth(), scroll.ActualHeight(), q.X, q.Y, r.X, r.Y, firstReply.ActualWidth()));
            }
            auto window = visual_tests::Window();
            auto originalSize = window.AppWindow().Size();
            window.AppWindow().Resize({1120, 850});
            Pump([&] { return scroll.ActualWidth() < 700 && centered() && visible(firstQuestion); });
            window.AppWindow().Resize(originalSize);
            Pump([&] { return scroll.ActualWidth() > 800 && centered(); });
            Invoke(action(L"ChatOlderMessages"));
            Pump([&] { return findText(L"Question 0") && !action(L"ChatOlderMessages").IsEnabled(); });
            Invoke(action(L"ChatLatest"));
            Pump([&] { return findText(L"Question 8") && scroll.VerticalOffset() > 60; });
            Pump([&] { root.UpdateLayout(); return scroll.ScrollableHeight() - scroll.VerticalOffset() < 2; });
            // Inject streaming events into a transcript mounted in the same window.
            auto transcript = chat::ChatTranscript::Create(conversation.id, Access::Theme(shell), {});
            host.Content(transcript->Element());
            root = transcript->Element();
            scroll = Find<ScrollViewer>(root, [](auto const& item) { return item.Name() == L"ConversationScroll"; });
            Pump([&] { return root.IsLoaded() && scroll.VerticalOffset() > 60; });
            scroll.ChangeView(nullptr, 0., nullptr, true);
            Pump([&] { return scroll.VerticalOffset() < 1 && action(L"ChatLatest").Visibility() == Visibility::Visible; });
            transcript->Begin();
            transcript->Progress(folia::ai::agent::ProgressKind::StepStarted, {});
            transcript->Progress(folia::ai::agent::ProgressKind::TextSnapshot, L"More output");
            root.UpdateLayout();
            expect(scroll.VerticalOffset() < 1.);
            transcript->Finish();
        };

        "an untouched reasoning slider inherits without adding a selectable service stop"_test = [] {
            auto window = visual_tests::Window();
            auto shell = Access::Impl(window);
            auto conversation = chat::NewConversation("Effort fixture");
            Access::Open(shell, conversation.id);
            auto host = Access::Host(shell);
            Pump([&] { return host.Content() != nullptr; });
            auto old = host.Content();
            auto restore = wil::scope_exit([&]{ host.Content(old); Access::Close(shell); chat::DeleteConversation(conversation.id); });
            std::vector<std::string> chosen;
            chat::ChatModelPicker picker([](int){}, [&](std::string level){ chosen.push_back(std::move(level)); }, []{});
            chat::ChatPalette palette;
            palette.Apply(Access::Theme(shell).colors);
            picker.SetPalette(palette);
            std::array<winrt::hstring, 1> names{L"Model"};
            std::array<std::string, 2> levels{"none", "high"};
            picker.SetModels(names, 0);
            picker.SetReasoning(levels, {});
            host.Content(picker.Element());
            Pump([&]{ return picker.Element().IsLoaded(); });
            picker.Open();
            auto flyout = picker.Element().Flyout().as<Flyout>();
            auto panel = flyout.Content().as<Grid>();
            auto title = panel.FindName(L"EffortTitle").as<TextBlock>();
            auto slider = panel.FindName(L"Efforts").as<Slider>();
            Pump([&]{ return slider.IsLoaded() && slider.ActualWidth() > 0; });
            expect(std::wstring_view(title.Text()).compare(Localize(L"AIReasoningDefault")) == 0);
            expect(chosen.empty());
            expect(slider.Minimum() == 0. && slider.Maximum() == 1.);
            auto presenter = window.AppWindow().Presenter().as<winrt::Microsoft::UI::Windowing::OverlappedPresenter>();
            auto wasTopmost = presenter.IsAlwaysOnTop();
            auto restoreTop = wil::scope_exit([&]{ presenter.IsAlwaysOnTop(wasTopmost); });
            presenter.IsAlwaysOnTop(true);
            POINT previous{};
            ::GetCursorPos(&previous);
            auto pointer = wil::scope_exit([&]{ ::SetCursorPos(previous.x, previous.y); });
            auto local = slider.TransformToVisual(nullptr).TransformPoint({8, static_cast<float>(slider.ActualHeight() * .5)});
            auto p = slider.XamlRoot().CoordinateConverter().ConvertLocalToScreen(local);
            ::SetCursorPos(p.X, p.Y);
            auto stable = std::chrono::steady_clock::now() + std::chrono::milliseconds(350);
            Pump([&]{ return std::chrono::steady_clock::now() >= stable; });
            INPUT clicks[2]{};
            clicks[0].type = clicks[1].type = INPUT_MOUSE;
            clicks[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
            clicks[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
            winrt::check_bool(::SendInput(2, clicks, sizeof(INPUT)) == 2);
            Pump([&]{ return !chosen.empty(); });
            expect(chosen == std::vector<std::string>{"none"});
            picker.SetReasoning(levels, "high");
            expect(chosen.size() == 1_u && slider.Value() == 1.);
            picker.SetReasoning(std::span(levels).first(1), {});
            expect(slider.Maximum() == 0.);
            expect(std::wstring_view(title.Text()).compare(Localize(L"AIReasoningDefault")) == 0);
            picker.SetReasoning({}, {});
            expect(chosen.size() == 1_u);
            flyout.Hide();
        };

        "reply cursor and click agree on text, links, and the blank end of a line"_test = [] {
            using Shape = winrt::Microsoft::UI::Input::InputSystemCursorShape;
            auto window = visual_tests::Window();
            auto shell = Access::Impl(window);
            auto conversation = chat::NewConversation("Pointer fixture");
            Access::Open(shell, conversation.id);
            auto host = Access::Host(shell);
            Pump([&] { return host.Content() != nullptr; });
            auto old = host.Content();
            auto restore = wil::scope_exit([&] { host.Content(old); Access::Close(shell); chat::DeleteConversation(conversation.id); });
            app_tests::MouseInput mouse(window);
            auto appearance = std::make_shared<chat::ChatMarkdownAppearance>();
            appearance->SetTheme(Access::Theme(shell));
            auto reply = chat::ChatReplySurface::Create("Plain text\n\n[Open the note](folia-doc:note)\n\nLast line", appearance);
            int opens = 0;
            reply->openDocument = [&](auto const& url) { if (url == "folia-doc:note") ++opens; };
            Grid page;
            Button hintOwner;
            hintOwner.Content(winrt::box_value(L"Document"));
            hintOwner.HorizontalAlignment(HorizontalAlignment::Left);
            hintOwner.VerticalAlignment(VerticalAlignment::Top);
            chat::SetHint(hintOwner, L"Full document name");
            page.Children().Append(hintOwner);
            auto paper = reply->Element();
            paper.Width(360);
            paper.VerticalAlignment(VerticalAlignment::Center);
            page.Children().Append(paper);
            host.Content(page);
            Pump([&] { return paper.IsLoaded() && paper.ActualHeight() > 48; });
            auto settled = std::chrono::steady_clock::now() + std::chrono::milliseconds(450);
            Pump([&] { return std::chrono::steady_clock::now() >= settled; });
            // Find a painted glyph on each line, independent of font metrics and DPI.
            const int height = static_cast<int>(paper.ActualHeight());
            auto origin = app_tests::MouseInput::ScreenPoint(paper, {0, 0});
            const double dpi = paper.XamlRoot().RasterizationScale();
            auto desktop = ::GetDC(nullptr);
            auto dc = ::CreateCompatibleDC(desktop);
            auto w = static_cast<int>(std::ceil(340 * dpi)), h = static_cast<int>(std::ceil(height * dpi));
            auto bitmap = ::CreateCompatibleBitmap(desktop, w, h);
            auto oldBitmap = ::SelectObject(dc, bitmap);
            auto release = wil::scope_exit([&] {
                ::SelectObject(dc, oldBitmap); ::DeleteObject(bitmap); ::DeleteDC(dc); ::ReleaseDC(nullptr, desktop);
            });
            winrt::check_bool(::BitBlt(dc, 0, 0, w, h, desktop, origin.X, origin.Y, SRCCOPY));
            auto ink = [&](int paragraph) {
                for (int y = paragraph * height / 3; y < (paragraph + 1) * height / 3; ++y) {
                    int row = static_cast<int>(std::lround(y * dpi));
                    auto background = ::GetPixel(dc, w - 1, row);
                    for (int x = 4; x < 65; x += 2) {
                        auto pixel = ::GetPixel(dc, static_cast<int>(std::lround(x * dpi)), row);
                        if (std::abs(int(GetGValue(pixel)) - int(GetGValue(background))) > 65)
                            return winrt::Windows::Foundation::Point{static_cast<float>(x), static_cast<float>(y)};
                    }
                }
                throw std::runtime_error("could not locate the rendered paragraph");
            };
            auto input = paper.as<IUIElementProtected>();
            auto move = [&](winrt::Windows::Foundation::Point point, std::optional<Shape> wanted) {
                mouse.Move(paper, point);
                Pump([&] {
                    auto cursor = input.ProtectedCursor().try_as<winrt::Microsoft::UI::Input::InputSystemCursor>();
                    return (cursor ? std::optional{cursor.CursorShape()} : std::nullopt) == wanted;
                });
            };
            auto first = ink(0), link = ink(1), last = ink(2);
            mouse.Move(hintOwner, {12, 12});
            Primitives::Popup hint{nullptr};
            Pump([&] {
                for (auto const& popup : Media::VisualTreeHelper::GetOpenPopupsForXamlRoot(paper.XamlRoot())) {
                    if (popup.PlacementTarget() == hintOwner) { hint = popup; return true; }
                }
                return false;
            });
            expect(hint.IsConstrainedToRootBounds());
            move(first, Shape::IBeam);
            Pump([&] { return !hint.IsOpen(); });
            move(link, Shape::Hand);
            move({330, link.Y}, Shape::Arrow);
            mouse.Click();
            move(link, Shape::Hand);
            expect(opens == 0_i);
            mouse.Click();
            Pump([&] { return opens == 1; });
            mouse.Left(true);
            move({330, link.Y}, Shape::IBeam);
            mouse.Move(paper, link);
            mouse.Left(false);
            move(last, Shape::IBeam);
            expect(opens == 1_i) << "dragging a selection back to its starting link does not open it";
        };

        "the chat wheel animates reading-distance steps and reverses away from the live edge"_test = [] {
            auto conversation = chat::NewConversation("Wheel fixture");
            auto cleanup = wil::scope_exit([&] { chat::DeleteConversation(conversation.id); });
            std::string markdown;
            for (int i = 0; i < 80; ++i) markdown += "Text to scroll through.\n\n";
            chat::AppendEntry(conversation.id, {folia::ai::MessageRole::Assistant, markdown});

            auto window = visual_tests::Window();
            auto shell = Access::Impl(window);
            Access::Open(shell, conversation.id);
            auto close = wil::scope_exit([&] { Access::Close(shell); });
            auto host = Access::Host(shell);
            Pump([&] { return host.Content() != nullptr; });
            ScrollViewer viewer{nullptr};
            Pump([&] {
                viewer = Find<ScrollViewer>(host.Content().try_as<DependencyObject>(), [](auto const& item) { return item.Name() == L"ConversationScroll"; });
                return viewer && viewer.IsLoaded() && viewer.ScrollableHeight() > 500
                    && viewer.ScrollableHeight() - viewer.VerticalOffset() < 1;
            });
            app_tests::MouseInput mouse(window);
            mouse.Move(viewer, {static_cast<float>(viewer.ActualWidth() * .5), static_cast<float>(viewer.ActualHeight() * .35)});
            using Clock = std::chrono::steady_clock;
            std::vector<double> distances;
            auto bottom = viewer.VerticalOffset();
            // Windows can combine or accelerate consecutive physical wheel pulses.
            // The reading curve consumes the delta delivered by each routed event.
            double expected = bottom;
            auto wheelEvent = winrt::box_value(Input::PointerEventHandler([&](auto const&, Input::PointerRoutedEventArgs const& e) {
                expected = std::clamp(expected - e.GetCurrentPoint(viewer).Properties().MouseWheelDelta(), 0., viewer.ScrollableHeight());
            }));
            viewer.AddHandler(UIElement::PointerWheelChangedEvent(), wheelEvent, true);
            auto detach = wil::scope_exit([&] { viewer.RemoveHandler(UIElement::PointerWheelChangedEvent(), wheelEvent); });
            auto changed = viewer.ViewChanged(winrt::auto_revoke, [&](auto const&, auto const&) {
                distances.push_back(bottom - viewer.VerticalOffset());
            });
            auto settle = [] {
                auto until = Clock::now() + std::chrono::milliseconds(1100);
                Pump([&] { return Clock::now() >= until; });
            };
            settle();
            mouse.Wheel(WHEEL_DELTA);
            settle();
            expect(std::abs(bottom - viewer.VerticalOffset() - WHEEL_DELTA) < 1.)
                << std::format("one notch moved {} DIPs", bottom - viewer.VerticalOffset());
            expect(std::ranges::count_if(distances, [](double d) { return d > 2. && d < 118.; }) > 2)
                << "the reading curve presents intermediate positions";
            mouse.Wheel(WHEEL_DELTA, 2);
            settle();
            expect(expected < bottom - WHEEL_DELTA && std::abs(expected - viewer.VerticalOffset()) < 1.) << "consecutive pulses accumulate the delivered distance";
            mouse.Wheel(-WHEEL_DELTA, 5);
            settle();
            expect(std::abs(bottom - viewer.VerticalOffset()) < 1.) << std::format("return ended {} DIPs from bottom", bottom - viewer.VerticalOffset());
            mouse.Wheel(WHEEL_DELTA / 4, 2);
            settle();
            expect(expected < bottom && std::abs(expected - viewer.VerticalOffset()) < 1.) << "fractional pulses reverse away from the live edge";
        };

        "agent activity stays between its text passages, live and after reopening"_test = [] {
            using enum folia::ai::agent::ProgressKind;
            auto window = visual_tests::Window();
            auto shell = Access::Impl(window);
            auto conversation = chat::NewConversation("Activity sequence");
            Access::Open(shell, conversation.id);
            auto host = Access::Host(shell);
            auto old = host.Content();
            auto cleanup = wil::scope_exit([&] { host.Content(old); Access::Close(shell); chat::DeleteConversation(conversation.id); });
            auto view = chat::ChatTranscript::Create(conversation.id, Access::Theme(shell), {});
            host.Content(view->Element());
            view->Begin();
            view->Progress(StepStarted, {});
            view->Progress(TextDelta, L"先查看笔记里对收敛性的说明。");
            view->Progress(Reading, L"read_workspace_file notes.md");
            auto root = Find<StackPanel>(host, [](auto const& e) { return e.Name() == L"ChatTurn"; });
            auto caption = [](DependencyObject const& element) {
                return Find<Button>(element, [](auto const& b) { return b.Name() == L"ChatActivitySummary"; });
            };
            Pump([&] {
                root = Find<StackPanel>(host, [](auto const& e) { return e.Name() == L"ChatTurn"; });
                return root && root.Children().Size() == 2 && caption(root);
            });
            expect(std::wstring_view(Automation::AutomationProperties::GetName(caption(root))).contains(L"notes.md"));
            Capture(window, "activity-running.png");
            view->Progress(ToolResult, L"{\"action\":\"read_workspace_file notes.md\",\"detail\":\"3. Convergence\"}");
            view->Progress(StepStarted, {});
            view->Progress(ReasoningSnapshot, L"核对笔记中的边界条件");
            view->Progress(TextDelta, L"## 结论\n\n这里需要有界性。");
            const auto query = L"theorem.md · \nu and \\nu";
            const auto search = winrt::hstring(L"search_open_tab ") + query;
            view->Progress(Reading, search);
            view->Progress(ToolResult, winrt::to_hstring(Json{{"action", winrt::to_string(search)}, {"detail", "line 17"}}.dump()));
            view->Progress(StepStarted, {});
            view->Progress(TextDelta, L"见文档第十七行。");
            chat::Entry reply{folia::ai::MessageRole::Assistant};
            auto first = winrt::to_string(L"先查看笔记里对收敛性的说明。");
            auto second = first + "\n\n" + winrt::to_string(L"## 结论\n\n这里需要有界性。");
            reply.markdown = second + "\n\n" + winrt::to_string(L"见文档第十七行。");
            reply.reasoning = winrt::to_string(L"核对笔记中的边界条件");
            reply.activities = {{"read_workspace_file", "notes.md", false, "3. Convergence"},
                {"search_open_tab", winrt::to_string(query), false, "line 17"}};
            auto n = reply.reasoning.size();
            reply.steps = {{first.size(),0,0},{first.size(),0,1},{first.size(),n,1},{second.size(),n,1},
                {second.size(),n,2},{reply.markdown.size(),n,2}};
            chat::AppendEntry(conversation.id, reply);
            view->Finish();
            auto check = [&](StackPanel const& turn) {
                auto children = turn.Children();
                if (!expect(children.Size() == 5_u)) return;
                expect(children.GetAt(0).try_as<Canvas>() && children.GetAt(2).try_as<Canvas>() && children.GetAt(4).try_as<Canvas>());
                auto firstTrace = children.GetAt(1);
                auto summary = caption(firstTrace);
                expect(std::wstring_view(Automation::AutomationProperties::GetName(summary)).contains(L"notes.md"));
                Invoke(summary);
                expect(Find<Button>(firstTrace, [](auto const& b) { return b.Name() == L"ChatActivityItem"; }) != nullptr);
                auto thought = Find<Button>(firstTrace, [](auto const& b) {
                    return b.Name() == L"ChatActivityItem" && Automation::AutomationProperties::GetName(b) == Localize(L"ChatThought");
                });
                if (expect(thought != nullptr)) {
                    Invoke(thought);
                    expect(Find<TextBlock>(firstTrace, [](auto const& t) {
                        return t.Name() == L"ChatActivityDetail" && t.Text() == L"核对笔记中的边界条件";
                    }) != nullptr);
                }
                auto lastTrace = children.GetAt(3);
                expect(std::wstring_view(Automation::AutomationProperties::GetName(caption(lastTrace))).contains(L"\u240Au and \\nu"));
                Invoke(caption(lastTrace));
                expect(Find<Button>(lastTrace, [](auto const& b) { return b.Name() == L"ChatActivityItem"; }) == nullptr);
                expect(Find<TextBlock>(lastTrace, [](auto const& t) { return t.Text() == L"line 17"; }) != nullptr);
            };
            host.UpdateLayout();
            check(root);
            auto reopened = chat::ChatTranscript::Create(conversation.id, Access::Theme(shell), {});
            host.Content(reopened->Element());
            Pump([&] { root = Find<StackPanel>(host, [](auto const& e) { return e.Name() == L"ChatTurn"; }); return root && root.IsLoaded(); });
            check(root);
            Capture(window, "activity-timeline.png");
        };

        "agent sessions share the preview tab until kept or edited"_test = [] {
            auto window = visual_tests::Window();
            auto shell = Access::Impl(window);
            Access::KeepActive(shell);
            auto first = chat::NewConversation("Preview");
            auto second = chat::NewConversation("Preview");
            auto cleanup = wil::scope_exit([&] {
                chat::DeleteConversation(first.id);
                chat::DeleteConversation(second.id);
            });
            Access::RefreshSidebar(shell);
            auto items = Access::Sidebar(shell).Items();
            unsigned matches = 0;
            for (std::uint32_t i = 0; i < items.Size(); ++i) {
                auto item = items.GetAt(i);
                if (item.as<winrt::Windows::Foundation::IStringable>().ToString() != L"Preview") continue;
                std::uint32_t index{};
                expect(items.IndexOf(item, index) && index == i);
                ++matches;
            }
            expect(matches >= 2_u);
            auto originalCount = Access::TabCount(shell);
            Access::Open(shell, first.id);
            auto host = Access::Host(shell);
            Pump([&] { host.UpdateLayout(); return host.IsLoaded() && host.Content() && host.ActualWidth() > 0; });
            expect(!Access::Active(shell)->kept);
            Access::Open(shell, second.id);
            auto secondTab = Access::Active(shell);
            expect(secondTab->chatId == second.id && !secondTab->kept);
            expect(Access::TabCount(shell) == originalCount + 1);
            Access::Open(shell, second.id, WorkspaceOpenMode::Keep);
            expect(Access::Active(shell) == secondTab && secondTab->kept);
            Access::Open(shell, first.id);
            auto firstTab = Access::Active(shell);
            expect(!firstTab->kept && Access::TabCount(shell) == originalCount + 2);
            TextBox input{nullptr};
            Pump([&] {
                host.UpdateLayout();
                input = Find<TextBox>(host, [](auto const& box) { return box.PlaceholderText() == Localize(L"ChatPrompt"); });
                return input && input.IsLoaded();
            });
            input.Text(L"An unsent draft");
            Pump([&] { return firstTab->kept; });
            Access::Open(shell, second.id);
            Access::Open(shell, first.id);
            expect(Access::Active(shell) == firstTab && input.Text() == L"An unsent draft");
            Access::CloseId(shell, firstTab->id);
            Access::CloseId(shell, secondTab->id);
        };

        "agent edit activity preserves decisions, excerpts and document links after interruption"_test = [] {
            using enum folia::ai::agent::ProgressKind;
            using folia::ai::agent::EditReceipt;
            auto shell = Access::Impl(visual_tests::Window());
            auto conversation = chat::NewConversation("Review edits");
            Access::Open(shell, conversation.id);
            auto host = Access::Host(shell);
            auto old = host.Content();
            auto cleanup = wil::scope_exit([&] { host.Content(old); Access::Close(shell); chat::DeleteConversation(conversation.id); });
            auto view = chat::ChatTranscript::Create(conversation.id, Access::Theme(shell), {});
            host.Content(view->Element());
            chat::Entry reply{folia::ai::MessageRole::Assistant};
            reply.interrupted = true;
            reply.documents.push_back({"notes-tab", {}, records::NewId()});
            auto link = "folia-doc:" + reply.documents.front().token + "#L4";
            reply.activities = {
                {"create_document", "Draft", true, {}, false, EditReceipt{true}},
                {"edit_workspace_file", "other.md", true, "Text changed."},
                {"edit_open_tab", "notes.md", false, "@@ -4 +4,2 @@\n-old\n+new\n+next", false, EditReceipt{false, 2, 1, link}}};
            view->Begin();
            view->AddReference(reply.documents.front());
            auto summary = [&] { return Find<Button>(host, [](auto const& item) { return item.Name() == L"ChatActivitySummary"; }); };
            for (auto const& tool : reply.activities) {
                auto action = tool.name + " " + tool.target;
                view->Progress(Reading, winrt::to_hstring(action));
                host.UpdateLayout();
                if (!expect(summary() != nullptr)) return;
                auto label = tool.name == "create_document" ? L"ChatActionCreateNow" : L"ChatActionEditNow";
                expect(std::wstring_view(Automation::AutomationProperties::GetName(summary())).starts_with(Localize(label)));
                // Interrupt progress delivery immediately after the final editor transaction.
                if (&tool == &reply.activities.back()) break;
                Json event{{"action", action}, {"failed", tool.failed}, {"detail", tool.detail}};
                if (tool.edit) event["edit"] = folia::ai::agent::EncodeEditReceipt(*tool.edit);
                view->Progress(ToolResult, winrt::to_hstring(event.dump()));
                auto done = tool.edit ? L"ChatActionCreateRejected" : L"ChatActionEditFailed";
                expect(std::wstring_view(Automation::AutomationProperties::GetName(summary())).starts_with(Localize(done)));
            }
            chat::AppendEntry(conversation.id, reply);
            view->Finish();
            auto check = [&] {
                bool opened = false;
                view->openDocument = [&](auto const& uri, auto const& docs) {
                    opened = uri == link && docs == reply.documents;
                };
                auto disconnect = wil::scope_exit([&] { view->openDocument = {}; });
                host.UpdateLayout();
                auto button = summary();
                if (!expect(button != nullptr)) return;
                const auto name = Automation::AutomationProperties::GetName(button);
                const std::wstring_view text(name);
                expect(text.starts_with(Localize(L"ChatActionEditDone")));
                expect(text.contains(L"notes.md") && text.contains(L"+2") && text.contains(L"−1"));
                expect(text.contains(Localize(L"ChatActionCreateRejected")) && text.contains(Localize(L"ChatActionEditFailed")));
                Invoke(button);
                auto edited = Find<Button>(host, [](auto const& row) {
                    return row.Name() == L"ChatActivityItem" &&
                        std::wstring_view(Automation::AutomationProperties::GetName(row)).contains(L"notes.md");
                });
                if (!expect(edited != nullptr)) return;
                Invoke(edited);
                expect(Find<ListView>(host, [](auto const& list) { return list.Name() == L"ChatEditExcerpt"; }) != nullptr);
                auto open = Find<Button>(host, [](auto const& item) { return item.Name() == L"ChatEditOpen"; });
                if (!expect(open != nullptr)) return;
                Invoke(open);
                expect(opened);
            };
            check();
            view = chat::ChatTranscript::Create(conversation.id, Access::Theme(shell), {});
            host.Content(view->Element());
            if (!expect(view->LastReply() && view->LastReply()->activities.size() == 3)) return;
            expect(view->LastReply()->activities.back().detail == reply.activities.back().detail);
            check();
        };

        "a failed journal write keeps the reply and edit shortcut and retries only local storage"_test = [] {
            auto shell = Access::Impl(visual_tests::Window());
            auto conversation = chat::NewConversation("Save recovery");
            chat::AppendEntry(conversation.id, {folia::ai::MessageRole::User, "Revise the notes"});
            Access::Open(shell, conversation.id);
            auto host = Access::Host(shell);
            auto old = host.Content();
            auto cleanup = wil::scope_exit([&] {
                host.Content(old);
                Access::Close(shell);
                chat::DeleteConversation(conversation.id);
            });
            auto view = chat::ChatTranscript::Create(conversation.id, Access::Theme(shell), {});
            host.Content(view->Element());
            int retries = 0;
            view->retry = [&] { ++retries; };
            chat::Entry entry{folia::ai::MessageRole::Assistant, "Revised"};
            entry.interrupted = true;
            entry.documents.push_back({"notes", {}, records::NewId()});
            auto link = "folia-doc:" + entry.documents.front().token + "#B0";
            entry.activities.push_back({"edit_open_tab", "Notes", false, "-a\n+b", false,
                folia::ai::agent::EditReceipt{false, 1, 1, link}});
            view->Begin();
            view->Finish(std::move(entry));
            auto action = [&](wchar_t const* key) {
                return Find<Button>(host, [&](auto const& e) {
                    return Automation::AutomationProperties::GetName(e) == Localize(key);
                });
            };
            Pump([&] { return action(L"ChatRetrySave") != nullptr; });
            expect(chat::LoadHistory(conversation.id).entries.size() == 1_u);
            expect(view->LastReply() && view->LastReply()->markdown == "Revised");
            expect(Find<Button>(host, [](auto const& e) { return e.Name() == L"ChatChangedFiles"; }) != nullptr);
            {
                auto log = records::Path(chat::storage::LogFolder(), conversation.id, L".jsonl");
                wil::unique_hfile lock(CreateFileW(log.c_str(), GENERIC_READ, FILE_SHARE_READ,
                    nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
                if (!expect(static_cast<bool>(lock))) return;
                Invoke(action(L"ChatRetrySave"));
                Pump([&] {
                    return Find<TextBlock>(host, [](auto const& e) { return e.Text() == Localize(L"ChatRetrySaveFailed"); }) != nullptr;
                });
                expect(view->LastReply() && view->LastReply()->markdown == "Revised" && retries == 0);
                expect(action(L"ChatRetrySave") != nullptr);
            }
            Invoke(action(L"ChatRetrySave"));
            Pump([&] { return action(L"ChatRetryReadOnly") != nullptr; });
            expect(view->SavePendingReply() && retries == 0_i);
            auto saved = chat::LoadHistory(conversation.id);
            if (expect(saved.entries.size() == 2_u) &&
                expect(!saved.entries.back().activities.empty() && saved.entries.back().activities.front().edit.has_value()))
                expect(saved.entries.back().activities.front().edit->link == link);
        };

        "agent split toolbar opens and revisits the cited line beside the chat"_test = [] {
            auto window = visual_tests::Window();
            auto shell = Access::Impl(window);
            auto conversation = chat::NewConversation("Split reference");
            Access::Open(shell, conversation.id);
            auto chatTab = Access::Active(shell)->id;
            auto fixture = std::filesystem::temp_directory_path() / ("folia-citation-" + records::NewId() + ".md");
            { std::ofstream file(fixture); file << "First\n\nSecond\n\nThird"; }
            auto cleanup = wil::scope_exit([&] {
                Access::CloseId(shell, chatTab);
                chat::DeleteConversation(conversation.id);
                DeleteFileW(fixture.c_str());
            });
            auto chatHost = Access::Host(shell);
            Pump([&] { chatHost.UpdateLayout(); return chatHost.IsLoaded() && chatHost.Content() && chatHost.ActualWidth() > 0; });
            auto split = Find<Button>(chatHost, [](auto const& button) {
                return button.Visibility() == Visibility::Visible && Automation::AutomationProperties::GetName(button) == Localize(L"SplitEditor");
            });
            if (!expect(split != nullptr)) return;
            Invoke(split);
            Pump([&] { return Access::Split(shell) && Access::Companion(shell) == chatTab; });
            Access::OpenReference(shell, chatTab, {}, fixture, 3);
            try {
                Pump([&] {
                    auto doc = Access::Active(shell);
                    std::error_code ec;
                    return doc->editor.get() != nullptr && std::filesystem::equivalent(doc->path, fixture, ec) &&
                        doc->editor->loaded && !doc->editor->pendingLocation;
                });
            } catch (std::exception const&) {
                auto doc = Access::Active(shell);
                throw std::runtime_error(std::format("Citation load: expected {}, actual {}, loaded {}, opening {}, pending {}",
                    fixture.string(), doc->path.string(), static_cast<bool>(doc->editor) && doc->editor->loaded,
                    static_cast<bool>(doc->editor) && doc->editor->opening, static_cast<bool>(doc->editor) && doc->editor->pendingLocation.has_value()));
            }
            auto doc = Access::Active(shell);
            auto& session = doc->editor->session;
            expect(!doc->referenceKey.empty()) << "Newly opened editors can be cited immediately";
            expect(session.EditableSource(session.Selection().active.container_id) == U"Second") << "Open at line three";
            expect(Access::Companion(shell) == chatTab);
            auto id = doc->id;
            Access::OpenReference(shell, chatTab, doc->referenceKey, {}, 5);
            expect(Access::Active(shell)->id == id && Access::Companion(shell) == chatTab);
            expect(session.EditableSource(session.Selection().active.container_id) == U"Third") << "Revisit the displayed editor at line five";
            Capture(window, "split-reference.png");
            Access::CloseId(shell, id);
            if (Access::Split(shell)) Access::CloseRightView(shell);
            Pump([&] { return !Access::Split(shell); });
        };

        "inline edits transfer to the existing split chat and commit the selected occurrence once"_test = [] {
            completion_tests::Server server(R"({"id":"revise","status":"completed","output":[{"type":"function_call",
                "call_id":"range-1","name":"replace_selection","arguments":"{\"markdown\":\"**after**\"}"}]})", 200, false, "application/json");
            models::ModelProfile draft{{}, "Inline selection test", server.baseUrl};
            draft.models.push_back({{}, "Selection test", {}, "fixture"});
            auto profile = models::SaveProfile(std::move(draft), std::nullopt);
            auto conversation = chat::NewConversation("Inline review");
            conversation.model = profile.models.front().id;
            chat::SaveConversationOptions(conversation);
            auto window = winrt::Folia::implementation::App::Current()->CreateMainWindow();
            auto shell = Access::Impl(window);
            auto cleanup = wil::scope_exit([&] {
                Access::DiscardFixture(shell);
                window.Close();
                chat::DeleteConversation(conversation.id);
                models::DeleteProfile(profile.id);
            });
            window.Activate();
            auto root = window.Content().as<FrameworkElement>();
            Pump([&] { return root.IsLoaded(); });
            Access::Open(shell, conversation.id, WorkspaceOpenMode::Keep);
            auto chatId = Access::Active(shell)->id;
            auto host = Access::Host(shell);
            Pump([&] { return host.Content() != nullptr && host.ActualWidth() > 0; });
            auto split = Find<Button>(host, [](auto const& item) {
                return Automation::AutomationProperties::GetName(item) == Localize(L"SplitEditor");
            });
            Invoke(split);
            Pump([&] { return Access::Split(shell) && Access::Companion(shell) == chatId; });
            auto document = Access::Active(shell);
            auto& session = document->editor->session;
            session.SetText(L"before and before");
            auto begin = session.Selection().active;
            begin.source_offset = 11;
            auto end = begin;
            end.source_offset += 6;
            session.SetSelection(begin, end);
            Access::Inline(shell);
            auto button = [&](wchar_t const* name) {
                return Find<Button>(root, [name](auto const& item) { return item.Name() == name; });
            };
            Pump([&] { return button(L"InlineEditSend") != nullptr; });
            auto input = Find<TextBox>(root, [](auto const& t) { return t.Name() == L"InlineEditPrompt"; });
            input.Text(L"Make this bold");
            Invoke(button(L"InlineEditSend"));
            Pump([&] { return button(L"InlineEditKeep").IsEnabled(); });
            expect(session.DocumentSnapshotUtf8() == "before and before");
            Capture(window, "edit-inline-review.png");
            Invoke(button(L"InlineEditTransfer"));
            Pump([&] { return Access::Active(shell)->id == chatId && Access::Waiting(shell); });
            expect(Access::Companion(shell) == document->id);
            expect(session.DocumentSnapshotUtf8() == "before and before");
            Capture(window, "edit-side-review.png");
            Invoke(button(L"ChatReviewKeepAll"));
            Pump([&] { return !Access::Waiting(shell); });
            expect(server.receivedRequests.load() == 1 && session.DocumentSnapshotUtf8() == "before and **after**");
            Access::OpenReference(shell, chatId, document->referenceKey, {}, 1);
            Pump([&] { return Access::Active(shell)->id == document->id; });
            expect(Access::Undo(shell) && session.DocumentSnapshotUtf8() == "before and before");
        };

        "agent finishes a draft before review and preserves the next prompt when kept"_test = [] {
            completion_tests::Server server(R"({"id":"create","status":"completed","output":[{"type":"function_call",
                "call_id":"draft-1","name":"create_document","arguments":"{\"title\":\"Plan.md\",\"content\":\"# Plan\\n\"}"}]})",
                200, false, "application/json", {}, 4096, {R"({"id":"done","status":"completed","output":[{"type":"message",
                "role":"assistant","content":[{"type":"output_text","text":"Draft ready."}]}]})"});
            models::ModelProfile draft{{}, "Draft review test", server.baseUrl};
            draft.models.push_back({{}, "Draft test", {}, "fixture"});
            auto profile = models::SaveProfile(std::move(draft), std::nullopt);
            auto conversation = chat::NewConversation("Review draft");
            conversation.model = profile.models.front().id;
            conversation.openTabs = false;
            chat::SaveConversationOptions(conversation);
            conversation = chat::RenameConversation(conversation.id, "Review draft");
            auto window = winrt::Folia::implementation::App::Current()->CreateMainWindow();
            auto shell = Access::Impl(window);
            auto cleanup = wil::scope_exit([&] {
                Access::DiscardFixture(shell);
                window.Close();
                chat::DeleteConversation(conversation.id);
                models::DeleteProfile(profile.id);
            });
            window.Activate();
            Pump([&] { return window.Content().as<FrameworkElement>().IsLoaded(); });
            Access::ShowSidebar(shell);
            Access::Open(shell, conversation.id, WorkspaceOpenMode::Keep);
            auto host = Access::Host(shell);
            Pump([&] { return host.IsLoaded() && host.Content() && host.ActualWidth() > 0; });
            auto before = Access::TabCount(shell);
            auto input = Find<TextBox>(host, [](auto const& e) { return e.PlaceholderText() == Localize(L"ChatPrompt"); });
            auto send = Find<Button>(host, [](auto const& e) {
                return Automation::AutomationProperties::GetName(e) == Localize(L"ChatSend");
            });
            if (!expect(input != nullptr && send != nullptr)) return;
            input.Text(L"Draft a plan in Plan.md.");
            Invoke(send);
            auto button = [&](wchar_t const* name) {
                return Find<Button>(host, [name](auto const& e) { return e.Name() == name; });
            };
            Pump([&] {
                auto keep = button(L"ChatReviewKeepAll");
                return Access::Waiting(shell) && keep && keep.IsEnabled() && server.receivedRequests.load() == 2;
            });
            expect(Access::TabCount(shell) == before);
            expect(input.MaxHeight() > input.MinHeight());
            expect(button(L"ChatChangedFiles") == nullptr);
            input.Text(L"Unsent follow-up");
            Invoke(button(L"ChatReviewKeepAll"));
            Pump([&] { return !Access::Waiting(shell); });
            expect(Access::TabCount(shell) == before + 1 && input.Text() == L"Unsent follow-up");
            expect(Access::Active(shell)->kind == WorkspaceTabKind::Chat);
            expect(server.receivedRequests.load() == 2);
            auto doc = Access::LastTab(shell);
            expect(doc->path.empty() && doc->kept && doc->IsModified());
            expect(doc->editor->session.DocumentSnapshotUtf8() == "# Plan\n");
        };

        "agent keeps a dropped reply inline, streams the retry and preserves a manual title"_test = [] {
            std::string part = R"(data: {"choices":[{"index":0,"delta":{"content":"### First streamed heading\n\n"},"finish_reason":null}]})" "\n\n";
            std::string more = R"(data: {"choices":[{"index":0,"delta":{"content":"**Second part**"},"finish_reason":null}]})" "\n\n";
            std::string done = R"(data: {"choices":[{"index":0,"delta":{},"finish_reason":"stop"}]})" "\n\ndata: [DONE]\n\n";
            completion_tests::Server server(part, 200, false, "text/event-stream", std::chrono::milliseconds(250), part.size(),
                {"", part + more + done}, {503, 200});
            models::ModelProfile draft{{}, "Streaming test", server.baseUrl};
            draft.protocol = folia::ai::ApiProtocol::ChatCompletions;
            draft.models.push_back({{}, "Test stream", {}, "streaming-model"});
            draft.models.front().maxOutputTokens = 62000;
            auto profile = models::SaveProfile(std::move(draft), std::nullopt);
            auto conversation = chat::NewConversation("New");
            conversation.model = profile.models.front().id;
            chat::SaveConversationOptions(conversation);
            conversation = chat::RenameConversation(conversation.id, "Pinned title");
            auto window = visual_tests::Window();
            auto shell = Access::Impl(window);
            Access::Open(shell, conversation.id);
            auto cleanup = wil::scope_exit([&] { Access::Close(shell); chat::DeleteConversation(conversation.id); models::DeleteProfile(profile.id); });
            auto host = Access::Host(shell);
            Pump([&] { host.UpdateLayout(); return host.IsLoaded() && host.Content() && host.ActualWidth() > 0; });
            auto input = Find<TextBox>(host, [](auto const& e) { return e.PlaceholderText() == Localize(L"ChatPrompt"); });
            auto action = [&](auto name) { return Find<Button>(host, [&](auto const& e) {
                return e.Visibility() == Visibility::Visible && Automation::AutomationProperties::GetName(e) == Localize(name);
            }); };
            if (!expect(input != nullptr && action(L"ChatSend") != nullptr)) return;
            input.Text(L"Stream a heading");
            Invoke(action(L"ChatSend"));
            Pump([&] { return action(L"ChatRetry") != nullptr; });
            auto failed = chat::LoadHistory(conversation.id);
            expect(failed.entries.size() == 2_u);
            expect(!failed.entries.back().error.empty() && failed.entries.back().markdown.find("heading") != std::string::npos);
            auto note = Find<TextBlock>(host, [&](auto const& e) { return winrt::to_string(e.Text()) == failed.entries.back().error; });
            expect(note != nullptr);
            Capture(window, "interrupted.png");
            auto other = winrt::Folia::implementation::App::Current()->CreateMainWindow();
            other.Activate();
            auto receiver = Access::Impl(other);
            auto closeOther = wil::scope_exit([&] { other.Close(); });
            Pump([&] { return other.Content().as<FrameworkElement>().IsLoaded(); });
            window.Activate();
            Invoke(action(L"ChatRetry"));
            Pump([&] { return server.receivedRequests == 3 && action(L"ChatStop") != nullptr; });
            auto live = [&] { return Find<Canvas>(host, [](auto const& c) {
                return c.Name() == L"ChatMarkdownReply" && Automation::AutomationProperties::GetName(c).empty() && c.ActualHeight() > 10;
            }); };
            Pump([&] { return live() != nullptr && chat::LoadHistory(conversation.id).entries.size() == 2; });
            auto original = live();
            input.Text(L"Unsent follow-up");
            expect(Access::MoveActive(shell, receiver));
            host = Access::Host(receiver);
            other.Activate();
            Pump([&] { return input.IsLoaded() && input.XamlRoot() == host.XamlRoot(); });
            expect(input.Text() == L"Unsent follow-up");
            Capture(other, "streaming.png");
            Pump([&] { return action(L"ChatStop") == nullptr && chat::LoadHistory(conversation.id).entries.size() == 3; });
            expect(std::wstring_view(Automation::AutomationProperties::GetName(original)).contains(L"Second part"));
            const auto result = chat::LoadHistory(conversation.id);
            expect(result.entries.back().error.empty() && result.entries.back().markdown.find("Second part") != std::string::npos);
            expect(chat::LoadConversation(conversation.id).title == "Pinned title");
            expect(server.receivedRequests.load() == 3);
            expect(server.requests.back().find("62000") != std::string::npos);
            expect(Access::MoveActive(receiver, shell));
        };

        "chat title and compact use the configured output and the first listed effort"_test = [] {
            auto response = [](std::string text) {
                using folia::ai::Json;
                return Json{{"id", "response"}, {"status", "completed"},
                    {"output", Json::array({{{"type", "message"}, {"role", "assistant"},
                        {"content", Json::array({{{"type", "output_text"}, {"text", std::move(text)}}})}}})}}.dump();
            };
            const auto summary = "Long summary " + std::string(9'000, 'x');
            completion_tests::Server server(response("A reply"), 200, false, "application/json", {}, 4096,
                {response("Budget example"), response(summary)});
            models::ModelProfile draft{{}, "Request budget test", server.baseUrl};
            draft.models.push_back({{}, "Budget model", {}, "budget-fixture", "a-later", false, {"z-first", "a-later"}});
            draft.models.front().maxInputTokens = 128'000;
            draft.models.front().maxOutputTokens = 100'000;
            auto profile = models::SaveProfile(std::move(draft), std::nullopt);
            auto conversation = chat::NewConversation("New chat");
            conversation.model = profile.models.front().id;
            conversation.effort = "a-later";
            chat::SaveConversationOptions(conversation);
            auto window = visual_tests::Window();
            auto shell = Access::Impl(window);
            Access::Open(shell, conversation.id);
            auto cleanup = wil::scope_exit([&] {
                Access::Close(shell);
                chat::DeleteConversation(conversation.id);
                models::DeleteProfile(profile.id);
            });
            auto host = Access::Host(shell);
            TextBox input{nullptr};
            Button send{nullptr};
            Pump([&] {
                host.UpdateLayout();
                input = Find<TextBox>(host, [](auto const& field) { return field.PlaceholderText() == Localize(L"ChatPrompt"); });
                send = Find<Button>(host, [](auto const& button) {
                    return Automation::AutomationProperties::GetName(button) == Localize(L"ChatSend");
                });
                return input && send && input.IsLoaded() && send.IsLoaded();
            });
            expect(fatal(input && send));
            input.Text(L"Remember a decision.");
            Invoke(send);
            Pump([&] { return chat::LoadConversation(conversation.id).title == "Budget example" && send.IsEnabled(); });
            input.Text(L"/compact");
            Invoke(send);
            Pump([&] { return chat::LoadHistory(conversation.id).summary == summary; });
            const auto page = chat::ReadHistoryPage(conversation.id);
            expect(page.entries.size() == 2_u && page.compactions == std::vector<std::size_t>{2});
            expect(fatal(server.receivedRequests.load() == 3_i));
            for (std::size_t index = 0; index < 3; ++index) {
                auto const& request = server.requests.at(index);
                const auto body = folia::ai::Json::parse(request.substr(request.find("\r\n\r\n") + 4));
                expect(body.at("max_output_tokens").get<unsigned>() == 100'000_u);
                expect(body.at("reasoning").at("effort").get<std::string>() == (index == 0 ? "a-later" : "z-first"));
            }
        };

        "agent chat opens a tab, calls the configured model, and reopens the saved conversation"_test = [] {
            completion_tests::Server server(R"({"id":"first","status":"completed","output":[{"type":"function_call",
                "call_id":"read-1","name":"list_open_tabs","arguments":"{}"}]})",
                200, false, "application/json", {}, 4096, {R"({"id":"answer","status":"completed",
                "usage":{"input_tokens":1864,"output_tokens":103},"output":[{"type":"reasoning","id":"r1",
                "summary":[{"type":"summary_text","text":"先查看打开的文档，再核对两种推导。"}]},
                {"type":"message","role":"assistant","content":[{"type":"output_text",
                "text":"### 等差数列的和\n\n把首尾两项配对，每一组都等于 **101**。一共有 50 组。\n\n$$\nS = 50 \\times 101 = 5050\n$$\n\n同样的思路也适用于任意等差数列。"}]}]})", R"({"id":"title","status":"completed","output":[{"type":"message","role":"assistant","content":[{"type":"output_text","text":"首尾配对求和"}]}]})", R"({"id":"summary","status":"completed","output":[{"type":"message","role":"assistant","content":[{"type":"output_text","text":"已解释首尾配对求和。"}]}]})"});
            models::ModelProfile draft{{}, "Loopback agent test", server.baseUrl + "/custom/complete"};
            draft.fullUrl = true;
            draft.allowWebSearch = true;
            draft.models.push_back({{}, "Notes", {}, "fixture", "low", true, {"low", "medium", "high", "xhigh", "max"}});
            draft.models.front().maxInputTokens = 128000;
            draft.models.push_back({{}, "Loopback plain model", {}, "fixture-plain"});
            auto profile = models::SaveProfile(std::move(draft), std::nullopt);
            auto const& model = profile.models.front();
            auto conversation = chat::NewConversation("Temporary conversation");
            auto cleanup = wil::scope_exit([&] {
                chat::DeleteConversation(conversation.id); models::DeleteProfile(profile.id);
            });
            conversation.model = model.id;
            conversation.effort = model.effort;
            conversation.search = true;
            conversation.openTabs = true;
            chat::SaveConversationOptions(conversation);

            auto window = visual_tests::Window();
            window.AppWindow().Resize({1960, 1200});
            auto shell = Access::Impl(window);
            Access::KeepActive(shell);
            Access::ShowSidebar(shell);
            Access::Open(shell, conversation.id);
            auto host = Access::Host(shell);
            Pump([&] {
                host.UpdateLayout();
                return host.IsLoaded() && static_cast<bool>(host.Content());
            });
            expect(Access::Active(shell)->kind == WorkspaceTabKind::Chat);
            auto sidebar = Access::Sidebar(shell);
            expect(sidebar.Items().Size() > 0_u);
            auto addChat = Find<Button>(window.Content(), [](auto const& button) { return button.Name() == L"NewChatButton"; });
            expect(addChat && Grid::GetColumn(addChat) == 1);
            Pump([&] { return sidebar.SelectedIndex() >= 0 && sidebar.ContainerFromIndex(sidebar.SelectedIndex()) != nullptr; });
            auto row = sidebar.ContainerFromIndex(sidebar.SelectedIndex()).as<ListViewItem>();
            Pump([&] { return Find<TextBlock>(row, [](auto const& text) { return text.Text() == L"Temporary conversation"; }) != nullptr; });
            auto menu = row.ContextFlyout().try_as<MenuFlyout>();
            if (expect(menu != nullptr) && expect(menu.Items().Size() == 2_u)) {
                expect(winrt::to_string(menu.Items().GetAt(0).as<MenuFlyoutItem>().Text()) == winrt::to_string(Localize(L"ChatRename")));
                expect(winrt::to_string(menu.Items().GetAt(1).as<MenuFlyoutItem>().Text()) == winrt::to_string(Localize(L"ChatDelete")));
            }
            auto input = Find<TextBox>(host, [](auto const& field) { return field.PlaceholderText() == Localize(L"ChatPrompt"); });
            auto send = Find<Button>(host, [](auto const& button) {
                return Automation::AutomationProperties::GetName(button) == Localize(L"ChatSend");
            });
            if (!expect(static_cast<bool>(input)) || !expect(static_cast<bool>(send))) return;
            Pump([&] {
                window.Content().as<FrameworkElement>().UpdateLayout();
                return host.ActualWidth() > 300 && input.ActualWidth() > 200 && send.ActualWidth() > 0;
            });
            winrt::Microsoft::UI::Xaml::Media::Imaging::RenderTargetBitmap image;
            auto chatPage = host.Content().as<Grid>();
            // RenderTargetBitmap does not include the Windows backdrop behind this page.
            auto oldBackground = chatPage.Background();
            chatPage.Background(Media::SolidColorBrush({255, 247, 248, 250}));
            document_tests::Await(image.RenderAsync(chatPage));
            chatPage.Background(oldBackground);
            auto pixels = document_tests::Await(image.GetPixelsAsync());
            visual_tests::SavePng(app_tests::RepositoryRoot()
                / "build/tests/agent-chat/composer.png", image.PixelWidth(), image.PixelHeight(), pixels);

            auto picker = Find<Button>(host, [](auto const& button) {
                return std::wstring_view(Automation::AutomationProperties::GetName(button)).starts_with(L"Notes");
            });
            if (!expect(picker != nullptr)) return;
            auto flyout = picker.Flyout().as<Flyout>();
            auto panel = flyout.Content().as<Grid>();
            auto reasoning = panel.FindName(L"ReasoningPanel").as<StackPanel>();
            auto modelsPanel = panel.FindName(L"ModelsPanel").as<StackPanel>();
            auto efforts = panel.FindName(L"Efforts").as<Slider>();
            flyout.ShowAt(picker);
            Pump([&] { return efforts.IsLoaded() && reasoning.Visibility() == Visibility::Visible; });
            expect(efforts.Maximum() == 4. && efforts.Value() == 0.);
            auto face = panel.FindName(L"ScaleFace").as<Grid>();
            auto presenter = window.AppWindow().Presenter().as<winrt::Microsoft::UI::Windowing::OverlappedPresenter>();
            auto wasTopmost = presenter.IsAlwaysOnTop();
            presenter.IsAlwaysOnTop(true);
            auto restoreTop = wil::scope_exit([&]{ presenter.IsAlwaysOnTop(wasTopmost); });
            auto sample = [&](double x, double y) {
                auto local = face.TransformToVisual(nullptr).TransformPoint({static_cast<float>(x), static_cast<float>(y)});
                auto screen = face.XamlRoot().CoordinateConverter().ConvertLocalToScreen(local);
                auto dc = ::GetDC(nullptr);
                auto color = ::GetPixel(dc, screen.X, screen.Y);
                ::ReleaseDC(nullptr, dc);
                return color;
            };
            auto originalTheme = Access::Theme(shell);
            for (auto const& [accent, filename] : std::array{std::pair{folia::Color{174,64,74}, "accent-rose.png"},
                    std::pair{folia::Color{32,142,115}, "accent-jade.png"}}) {
                auto themed = originalTheme;
                themed.colors.shell_accent = accent;
                Access::ChatTheme(shell, themed);
                efforts.Value(2);
                Capture(window, filename);
                auto actual = send.Background().as<Media::SolidColorBrush>().Color();
                expect(actual.R == accent.r && actual.G == accent.g && actual.B == accent.b);
                expect(sample(face.ActualWidth() * .28, 8) == RGB(accent.r, accent.g, accent.b)) << "themed track color";
            }
            Access::ChatTheme(shell, originalTheme);
            for (auto const& [level, filename] : std::array{std::pair{0., "effort-first.png"}, std::pair{1., ""},
                    std::pair{2., "effort-middle.png"}, std::pair{3., ""}, std::pair{4., "effort-last.png"}}) {
                efforts.Value(level);
                Capture(window, filename);
                auto accent = originalTheme.colors.shell_accent;
                const double center = 12 + (face.ActualWidth() - 24) * level / efforts.Maximum();
                const auto trackX = level == 0 ? face.ActualWidth() * .28 : (center - 12) * .5;
                auto painted = sample(trackX, 8);
                expect((painted == RGB(accent.r, accent.g, accent.b)) == (level > 0)) << "filled stop " << level;
                auto surface = originalTheme.colors.shell_layer_bg;
                expect(sample(center, 13) == RGB(surface.r, surface.g, surface.b)) << "thumb color at stop " << level;
                if (level > 0 && level < efforts.Maximum()) {
                    auto fill = RGB(accent.r, accent.g, accent.b);
                    expect(sample(center - 10, 4) == fill) << "fill reaches the leading edge of the thumb at stop " << level;
                    expect(sample(center + 10, 4) != fill) << "fill stays behind the thumb at stop " << level;
                }
            }
            // Half opacity reproduces the flyout's opening frame. Both halves
            // of the handle must still have the same color over a filled track.
            efforts.Value(2);
            face.Opacity(.5);
            Capture(window, "effort-fading.png");
            auto center = face.ActualWidth() * .5;
            expect(sample(center - 6, 13) == sample(center + 6, 13)) << "translucent slider keeps the handle opaque over the track";
            face.Opacity(1);
            bool closed = false;
            auto closedEvent = flyout.Closed(winrt::auto_revoke, [&](auto const&, auto const&) { closed = true; });
            efforts.Value(2);
            Pump([&] { return chat::LoadConversation(conversation.id).effort == "high" && flyout.IsOpen(); });
            expect(!closed);
            Invoke(panel.FindName(L"ChooseModel").as<Button>());
            Pump([&] { return modelsPanel.Visibility() == Visibility::Visible; });
            auto modelList = panel.FindName(L"ModelList").as<ListView>();
            auto selected = modelList.SelectedIndex();
            auto plainIndex = -1;
            for (std::uint32_t index = 0; index < modelList.Items().Size(); ++index) {
                auto item = modelList.Items().GetAt(index).as<ListViewItem>();
                if (Automation::AutomationProperties::GetName(item) == L"Loopback plain model")
                    plainIndex = static_cast<int>(index);
            }
            auto access = Find<Button>(host, [](auto const& button) {
                return button.Name() == L"ChatAccessButton";
            });
            if (!expect(access != nullptr)) return;
            expect(static_cast<bool>(access.Content().try_as<TextBlock>())) << "permissions chip displays just its text label";
            auto accessMenu = access.Flyout().as<MenuFlyout>();
            ToggleMenuFlyoutItem allowSearch{nullptr};
            for (auto const& item : accessMenu.Items())
                if (item.Name() == L"ChatWebSearch") allowSearch = item.as<ToggleMenuFlyoutItem>();
            if (!expect(plainIndex >= 0 && allowSearch)) return;
            modelList.SelectedIndex(plainIndex);
            expect(!allowSearch.IsEnabled() && !allowSearch.IsChecked());
            expect(chat::LoadConversation(conversation.id).search);
            modelList.SelectedIndex(selected);
            expect(allowSearch.IsEnabled() && allowSearch.IsChecked());
            efforts.Value(2);
            Capture(window, "model-picker.png");
            expect(reasoning.Visibility() == Visibility::Visible);
            closed = false;
            flyout.Hide();
            Pump([&] { return closed; });
            bool accessClosed = false;
            auto accessEvent = accessMenu.Closed(winrt::auto_revoke, [&](auto const&, auto const&) { accessClosed = true; });
            accessMenu.ShowAt(access);
            Pump([&] { return accessMenu.IsOpen() && allowSearch.IsLoaded() && allowSearch.ActualWidth() > 0; });
            auto captureMenu = [&](DependencyObject node, wchar_t const* filename) {
                while (node && !node.try_as<MenuFlyoutPresenter>()) node = Media::VisualTreeHelper::GetParent(node);
                Media::Imaging::RenderTargetBitmap bitmap;
                document_tests::Await(bitmap.RenderAsync(node.as<MenuFlyoutPresenter>()));
                auto pixels = document_tests::Await(bitmap.GetPixelsAsync());
                visual_tests::SavePng(app_tests::RepositoryRoot()
                    / "build/tests/agent-chat" / filename, bitmap.PixelWidth(), bitmap.PixelHeight(), pixels);
            };
            captureMenu(allowSearch, L"access.png");
            accessMenu.Hide();
            Pump([&] { return accessClosed; });
            auto mention = Find<Button>(host, [](auto const& item) {
                return Automation::AutomationProperties::GetName(item) == Localize(L"ChatAddContent");
            });
            auto attachments = mention.Flyout().as<MenuFlyout>();
            expect(attachments.Items().Size() == 2_u);
            auto reference = attachments.Items().GetAt(0).as<MenuFlyoutItem>();
            auto addImage = attachments.Items().GetAt(1).as<MenuFlyoutItem>();
            attachments.ShowAt(mention);
            Pump([&] { return reference.IsLoaded() && reference.ActualWidth() > 0; });
            expect(reference.KeyboardAcceleratorTextOverride() == L"@" && !std::wstring_view(reference.Text()).contains(L'@'));
            expect(!addImage.IsEnabled());
            captureMenu(reference, L"add-content.png");
            attachments.Hide();
            Pump([&] { return !attachments.IsOpen(); });
            input.Text(L"@"); input.Select(1, 0);
            auto suggestions = Find<ListView>(host, [](auto const& item) { return item.Name() == L"ChatMentionList"; });
            Pump([&] { return suggestions && suggestions.Visibility() == Visibility::Visible && suggestions.Items().Size(); });
            Capture(window, "mentions.png");
            input.Text({});
            Pump([&] { return suggestions.Visibility() == Visibility::Collapsed; });
            input.Text(L"请用首尾配对解释从 1 加到 100 的结果。");
            input.Select(input.Text().size(), 0);
            input.Focus(FocusState::Programmatic);
            auto focus = GetFocus();
            if (!focus) throw std::runtime_error("No keyboard focus in test window");
            PostMessageW(focus, WM_KEYDOWN, VK_RETURN, 0x001C0001);
            PostMessageW(focus, WM_KEYUP, VK_RETURN, 0xC01C0001);
            try {
                Pump([&] { return chat::LoadHistory(conversation.id).entries.size() == 2; });
            } catch (std::exception const&) {
                throw std::runtime_error(std::format("Enter: requests {}, messages {}, text length {}, new line {}, keyboard focus {}, suggestions {}, shift {}",
                    server.receivedRequests.load(), chat::LoadHistory(conversation.id).entries.size(), input.Text().size(),
                    std::wstring_view(input.Text()).find_first_of(L"\r\n") != std::wstring_view::npos,
                    GetFocus() == focus, suggestions.Visibility() == Visibility::Visible, GetKeyState(VK_SHIFT) < 0));
            }
            auto history = chat::LoadHistory(conversation.id);
            expect(history.entries.back().markdown.find("**101**") != std::string::npos);
            expect(history.entries.back().reasoning.find("核对") != std::string::npos);
            expect(history.entries.back().activities.size() == 1_u);
            expect(history.entries.back().usage.inputTokens.value_or(0) == 1864_u);
            auto bubble = Find<Border>(host, [](auto const& item) {
                auto style = Application::Current().Resources().Lookup(winrt::box_value(L"ChatUserBubbleStyle"));
                return item.Style() == style;
            });
            expect(bubble != nullptr);
            auto scroll = Find<ScrollViewer>(host, [](auto const& item) { return item.Name() == L"ConversationScroll"; });
            expect(scroll != nullptr);
            auto surface = [&] { return Find<Canvas>(host, [](auto const& canvas) {
                return std::wstring_view(Automation::AutomationProperties::GetName(canvas)).contains(L"101");
            }); };
            Pump([&] { host.UpdateLayout(); return surface() && surface().Height() > 40; });
            auto thinking = Find<Button>(host, [](auto const& button) {
                return button.Name() == L"ChatActivitySummary";
            });
            if (expect(thinking != nullptr)) {
                Invoke(thinking);
                Capture(window, "activity-list.png");
                auto nested = Find<Button>(host, [&](auto const& button) { return button.Name() == L"ChatActivityItem" &&
                    std::wstring_view(Automation::AutomationProperties::GetName(button)).contains(L"核对"); });
                if (expect(nested != nullptr)) Invoke(nested);
                auto details = Find<TextBlock>(host, [](auto const& text) { return std::wstring_view(text.Text()).contains(L"先查看"); });
                Pump([&] { return details && details.Visibility() == Visibility::Visible; });
            }
            Capture(window, "conversation.png");
            Access::Dark(shell);
            window.AppWindow().Resize({1420, 1080});
            Capture(window, "conversation-dark.png");
            input.Text(L"第一行");
            input.Select(input.Text().size(), 0);
            input.Focus(FocusState::Programmatic);
            focus = GetFocus();
            {
                BYTE original[256]{}, shifted[256]{};
                winrt::check_bool(GetKeyboardState(original));
                std::ranges::copy(original, std::begin(shifted));
                shifted[VK_SHIFT] |= 0x80;
                winrt::check_bool(SetKeyboardState(shifted));
                auto restoreKeys = wil::scope_exit([&] { SetKeyboardState(original); });
                PostMessageW(focus, WM_KEYDOWN, VK_RETURN, 0x001C0001);
                PostMessageW(focus, WM_KEYUP, VK_RETURN, 0xC01C0001);
                Pump([&] { return std::wstring_view(input.Text()).find_first_of(L"\r\n") != std::wstring_view::npos; });
                expect(chat::LoadHistory(conversation.id).entries.size() == 2_u);
            }
            Pump([&] { return chat::LoadConversation(conversation.id).title == "首尾配对求和"; });
            expect(server.receivedRequests.load() == 3_i);
            expect(server.request.starts_with("POST /custom/complete HTTP/1.1"));
            expect(server.requests.at(0).find("\"type\":\"web_search\"") != std::string::npos);
            input.Text(L"/compact");
            input.Select(input.Text().size(), 0);
            input.Focus(FocusState::Programmatic);
            PostMessageW(GetFocus(), WM_KEYDOWN, VK_RETURN, 0x001C0001);
            PostMessageW(GetFocus(), WM_KEYUP, VK_RETURN, 0xC01C0001);
            Pump([&] { return chat::LoadHistory(conversation.id).summary == "已解释首尾配对求和。"; });
            auto compacted = chat::ReadHistoryPage(conversation.id);
            expect(compacted.entries.size() == 2_u && compacted.compactions == std::vector<std::size_t>{2});
            expect(server.receivedRequests.load() == 4_i);
            Access::Close(shell);
            Pump([&] { return Access::Active(shell)->kind == WorkspaceTabKind::Editor; });
            Access::Open(shell, conversation.id);
            Pump([&] { return host.Content() != nullptr; });
            expect(Access::Active(shell)->chatId == conversation.id);
            expect(chat::LoadConversation(conversation.id).title == "首尾配对求和");
            Access::Close(shell);
        };
    };
}
