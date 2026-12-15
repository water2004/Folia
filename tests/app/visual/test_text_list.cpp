#include "pch.h"
#include "agent/ChatComposerExtras.h"
#include "agent/ChatEditReview.h"
#include "workspace/EditorSidebarController.h"
#include "support/folia_test.hpp"
#include "visual_window.h"
#include "../support/DocumentControllerFixture.h"
#include <winrt/Microsoft.UI.Xaml.Automation.Peers.h>
#include <winrt/Windows.System.h>

namespace {
    using namespace boost::ut;
    using namespace winrt::Folia;
    using namespace winrt::Microsoft::UI::Xaml;
    using namespace winrt::Microsoft::UI::Xaml::Controls;
    using document_tests::Pump;

    struct ListHost {
        Grid root = visual_tests::Window().Content().as<Grid>();
        Grid panel;
        ListHost() {
            panel.Width(420);
            Grid::SetRowSpan(panel, 6);
            root.Children().Append(panel);
        }
        ~ListHost() {
            std::uint32_t index{};
            if (root.Children().IndexOf(panel, index)) root.Children().RemoveAt(index);
        }
    };

    void CheckNavigation(ListView const& list, int visibleIndex = 0) {
        using namespace Automation::Peers;
        using enum AutomationNavigationDirection;
        Pump([&] {
            list.UpdateLayout();
            auto row = list.ContainerFromIndex(visibleIndex).try_as<ListViewItem>();
            return row && row.IsLoaded() && list.IndexFromContainer(row) == visibleIndex;
        });
        auto peer = FrameworkElementAutomationPeer::CreatePeerForElement(list);
        auto children = peer.GetChildren();
        if (!expect(children && children.Size() > 0u)) return;
        auto next = peer.Navigate(FirstChild).try_as<AutomationPeer>();
        // Walk the same sibling chain as a UI Automation client, bounded by
        // the realized children so a cycle fails instead of hanging the test.
        for (auto const& child : children) {
            if (!expect(next && next == child)) return;
            next = next.Navigate(NextSibling).try_as<AutomationPeer>();
        }
        expect(!next);
    }

    bool ShowsLabel(DependencyObject const& root, std::wstring_view label) {
        if (auto block = root.try_as<TextBlock>()) return std::wstring_view(block.Text()).starts_with(label);
        for (int i = 0; i < Media::VisualTreeHelper::GetChildrenCount(root); ++i)
            if (ShowsLabel(Media::VisualTreeHelper::GetChild(root, i), label)) return true;
        return false;
    }

    suite text_list_tests = [] {
        "agent diff navigation visits repeated lines once and reaches the end"_test = [] {
            for (auto patch : {L"+first\n+second\n+third\n+fourth\n+last", L"+first\n+\n+third\n+\n+last"}) {
                ListHost host;
                auto list = chat::MakeChatDiff(patch);
                host.panel.Children().Append(list);
                expect(list.Items().Size() == 5u);
                CheckNavigation(list);
            }
            ListHost host;
            std::wstring patch = L"@@ -4,76 +4,114 @@\n";
            for (int i = 0; i < 38; ++i) patch += L" context\n-before\n+after\n+\n";
            auto list = chat::MakeChatDiff(winrt::hstring(patch));
            host.panel.Children().Append(list);
            CheckNavigation(list);
            auto line = [&](int i) {
                auto row = list.ContainerFromIndex(i).as<ListViewItem>().ContentTemplateRoot().as<Grid>();
                return row.Children().GetAt(0).as<TextBlock>().Text();
            };
            expect(winrt::to_string(line(0)) == winrt::to_string(LocalizeFormat(L"ChatDiffFromLine", {L"4"})));
            expect(line(1) == L"context" && line(2) == L"before" && line(3) == L"after" && line(4).empty());
            expect(list.Items().Size() == 153u && !list.ContainerFromIndex(152));
            list.ScrollIntoView(list.Items().GetAt(152));
            CheckNavigation(list, 152);
            expect(line(151) == L"after" && line(152).empty());
        };

        "outline navigation distinguishes headings with the same text"_test = [] {
            document_tests::Fixture fixture(false, L"# Notes\n\n## Detail\n\n# Notes\n", false);
            EditorSidebarController sidebar;
            ListHost host;
            ListView list;
            host.panel.Children().Append(list);
            sidebar.Attach(fixture.session, fixture.renderer, fixture.input, list, {});
            CheckNavigation(list);
            expect(ShowsLabel(list.ContainerFromIndex(2), L"Notes"));
            auto headings = fixture.session.RenderModel().outline.flat_items();
            bool reached = false;
            sidebar.SelectOutline(list.Items().GetAt(2), [&](auto position) { reached = position == headings.at(2)->position; });
            expect(reached && list.SelectedIndex() == 2);
            sidebar.Detach();
        };

        "chat mentions select the intended tab when names repeat"_test = [] {
            ListHost host;
            TextBox input;
            auto read = [](std::stop_token) { return chat::TabSnapshot{}; };
            std::vector<chat::OpenTab> tabs{{"notes.md", 1, read}, {"notes.md", 2, read}};
            auto extras = chat::ChatComposerExtras::Create(input, [&] { return tabs; },
                [] { return std::filesystem::path{}; }, {});
            host.panel.Children().Append(input);
            host.panel.Children().Append(extras->Element());
            auto list = extras->Element().Children().GetAt(0).as<ListView>();
            Pump([&] { return input.IsLoaded(); });
            extras->BeginMention();
            CheckNavigation(list);
            expect(list.Items().Size() == 2u);
            expect(ShowsLabel(list.ContainerFromIndex(1), L"notes.md"));
            using winrt::Windows::System::VirtualKey;
            expect(extras->HandleKey(VirtualKey::Down));
            expect(extras->HandleKey(VirtualKey::Tab));
            expect(!extras->Mentions(tabs[0]) && extras->Mentions(tabs[1]));
        };
    };
}
