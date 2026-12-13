#include "pch.h"
#include "agent/ChatEditReview.h"
#include "agent/ChatTools.h"
#include "localization/Localization.h"
#include "support/folia_test.hpp"
#include "visual_window.h"
#include "../support/DocumentControllerFixture.h"
#include <wil/resource.h>
#include <winrt/Microsoft.UI.Xaml.Automation.Peers.h>
#include <winrt/Microsoft.UI.Xaml.Automation.Provider.h>

namespace {
    using namespace boost::ut;
    using namespace winrt::Microsoft::UI::Xaml;
    using namespace winrt::Microsoft::UI::Xaml::Controls;
    using namespace winrt::Folia;
    using document_tests::Pump;
    using chat::ReviewAction;

    void Invoke(Button const& button) {
        Automation::Peers::ButtonAutomationPeer peer(button);
        peer.GetPattern(Automation::Peers::PatternInterface::Invoke).as<Automation::Provider::IInvokeProvider>().Invoke();
    }

    Grid Row(ListView const& list, int index) {
        Grid row{nullptr};
        Pump([&] {
            // A recycled row can retain its last size and label before the
            // replacement item is attached to the visual tree.
            list.UpdateLayout();
            auto item = list.ContainerFromIndex(index).try_as<ListViewItem>();
            if (!item || !item.IsLoaded() || list.IndexFromContainer(item) != index) return false;
            row = item.ContentTemplateRoot().try_as<Grid>();
            return row && row.IsLoaded() && row.ActualWidth() > 0 &&
                !row.FindName(L"ChatReviewLabel").as<TextBlock>().Text().empty();
        });
        return row;
    }

