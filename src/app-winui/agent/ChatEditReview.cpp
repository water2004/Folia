#include "pch.h"
#include "agent/ChatEditReview.h"
#include "agent/ChatHints.h"
#include "agent/ChatPalette.h"
#include "agent/ChatTools.h"
#include "localization/Localization.h"
#include "ui/TextListItem.h"
#include "workspace/WorkspaceIcons.h"
#include <winrt/Microsoft.UI.Xaml.Automation.h>
#include <winrt/Microsoft.UI.Xaml.Documents.h>
#include <winrt/Windows.System.h>

namespace winrt::Folia::chat {
    using namespace Microsoft::UI::Xaml;
    using namespace Controls;
    using Automation::AutomationProperties;
    using Windows::Foundation::IInspectable;

    namespace {
        DataTemplate Template(wchar_t const* key) {
            return Application::Current().Resources().Lookup(box_value(key)).as<DataTemplate>();
        }

        hstring DiffText(IInspectable const& item) {
            return item.as<Windows::Foundation::IStringable>().ToString();
        }

        struct DiffTemplates : DataTemplateSelectorT<DiffTemplates> {
            explicit DiffTemplates(bool draft) : added(Template(draft ? L"ChatDiffDraft" : L"ChatDiffAddition")) {}
            DataTemplate added;
            DataTemplate removed = Template(L"ChatDiffRemoval");
            DataTemplate context = Template(L"ChatDiffContext");
            DataTemplate note = Template(L"ChatDiffNote");

            DataTemplate SelectTemplateCore(IInspectable const& item) {
                auto text = DiffText(item);
                if (text.empty()) return context;
                switch (text.front()) {
                case L'+': return added;
                case L'-': return removed;
                case L' ': return context;
                default: return note;
                }
            }
            DataTemplate SelectTemplateCore(IInspectable const& item, DependencyObject const&) {
                return SelectTemplateCore(item);
            }
        };

        // A single changed Markdown line is often an entire paragraph. Mark
        // just the differing span without replacing its selectable text or
        // guessing how unrelated lines in a multi-line replacement pair up.
        Documents::TextRange ChangedSpan(ListViewBase const& list, int index) {
            auto items = list.Items();
            auto line = [&](int at) -> hstring {
                return at >= 0 && std::cmp_less(at, items.Size()) ? DiffText(items.GetAt(at)) : hstring{};
            };
            auto row = line(index);
            if (row.empty() || (row.front() != L'+' && row.front() != L'-')) return {};
            bool removed = row.front() == L'-';
            auto other = index + (removed ? 1 : -1);
            if (line(other) == Localize(L"ChatReviewNoNewline")) other += removed ? 1 : -1;
            auto pair = line(other);
            if (pair.empty() || pair.front() != (removed ? L'+' : L'-')) return {};
            auto before = line((std::min)(index, other) - 1);
            auto after = line((std::max)(index, other) + 1);
            if ((!before.empty() && before.front() == L'-') || (!after.empty() && after.front() == L'+')) return {};

            auto limit = (std::min)(row.size(), pair.size());
            std::uint32_t first = 1, tail = 0; // Skip the +/- gutter.
            while (first < limit && row[first] == pair[first]) ++first;
            while (tail < limit - first && row[row.size() - tail - 1] == pair[pair.size() - tail - 1]) ++tail;
            if (first == 1 && !tail) return {};
            // XAML uses UTF-16. A changed emoji can share either surrogate
            // with its previous spelling.
            if (first > 1 && IS_HIGH_SURROGATE(row[first - 1])) --first;
            if (tail && IS_LOW_SURROGATE(row[row.size() - tail])) --tail;
            return {static_cast<int>(first - 1), static_cast<int>(row.size() - first - tail)};
        }