    suite review_list_tests = [] {
        "agent side review targets a change, a file or all files after folding and reordering"_test = [] {
            auto root = visual_tests::Window().Content().as<Grid>();
            chat::ChatEditReview review;
            auto card = review.Element();
            card.Width(238);
            card.VerticalAlignment(VerticalAlignment::Center);
            Grid::SetRowSpan(card, 6);
            Canvas::SetZIndex(card, 100);
            review.SetMaxHeight(245);
            root.Children().Append(card);
            auto remove = wil::scope_exit([&] {
                std::uint32_t index{};
                if (root.Children().IndexOf(card, index)) root.Children().RemoveAt(index);
            });
            expect(!review.Pending() && card.Visibility() == Visibility::Collapsed);
            std::array<chat::EditProposal, 2> files{};
            files[0].title = "a/notes.md";
            files[0].original = std::make_shared<std::string const>("Before");
            files[0].plan.changes = {{0, 6, "After", 0, 6}};
            files[1].title = "b/notes.md";
            files[1].original = std::make_shared<std::string const>("one\r\ntwo\rthree\nfour");
            files[1].plan.changes = {{5, 8, "New text", 5, 8}, {15, 19, "", 15, 19}};
            std::size_t calls = 0, file{}, change{};
            ReviewAction action{};
            review.act = [&](ReviewAction which, std::size_t f, std::size_t c) {
                ++calls;
                file = f;
                change = c;
                action = which;
            };
            constexpr auto all = std::string::npos;
            auto check = [&](Button const& button, ReviewAction which, std::size_t f, std::size_t c) {
                auto before = calls;
                expect(fatal(button.IsLoaded() && button.IsEnabled() && button.Visibility() == Visibility::Visible));
                Invoke(button);
                Pump([&] { return calls != before; });
                expect(calls == before + 1 && action == which && file == f && change == c);
            };
            review.Refresh(files, 1, 0, false);
            auto list = card.FindName(L"ChatReviewList").as<ListView>();
            auto toggle = card.FindName(L"ChatReviewToggle").as<Button>();
            auto keep = card.FindName(L"ChatReviewKeepAll").as<Button>();
            auto revert = card.FindName(L"ChatReviewRevertAll").as<Button>();
            auto button = [&](int i, wchar_t const* name) { return Row(list, i).FindName(name).as<Button>(); };
            Pump([&] { return list.IsLoaded() && list.Items().Size() == 4u; });
            expect(review.Pending());
            auto name = [&](int index) {
                return winrt::to_string(Row(list, index).FindName(L"ChatReviewLabel").as<TextBlock>().Text());
            };
            expect(name(0) != name(1));
            expect(Row(list, 2).FindName(L"ChatReviewActive").as<Border>().Visibility() == Visibility::Visible);
            auto line = Row(list, 3).FindName(L"ChatReviewLine").as<TextBlock>().Text();
            expect(winrt::to_string(line) == winrt::to_string(LocalizeFormat(L"ChatReviewLine", {L"4"})));
            for (auto b : {keep, revert, button(2, L"ChatReviewRewrite"), button(3, L"ChatReviewRevert")}) {
                auto left = b.TransformToVisual(card).TransformPoint({0, 0}).X;
                expect(left >= 0 && left + b.ActualWidth() <= card.ActualWidth() + 1);
            }
            check(button(3, L"ChatReviewOpen"), ReviewAction::Reveal, 1, 1);
            check(button(2, L"ChatReviewRewrite"), ReviewAction::Rewrite, 1, 0);
            check(button(2, L"ChatReviewKeep"), ReviewAction::Keep, 1, 0);
            check(button(3, L"ChatReviewRevert"), ReviewAction::Revert, 1, 1);
            check(button(0, L"ChatReviewKeep"), ReviewAction::Keep, 0, all);
            check(button(1, L"ChatReviewRevert"), ReviewAction::Revert, 1, all);
            check(keep, ReviewAction::Keep, all, all);
            check(revert, ReviewAction::Revert, all, all);

            review.Refresh(files, 1, 1, true);
            expect(!keep.IsEnabled() && !revert.IsEnabled());
            expect(!button(0, L"ChatReviewKeep").IsEnabled() && !button(3, L"ChatReviewRewrite").IsEnabled());
            check(button(2, L"ChatReviewOpen"), ReviewAction::Reveal, 1, 0);
            Invoke(button(1, L"ChatReviewOpen"));
            Pump([&] { return list.Items().Size() == 2u; });
            review.Refresh(files, 1, 1, false);
            expect(list.Items().Size() == 2u);
            Invoke(toggle);
            Pump([&] { return list.Visibility() == Visibility::Collapsed; });
            expect(calls == 9u && review.Pending());
            Invoke(toggle);
            Pump([&] { return list.Visibility() == Visibility::Visible; });
            std::swap(files[0], files[1]);
            review.Refresh(files, 0, 1, false);
            Pump([&] { return list.Items().Size() == 4u; });
            expect(name(2).find("four") != std::string::npos);
            check(button(2, L"ChatReviewKeep"), ReviewAction::Keep, 0, 1);

            // Metadata is owned by the list, including for rows not yet realized.
            card.RequestedTheme(ElementTheme::Dark);
            review.SetMaxHeight(130);
            files[0].plan.changes.resize(1);
            for (std::size_t i = 0; i < 2048; ++i)
                files[0].plan.changes.push_back({9 + i, 10 + i, "Change", 9 + i, 10 + i});
            files[0].original = std::make_shared<std::string const>(2060, 'a');
            std::weak_ptr<std::string const> original = files[0].original;
            review.Refresh(std::span(files).first(1), 0, 0, false);
            files[0] = {};
            expect(original.expired());
            Pump([&] { return list.Items().Size() == 2050u && card.ActualHeight() <= 131 && list.ActualHeight() > 0; });
            expect(!list.ContainerFromIndex(1500));
            list.ScrollIntoView(list.Items().GetAt(2049));
            check(button(2049, L"ChatReviewRevert"), ReviewAction::Revert, 0, 2048);
            review.Refresh({}, all, all, false);
            expect(!review.Pending() && list.Items().Size() == 0u && card.Visibility() == Visibility::Collapsed);
        };
    };
}