        // Keep the patch's +/- or context marker in the list model, but out
        // of the selectable text. Wrapped lines then align with the source.
        void PresentLine(ListViewBase const& list, ContainerContentChangingEventArgs const& args) {
            if (args.InRecycleQueue()) return;
            auto row = DiffText(args.Item());
            if (!args.Phase()) args.RegisterUpdateCallback(PresentLine);
            if (row.empty() || (row.front() != L'+' && row.front() != L'-' && row.front() != L' ')) return;
            auto root = args.ItemContainer().ContentTemplateRoot().try_as<Grid>();
            if (!root) return;
            auto block = root.FindName(L"ChatDiffText").try_as<TextBlock>();
            if (!block) return;
            auto source = std::wstring_view(row).substr(1);
            block.Text(hstring(source));
            if (!args.Phase() || !block.TextHighlighters().Size()) return;
            auto trailing = source.substr(source.find_last_not_of(L" \t") + 1);
            std::wstring whitespace;
            for (auto ch : trailing.substr(0, 40)) whitespace += ch == L'\t' ? L'⇥' : L'·';
            if (trailing.size() > whitespace.size()) whitespace += L'…';
            SetHint(block, hstring(whitespace));
            // WinUI repaints on changes to the collection, not necessarily
            // on in-place edits to a previously attached range vector.
            auto highlights = block.TextHighlighters();
            auto marker = highlights.GetAt(0);
            highlights.RemoveAt(0);
            auto ranges = marker.Ranges();
            ranges.Clear();
            const auto span = ChangedSpan(list, args.ItemIndex());
            if (span.Length > 0) ranges.Append(span);
            highlights.Append(marker);
        }

    }

    ListView MakeChatDiff(hstring const& preview) {
        const bool draft = std::wstring_view(preview).starts_with(L"@@ -0,0 +");
        // Give the virtualizing panel data, so long proposals only instantiate
        // XAML for the visible lines. Markdown in a patch is always literal.
        std::vector<IInspectable> lines;
        auto append = [&](hstring text) { lines.push_back(make<ui::TextListItem>(std::move(text))); };
        std::wstring_view rest(preview);
        while (!rest.empty()) {
            auto end = rest.find(L'\n');
            auto line = rest.substr(0, end);
            if (line.starts_with(L"@@ -") && line.ends_with(L" @@") && line.find(L',') != line.npos) {
                auto first = line.substr(4, line.find(L',') - 4);
                if (first != L"0") append(LocalizeFormat(L"ChatDiffFromLine", {hstring(first)}));
            } else if (line == L"\\ No newline at end of file") {
                if (!draft) append(Localize(L"ChatReviewNoNewline"));
            } else append(hstring(line));
            if (end == rest.npos) break;
            rest.remove_prefix(end + 1);
        }
        auto list = Template(L"ChatDiffTemplate").LoadContent().as<ListView>();
        list.ItemTemplateSelector(make<DiffTemplates>(draft));
        list.ContainerContentChanging(PresentLine);
        list.ItemsSource(single_threaded_vector<IInspectable>(std::move(lines)));
        AutomationProperties::SetName(list, Localize(draft ? L"ChatReviewCreate" : L"ChatReviewEdit"));
        return list;
    }

    namespace {
        constexpr auto all = std::string::npos;
        struct Entry {
            std::size_t file = all, change = all;
            bool operator==(Entry const&) const = default;
        };
        struct Summary {
            std::size_t start, line;
            hstring text;
        };
        struct File {
            std::uint64_t id;
            hstring path, name;
            bool expanded;
            std::weak_ptr<std::string const> original;
            std::vector<Summary> changes;
        };

        // Summaries are a hint, not another document preview. Decode only a
        // short, valid UTF-8 prefix even if the proposal inserts an entire book.
        hstring Excerpt(std::string_view text) {
            auto end = (std::min)(text.size(), std::size_t{192});
            while (end && end < text.size() && (text[end] & 0xc0) == 0x80) --end;
            auto part = text.substr(0, end);
            std::string label;
            bool space = false;
            for (char ch : part) {
                if (ch == ' ' || ch == '\n' || ch == '\t' || ch == '\r') space = true;
                else {
                    if (space && !label.empty()) label += ' ';
                    space = false;
                    label += ch;
                }
            }
            if (label.empty()) return Localize(L"ChatReviewWhitespace");
            if (end < text.size()) label += "…";
            return to_hstring(label);
        }

        // The edit planner returns disjoint ranges in source order. Walk
        // each gap only once and reuse line numbers on focus/busy refreshes.
        File Describe(EditProposal const& proposal, hstring const& path, File const* previous, bool reveal) {
            auto name = std::wstring_view(path);
            name.remove_prefix(name.find_last_of(L"/\\") + 1);
            File file{proposal.tab.documentId, path, hstring(name), reveal || (previous && previous->expanded),
                proposal.original, {}};
            auto source = proposal.original ? std::string_view(*proposal.original) : std::string_view{};
            bool same = previous && previous->original.lock() == proposal.original;
            std::size_t cursor = 0, line = 1;
            file.changes.reserve(proposal.plan.changes.size());
            for (auto const& change : proposal.plan.changes) {
                auto index = file.changes.size();
                auto start = (std::min)(change.firstByte, source.size());
                if (same && index < previous->changes.size() && previous->changes[index].start == start)
                    line = previous->changes[index].line;
                else {
                    for (; cursor < start; ++cursor)
                        if (source[cursor] == '\n' || (source[cursor] == '\r' &&
                            (cursor + 1 == source.size() || source[cursor + 1] != '\n'))) ++line;
                }
                cursor = start;
                auto snippet = change.replacement.empty() ?
                    L"− " + Excerpt(source.substr(start, change.lastByte - start)) : Excerpt(change.replacement);
                file.changes.push_back({start, line, std::move(snippet)});
            }
            return file;
        }

        void Chevron(ContentControl const& control, bool expanded) {
            if (control.Tag() && unbox_value<bool>(control.Tag()) == expanded) return;
            auto icon = MakeWorkspaceIcon(expanded ? WorkspaceIcon::Chevron : WorkspaceIcon::ChevronRight,
                L"FoliaShellMutedForegroundBrush");
            icon.Width(12);
            icon.Height(12);
            control.Content(icon);
            control.Tag(box_value(expanded));
        }

        void Hint(Button const& button, hstring const& text, hstring const& context = {}) {
            SetHint(button, text);
            AutomationProperties::SetName(button, context.empty() ? text : text + L" · " + context);
        }
    }

    struct ChatEditReview::List final : std::enable_shared_from_this<List> {
        explicit List(decltype(act) const& callback) : dispatch(callback) {}

        decltype(act) const& dispatch;
        Border card = Template(L"ChatReviewTemplate").LoadContent().as<Border>();
        ListView view = card.FindName(L"ChatReviewList").as<ListView>();
        Button toggle = card.FindName(L"ChatReviewToggle").as<Button>();
        Button keep = card.FindName(L"ChatReviewKeepAll").as<Button>();
        Button revert = card.FindName(L"ChatReviewRevertAll").as<Button>();
        std::vector<File> files;
        std::vector<Entry> rows;
        Entry current;
        bool busy = false, expanded = true, compact = false;

        void Connect() {
            auto weak = weak_from_this();
            toggle.Click([weak](auto const&, auto const&) {
                if (auto self = weak.lock()) self->Expand(!self->expanded);
            });
            keep.Click([weak](auto const&, auto const&) {
                if (auto self = weak.lock()) self->Act(ReviewAction::Keep, {});
            });
            revert.Click([weak](auto const&, auto const&) {
                if (auto self = weak.lock()) self->Act(ReviewAction::Revert, {});
            });
            card.SizeChanged([weak](auto const&, SizeChangedEventArgs const& args) {
                if (auto self = weak.lock()) {
                    bool narrow = args.NewSize().Width < 305.;
                    if (narrow != self->compact) self->Header(narrow);
                }
            });
            view.ContainerContentChanging([weak](ListViewBase const&, ContainerContentChangingEventArgs const& args) {
                if (args.InRecycleQueue()) return;
                if (!args.ItemContainer().ContentTemplateRoot()) {
                    args.RegisterUpdateCallback([weak](ListViewBase const&, ContainerContentChangingEventArgs const& ready) {
                        if (ready.InRecycleQueue()) return;
                        if (auto self = weak.lock()) self->Present(ready.ItemContainer(), ready.ItemIndex());
                    });
                    return;
                }
                if (auto self = weak.lock()) self->Present(args.ItemContainer(), args.ItemIndex());
            });
            Header(false);
        }

        void Header(bool narrow) {
            compact = narrow;
            auto set = [narrow](Button const& button, wchar_t const* name, wchar_t const* icon) {
                auto text = Localize(name);
                button.Content(narrow ? Template(icon).LoadContent() : box_value(text));
                Hint(button, text);
            };
            set(keep, L"ChatReviewKeepAll", L"ChatReviewKeepIcon");
            set(revert, L"ChatReviewRevertAll", L"ChatReviewRevertIcon");
        }

        void Expand(bool show) {
            expanded = show;
            view.Visibility(show ? Visibility::Visible : Visibility::Collapsed);
            Chevron(card.FindName(L"ChatReviewChevron").as<ContentControl>(), show);
            auto title = card.FindName(L"ChatReviewTotal").as<TextBlock>().Text();
            auto command = Localize(show ? L"ChatReviewHide" : L"ChatReviewShow");
            AutomationProperties::SetName(toggle, title + L" · " + command);
            SetHint(toggle, command);
            AutomationProperties::SetName(view, title);
        }

        void Act(ReviewAction action, Entry row) {
            if (files.empty() || (busy && action != ReviewAction::Reveal)) return;
            auto callback = dispatch;
            if (callback) callback(action, row.file, row.change);
        }

        void Invoke(std::size_t index, ReviewAction action, bool keyboard) {
            if (index >= rows.size()) return;
            auto row = rows[index];
            if (row.change == all && action == ReviewAction::Reveal) {
                auto& file = files[row.file];
                file.expanded = !file.expanded;
                Populate(row);
                if (keyboard) {
                    view.UpdateLayout();
                    if (auto item = view.ContainerFromIndex(static_cast<int>(index)).try_as<ListViewItem>())
                        if (auto root = item.ContentTemplateRoot().try_as<Grid>())
                            root.FindName(L"ChatReviewOpen").as<Button>().Focus(FocusState::Keyboard);
                }
                return;
            }
            Act(action, row);
        }

        void Present(Primitives::SelectorItem const& item, std::size_t index) {
            if (index >= rows.size()) return;
            auto grid = item.ContentTemplateRoot().try_as<Grid>();
            if (!grid) return;
            auto row = rows[index];
            auto const& file = files[row.file];
            const bool heading = row.change == all;
            auto line = grid.FindName(L"ChatReviewLine").as<TextBlock>();
            auto count = grid.FindName(L"ChatReviewCount").as<TextBlock>();
            auto label = grid.FindName(L"ChatReviewLabel").as<TextBlock>();
            auto arrow = grid.FindName(L"ChatReviewFileChevron").as<ContentControl>();
            arrow.Visibility(heading ? Visibility::Visible : Visibility::Collapsed);
            count.Visibility(arrow.Visibility());
            line.Visibility(heading ? Visibility::Collapsed : Visibility::Visible);
            auto action = [&](wchar_t const* name, ReviewAction kind) {
                auto button = grid.FindName(name).as<Button>();
                if (!button.Tag()) {
                    if (kind == ReviewAction::Keep || kind == ReviewAction::Revert)
                        button.Content(Template(kind == ReviewAction::Keep ? L"ChatReviewKeepIcon" : L"ChatReviewRevertIcon").LoadContent());
                    button.Click([weak = weak_from_this(), kind](IInspectable const& sender, auto const&) {
                        auto source = sender.as<Button>();
                        if (auto self = weak.lock(); self && source.IsLoaded())
                            self->Invoke(unbox_value<std::uint32_t>(source.Tag()), kind, source.FocusState() == FocusState::Keyboard);
                    });
                }
                button.Tag(box_value(static_cast<std::uint32_t>(index)));
                button.IsEnabled(!busy || kind == ReviewAction::Reveal);
                return button;
            };
            auto open = action(L"ChatReviewOpen", ReviewAction::Reveal);
            auto rewrite = action(L"ChatReviewRewrite", ReviewAction::Rewrite);
            rewrite.Visibility(line.Visibility());
            hstring context = file.name;
            if (heading) {
                Chevron(arrow, file.expanded);
                count.Text(to_hstring(file.changes.size()));
                label.Text(file.name);
                Hint(open, file.path, Localize(file.expanded ? L"ChatReviewHide" : L"ChatReviewShow"));
            } else {
                auto const& summary = file.changes[row.change];
                line.Text(LocalizeFormat(L"ChatReviewLine", {to_hstring(summary.line)}));
                label.Text(summary.text);
                context = context + L" · " + line.Text();
                Hint(open, line.Text() + L" · " + summary.text, Localize(L"ChatReviewReveal"));
                Hint(rewrite, Localize(L"ChatReviewRewrite"), context);
            }
            Hint(action(L"ChatReviewKeep", ReviewAction::Keep), Localize(L"ChatReviewKeep"), context);
            Hint(action(L"ChatReviewRevert", ReviewAction::Revert), Localize(L"ChatReviewRevert"), context);
            grid.FindName(L"ChatReviewActive").as<Border>().Visibility(
                row == current ? Visibility::Visible : Visibility::Collapsed);
        }

        // Only the flattened, visible tree owns list slots. Container work is
        // bounded by the virtualizing panel, never by the proposal count.
        void Populate(Entry reveal) {
            std::vector<Entry> visible;
            for (std::size_t i = 0; i < files.size(); ++i) {
                visible.push_back({i, all});
                if (files[i].expanded)
                    for (std::size_t j = 0; j < files[i].changes.size(); ++j) visible.push_back({i, j});
            }
            rows = std::move(visible);
            if (view.Items().Size() != rows.size()) {
                std::vector<IInspectable> items;
                items.reserve(rows.size());
                for (std::uint32_t i = 0; i < rows.size(); ++i) items.push_back(box_value(i));
                view.ItemsSource(single_threaded_vector<IInspectable>(std::move(items)));
            } else if (auto panel = view.ItemsPanelRoot()) {
                for (auto const& child : panel.Children())
                    if (auto item = child.try_as<Primitives::SelectorItem>())
                        Present(item, view.IndexFromContainer(item));
            }
            if (reveal.file == all || !expanded) return;
            auto slot = std::ranges::find(rows, reveal);
            if (slot != rows.end())
                view.ScrollIntoView(view.Items().GetAt(static_cast<std::uint32_t>(slot - rows.begin())));
        }

        void Refresh(std::span<EditProposal const> proposals, Entry selected, bool working) {
            auto previous = std::move(files);
            files.clear();
            files.reserve(proposals.size());
            std::unordered_map<hstring, std::size_t> names;
            std::size_t total = 0;
            bool moved = current != selected || previous.empty();
            for (std::size_t i = 0; i < proposals.size(); ++i) {
                auto const& proposal = proposals[i];
                auto path = to_hstring(proposal.title);
                auto prior = std::ranges::find_if(previous, [&](File const& candidate) {
                    return proposal.tab.documentId ? candidate.id == proposal.tab.documentId :
                        !candidate.id && candidate.path == path;
                });
                bool active = selected.file == i || (selected.file >= proposals.size() && i == 0);
                if (active && (prior == previous.end() || static_cast<std::size_t>(prior - previous.begin()) != i)) moved = true;
                files.push_back(Describe(proposal, path, prior == previous.end() ? nullptr : &*prior, active && moved));
                ++names[files.back().name];
                total += proposal.plan.changes.size();
            }
            for (auto& file : files) {
                if (names.at(file.name) < 2) continue;
                std::filesystem::path path{std::wstring(file.path)};
                auto parent = path.parent_path().filename();
                if (!parent.empty()) file.name = hstring((parent / path.filename()).native());
            }
            current = selected;
            busy = working;
            card.Visibility(total ? Visibility::Visible : Visibility::Collapsed);
            if (!total) {
                expanded = true;
                files.clear();
                rows.clear();
                view.ItemsSource(nullptr);
                return;
            }
            keep.IsEnabled(!busy);
            revert.IsEnabled(!busy);
            card.FindName(L"ChatReviewTotal").as<TextBlock>().Text(LocalizeFormat(L"ChatReviewTotal", {to_hstring(total)}));
            Expand(expanded);
            Populate(moved ? current : Entry{});
        }
    };

    ChatEditReview::ChatEditReview() : list_(std::make_shared<List>(act)) { list_->Connect(); }
    FrameworkElement ChatEditReview::Element() const { return list_->card; }
    bool ChatEditReview::Pending() const { return !list_->files.empty(); }
    void ChatEditReview::SetTheme(ChatPalette const& palette) {
        list_->card.Background(palette.surface);
        list_->card.BorderBrush(palette.border);
        list_->keep.Foreground(palette.accent);
    }

    void ChatEditReview::SetMaxHeight(double available) {
        list_->card.MaxHeight((std::max)(0., available));
    }

    void ChatEditReview::Refresh(std::span<EditProposal const> proposals, std::size_t file, std::size_t change, bool busy) {
        list_->Refresh(proposals, {file, change}, busy);
    }
}
