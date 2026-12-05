#include "pch.h"

import std;

#include "export/PrintView.h"
#include "localization/Localization.h"
#include "workspace/WorkspaceIcons.h"
#include <robuffer.h>
#include <winrt/Microsoft.UI.Xaml.Automation.h>

namespace winrt::Folia
{
    using namespace Microsoft::UI::Xaml;
    using namespace Microsoft::UI::Xaml::Controls;
    using namespace Microsoft::UI::Xaml::Media;

    namespace
    {
        constexpr double paperGap = 18;
        constexpr std::array zoomSteps{0., -1., .75, 1., 1.25, 1.5, 2.};

        void Accessible(FrameworkElement const& control, wchar_t const* key)
        {
            Automation::AutomationProperties::SetName(control, Localize(key));
        }

        TextBlock Label(hstring const& text, double size = 14)
        {
            TextBlock label;
            label.Text(text);
            label.FontSize(size);
            label.VerticalAlignment(VerticalAlignment::Center);
            return label;
        }

        StackPanel Row(double gap)
        {
            StackPanel row;
            row.Orientation(Orientation::Horizontal);
            row.Spacing(gap);
            row.VerticalAlignment(VerticalAlignment::Center);
            return row;
        }

        void RowHeight(Grid const& grid, GridUnitType unit)
        {
            RowDefinition row;
            row.Height({1, unit});
            grid.RowDefinitions().Append(row);
        }

        void ColumnWidth(Grid const& grid, GridUnitType unit, double width = 1)
        {
            ColumnDefinition column;
            column.Width({width, unit});
            grid.ColumnDefinitions().Append(column);
        }

        void Place(Grid const& grid, FrameworkElement const& element, int row = 0, int column = 0)
        {
            Grid::SetRow(element, row);
            Grid::SetColumn(element, column);
            grid.Children().Append(element);
        }

        void AddChoices(ComboBox const& box, wchar_t const* label, std::initializer_list<hstring> choices, int selected)
        {
            Accessible(box, label);
            for (auto const& choice : choices) box.Items().Append(box_value(choice));
            box.SelectedIndex(selected);
            box.HorizontalAlignment(HorizontalAlignment::Stretch);
        }

        void NumberOptions(NumberBox const& number, wchar_t const* label, double minimum, double maximum,
            int value, int step = 1)
        {
            Accessible(number, label);
            number.Minimum(minimum);
            number.Maximum(maximum);
            number.Value(value);
            number.SmallChange(step);
            number.SpinButtonPlacementMode(NumberBoxSpinButtonPlacementMode::Inline);
        }

        int Number(NumberBox const& box, int fallback)
        {
            auto value = box.Value();
            return std::isfinite(value) ? static_cast<int>(std::lround(value)) : fallback;
        }

        void Setting(StackPanel const& group, wchar_t const* name, FrameworkElement const& field)
        {
            auto label = Label(Localize(name), 13);
            Automation::AutomationProperties::SetLabeledBy(field, label);
            StackPanel stack;
            stack.Spacing(5);
            stack.Children().Append(label);
            stack.Children().Append(field);
            group.Children().Append(stack);
        }

        void SettingRow(StackPanel const& group, wchar_t const* name, FrameworkElement const& field)
        {
            Grid row;
            row.ColumnSpacing(8);
            ColumnWidth(row, GridUnitType::Star);
            ColumnWidth(row, GridUnitType::Pixel, 132);
            auto label = Label(Localize(name), 13);
            label.TextWrapping(TextWrapping::Wrap);
            Automation::AutomationProperties::SetLabeledBy(field, label);
            Place(row, label);
            Place(row, field, 0, 1);
            group.Children().Append(row);
        }

        StackPanel Section(StackPanel const& settings, wchar_t const* name)
        {
            auto label = Label(Localize(name));
            label.FontWeight(Windows::UI::Text::FontWeight{600});
            StackPanel group;
            group.Spacing(10);
            group.Children().Append(label);
            settings.Children().Append(group);
            return group;
        }

        hstring Stem(std::wstring const& name)
        {
            return hstring(std::filesystem::path(name).stem().native());
        }
    }

    std::shared_ptr<PrintView> PrintView::Create(HWND window, std::shared_ptr<EditorPrintSource const> source,
        TextLayoutOptions typography, RefreshSource refresh)
    {
        auto view = std::shared_ptr<PrintView>(new PrintView(window, std::move(source), typography, std::move(refresh)));
        view->Build();
        view->Connect();
        return view;
    }

    PrintView::PrintView(HWND window, std::shared_ptr<EditorPrintSource const> source,
        TextLayoutOptions typography, RefreshSource refresh)
        : window_(window), source_(std::move(source)), refresh_(std::move(refresh))
    {
        settings_.text = typography;
        settings_.title = Stem(source_->name);
    }

    void PrintView::Build()
    {
        root_.CornerRadius({9, 9, 9, 9});
        RowHeight(root_, GridUnitType::Auto);
        RowHeight(root_, GridUnitType::Star);
        RowHeight(root_, GridUnitType::Auto);
        Grid header;
        header.Padding({16, 8, 12, 8});
        header.ColumnSpacing(8);
        ColumnWidth(header, GridUnitType::Star);
        ColumnWidth(header, GridUnitType::Auto);
        ColumnWidth(header, GridUnitType::Auto);
        documentName_ = Label(hstring(source_->name));
        documentName_.TextTrimming(TextTrimming::CharacterEllipsis);
        documentName_.FontWeight(Windows::UI::Text::FontWeight{600});
        auto icon = MakeWorkspaceIcon(WorkspaceIcon::Refresh);
        refreshButton_.Content(icon);
        Accessible(refreshButton_, L"PrintRefresh");
        ToolTipService::SetToolTip(refreshButton_, box_value(Localize(L"PrintRefresh")));
        optionsButton_.Content(box_value(Localize(L"Settings")));
        Place(header, documentName_);
        Place(header, refreshButton_, 0, 1);
        Place(header, optionsButton_, 0, 2);
        Place(root_, header);

        ColumnWidth(body_, GridUnitType::Star);
        ColumnWidth(body_, GridUnitType::Pixel, 300);
        Place(root_, body_, 1);
        RowHeight(previewPanel_, GridUnitType::Star);
        RowHeight(previewPanel_, GridUnitType::Auto);
        Place(body_, previewPanel_);
        scroller_.HorizontalScrollBarVisibility(ScrollBarVisibility::Auto);
        scroller_.HorizontalScrollMode(ScrollMode::Auto);
        scroller_.VerticalScrollBarVisibility(ScrollBarVisibility::Auto);
        scroller_.VerticalScrollMode(ScrollMode::Auto);
        scroller_.ZoomMode(ZoomMode::Disabled);
        scroller_.Content(pages_);
        Accessible(scroller_, L"PrintPreview");
        Place(previewPanel_, scroller_);
        navigation_ = Row(8);
        navigation_.Margin({12, 7, 12, 7});
        navigation_.HorizontalAlignment(HorizontalAlignment::Center);
        pageNumber_.Width(54);
        pageNumber_.Text(L"1");
        pageNumber_.TextAlignment(TextAlignment::Center);
        Accessible(pageNumber_, L"PrintPageJump");
        pageCount_ = Label(L"", 13);
        AddChoices(zoom_, L"PrintZoom", {Localize(L"PrintFitWidth"), Localize(L"PrintFitPage"),
            L"75%", L"100%", L"125%", L"150%", L"200%"}, 1);
        AddChoices(arrangement_, L"PrintArrangement", {Localize(L"PrintAutoColumns"),
            Localize(L"PrintOneColumn"), Localize(L"PrintTwoColumns"), Localize(L"PrintThreeColumns")}, 0);
        auto pageControls = Row(7), viewControls = Row(7);
        pageControls.HorizontalAlignment(HorizontalAlignment::Center);
        viewControls.HorizontalAlignment(HorizontalAlignment::Center);
        pageControls.Children().Append(pageNumber_);
        pageControls.Children().Append(pageCount_);
        viewControls.Children().Append(zoom_);
        viewControls.Children().Append(arrangement_);
        navigation_.Children().Append(pageControls);
        navigation_.Children().Append(viewControls);
        Place(previewPanel_, navigation_, 1);

        StackPanel fields;
        fields.Margin({16, 13, 16, 22});
        fields.Spacing(22);
        auto layout = Section(fields, L"PrintLayout");
        AddChoices(paper_, L"PrintPaper", {L"A4", L"Letter", L"A5"}, 0);
        AddChoices(orientation_, L"PrintOrientation", {Localize(L"PrintPortrait"), Localize(L"PrintLandscape")}, 0);
        NumberOptions(margin_, L"PrintMargin", 10, 35, settings_.marginMm);
        AddChoices(paragraphs_, L"PrintParagraphLayout",
            {Localize(L"PrintParagraphStandard"), Localize(L"PrintParagraphOptimal")}, 0);
        SettingRow(layout, L"PrintPaper", paper_);
        SettingRow(layout, L"PrintOrientation", orientation_);
        SettingRow(layout, L"PrintMargin", margin_);
        auto addTypography = [&](wchar_t const* label, NumberBox const& number, int TextLayoutOptions::* field) {
            auto const& range = *std::ranges::find(textLayoutRanges, field, &TextLayoutRange::value);
            NumberOptions(number, label, range.minimum, range.maximum, settings_.text.*field, textLayoutStep);
            SettingRow(layout, label, number);
        };
        addTypography(L"PrintFont", font_, &TextLayoutOptions::font);
        addTypography(L"PrintLineSpacing", lineSpacing_, &TextLayoutOptions::lineSpacing);
        addTypography(L"PrintParagraphSpacing", paragraphSpacing_, &TextLayoutOptions::paragraphSpacing);
        addTypography(L"PrintMathSpacing", mathSpacing_, &TextLayoutOptions::mathSpacing);
        SettingRow(layout, L"PrintParagraphLayout", paragraphs_);
        auto pages = Section(fields, L"PrintPageNumbers");
        AddChoices(numbering_, L"PrintNumberPosition", {Localize(L"PrintNoNumbers"), Localize(L"PrintLeft"),
            Localize(L"PrintCenter"), Localize(L"PrintRight")}, 0);
        NumberOptions(startNumber_, L"PrintFirstNumber", 1, 99999, settings_.firstNumber);
        SettingRow(pages, L"PrintNumberPosition", numbering_);
        SettingRow(pages, L"PrintFirstNumber", startNumber_);
        auto cover = Section(fields, L"PrintCover");
        cover_.OnContent(box_value(L""));
        cover_.OffContent(box_value(L""));
        cover_.MinWidth(0);
        SettingRow(cover, L"PrintIncludeCover", cover_);
        coverFields_.Spacing(10);
        title_.Text(hstring(settings_.title));
        Setting(coverFields_, L"PrintCoverTitle", title_);
        Setting(coverFields_, L"PrintCoverSubtitle", subtitle_);
        Setting(coverFields_, L"PrintCoverAuthor", author_);
        cover.Children().Append(coverFields_);
        options_.Content(fields);
        options_.VerticalScrollBarVisibility(ScrollBarVisibility::Auto);
        options_.HorizontalScrollMode(ScrollMode::Disabled);
        Place(body_, options_, 0, 1);

        Grid footer;
        footer.ColumnSpacing(8);
        footer.Padding({12, 7, 12, 8});
        ColumnWidth(footer, GridUnitType::Star);
        ColumnWidth(footer, GridUnitType::Auto);
        ColumnWidth(footer, GridUnitType::Auto);
        status_ = Label(Localize(L"PrintPreparing"), 13);
        status_.TextTrimming(TextTrimming::CharacterEllipsis);
        save_.Content(box_value(Localize(L"PrintSave")));
        auto style = Application::Current().Resources().TryLookup(box_value(L"SettingsPrimaryButtonStyle"));
        if (auto primary = style.try_as<Style>()) save_.Style(primary);
        cancel_.Content(box_value(Localize(L"Cancel")));
        retry_.Content(box_value(Localize(L"PrintRetry")));
        Place(footer, status_);
        Place(footer, retry_, 0, 1);
        Place(footer, cancel_, 0, 1);
        Place(footer, save_, 0, 2);
        Place(root_, footer, 2);
        UpdateActions();
        UpdateColors();
    }

    void PrintView::Connect()
    {
        auto weak = weak_from_this();
        auto queue = root_.DispatcherQueue();
        worker_ = std::make_unique<EditorPrintWorker>([weak, queue](auto id, PrintWorkResult result) {
            queue.TryEnqueue([weak, id, result = std::move(result)]() mutable {
                if (auto view = weak.lock()) view->ShowResult(id, std::move(result));
            });
        });
        timer_ = queue.CreateTimer();
        timer_.IsRepeating(false);
        timer_.Interval(std::chrono::milliseconds(100));
        timer_.Tick([weak](auto const&, auto const&) { if (auto self = weak.lock()) self->RequestVisiblePage(); });
        root_.Loaded([weak](auto const&, auto const&) { if (auto self = weak.lock()) self->Resize(); });
        root_.SizeChanged([weak](auto const&, auto const&) { if (auto self = weak.lock()) self->Resize(); });
        root_.ActualThemeChanged([weak](auto const&, auto const&) { if (auto self = weak.lock()) self->UpdateColors(); });
        scroller_.SizeChanged([weak](auto const&, auto const&) { if (auto self = weak.lock()) self->Resize(); });
        scroller_.ViewChanged([weak](auto const&, auto const&) { if (auto self = weak.lock()) self->UpdateViewport(); });
        zoom_.SelectionChanged([weak](auto const&, auto const&) { if (auto self = weak.lock()) self->Resize(); });
        arrangement_.SelectionChanged([weak](auto const&, auto const&) { if (auto self = weak.lock()) self->Resize(); });
        pageNumber_.KeyDown([weak](auto const&, Input::KeyRoutedEventArgs const& args) {
            if (args.Key() != Windows::System::VirtualKey::Enter) return;
            if (auto self = weak.lock())
            {
                auto text = to_string(self->pageNumber_.Text());
                std::size_t page{};
                auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), page);
                if (end == text.data() + text.size() && error == std::errc{} && page > 0) self->JumpTo(page - 1);
                self->pageNumber_.Text(to_hstring(self->currentPage_ + 1));
                self->scroller_.Focus(FocusState::Programmatic);
                args.Handled(true);
            }
        });
        auto change = [weak](auto const&, auto const&) { if (auto self = weak.lock()) self->UpdateSettings(); };
        for (auto const& combo : {paper_, orientation_, paragraphs_, numbering_}) combo.SelectionChanged(change);
        for (auto const& number : {margin_, font_, lineSpacing_, paragraphSpacing_, mathSpacing_, startNumber_})
            number.ValueChanged(change);
        for (auto const& field : {title_, subtitle_, author_}) field.TextChanged(change);
        cover_.Toggled(change);
        optionsButton_.Click([weak](auto const&, auto const&) {
            if (auto self = weak.lock()) { self->showOptions_ = !self->showOptions_; self->Resize(); }
        });
        refreshButton_.Click([weak](auto const&, auto const&) {
            if (auto self = weak.lock(); self && self->refresh_)
                if (auto source = self->refresh_()) self->UpdateSource(std::move(source));
        });
        save_.Click([weak](auto const&, auto const&) { if (auto self = weak.lock()) self->Save(); });
        cancel_.Click([weak](auto const&, auto const&) { if (auto self = weak.lock()) self->worker_->Cancel(); });
        retry_.Click([weak](auto const&, auto const&) {
            if (auto self = weak.lock()) { self->previewFailed_ = false; self->QueuePreview(); self->UpdateActions(); }
        });
    }

    void PrintView::Rehost(HWND window, RefreshSource refresh)
    {
        window_ = window;
        refresh_ = std::move(refresh);
    }

    void PrintView::EnableRefresh(bool enabled)
    {
        if (refreshAvailable_ == enabled) return;
        refreshAvailable_ = enabled;
        UpdateActions();
    }

    void PrintView::UpdateSource(std::shared_ptr<EditorPrintSource const> source)
    {
        if (picking_ || saving_ || (source_->revision == source->revision && source_->name == source->name
            && source_->baseDirectory == source->baseDirectory && source_->media == source->media)) return;
        source_ = std::move(source);
        documentName_.Text(hstring(source_->name));
        InvalidatePreview();
    }

    void PrintView::UpdateColors()
    {
        auto dark = root_.ActualTheme() == ElementTheme::Dark;
        scroller_.Background(SolidColorBrush(dark ? Windows::UI::Color{255, 27, 29, 34}
            : Windows::UI::Color{255, 227, 232, 239}));
    }

    void PrintView::Resize()
    {
        if (layingOut_ || !root_.IsLoaded()) return;
        layingOut_ = true;
        narrow_ = root_.ActualWidth() < 650;
        auto show = !narrow_ || showOptions_;
        body_.ColumnDefinitions().GetAt(0).Width({show && narrow_ ? 0. : 1., show && narrow_ ? GridUnitType::Pixel : GridUnitType::Star});
        body_.ColumnDefinitions().GetAt(1).Width({narrow_ ? (show ? 1. : 0.) : 300., narrow_ && show ? GridUnitType::Star : GridUnitType::Pixel});
        previewPanel_.Visibility(narrow_ && show ? Visibility::Collapsed : Visibility::Visible);
        options_.Visibility(show ? Visibility::Visible : Visibility::Collapsed);
        optionsButton_.Visibility(narrow_ ? Visibility::Visible : Visibility::Collapsed);
        optionsButton_.Content(box_value(Localize(showOptions_ ? L"PrintPreview" : L"Settings")));
        auto previousHeight = pageHeight_;
        auto previousWidth = pageWidth_;
        auto previousColumns = columns_;
        auto anchor = currentPage_;
        auto paper = PrintPaperDips(settings_);
        if (previewPanel_.Visibility() == Visibility::Visible)
        {
            auto panelWidth = root_.ActualWidth() - (narrow_ ? 0 : 300);
            navigation_.Orientation(panelWidth < 375 ? Orientation::Vertical : Orientation::Horizontal);
            auto width = (std::max)(1., panelWidth - 2 * paperGap - 6);
            auto height = (std::max)(1., scroller_.ActualHeight() - 2 * paperGap);
            auto fixedColumns = (std::max)(0, arrangement_.SelectedIndex());
            auto fitWidth = fixedColumns > 1 ? (width - (fixedColumns - 1) * paperGap) / fixedColumns : width;
            auto zoom = zoomSteps.at(static_cast<std::size_t>((std::max)(0, zoom_.SelectedIndex())));
            if (zoom <= 0)
            {
                zoom = (std::max)(1., fitWidth) / paper.width;
                if (zoom_.SelectedIndex() == 1) zoom = (std::min)(zoom, height / paper.height);
            }
            pageWidth_ = (std::max)(1., paper.width * zoom);
            pageHeight_ = (std::max)(1., paper.height * zoom);
            columns_ = fixedColumns ? static_cast<std::size_t>(fixedColumns)
                : (std::max)(std::size_t{1}, static_cast<std::size_t>((width + paperGap) / (pageWidth_ + paperGap)));
            auto scale = root_.XamlRoot() ? root_.XamlRoot().RasterizationScale() : 1.;
            dpi_ = static_cast<float>(std::clamp(std::ceil(zoom * 96 * scale / 24) * 24, 48., 216.));
        }
        layingOut_ = false;
        if (previousHeight > 0 && (std::abs(previousHeight - pageHeight_) > .5 || previousColumns != columns_))
        {
            auto oldStride = previousHeight + paperGap;
            auto fraction = std::fmod(scroller_.VerticalOffset(), oldStride) / oldStride;
            auto widthChanged = std::abs(previousWidth - pageWidth_) > .5;
            auto horizontal = widthChanged ? 0. : scroller_.HorizontalOffset();
            auto rows = (estimate_ - 1) / columns_ + 1;
            pages_.Height(paperGap + rows * (pageHeight_ + paperGap));
            scroller_.ChangeView(horizontal, (anchor / columns_ + fraction) * (pageHeight_ + paperGap), nullptr, true);
        }
        UpdateViewport();
    }

    void PrintView::UpdateSettings()
    {
        auto value = settings_;
        value.paper = static_cast<PrintPaper>((std::max)(0, paper_.SelectedIndex()));
        value.landscape = orientation_.SelectedIndex() == 1;
        value.marginMm = Number(margin_, value.marginMm);
        value.text.font = Number(font_, value.text.font);
        value.text.lineSpacing = Number(lineSpacing_, value.text.lineSpacing);
        value.text.paragraphSpacing = Number(paragraphSpacing_, value.text.paragraphSpacing);
        value.text.mathSpacing = Number(mathSpacing_, value.text.mathSpacing);
        value.paragraphs = paragraphs_.SelectedIndex() == 1
            ? folia::ParagraphLayout::Optimal : folia::ParagraphLayout::Standard;
        value.pageNumbers = static_cast<PrintPageNumbers>((std::max)(0, numbering_.SelectedIndex()));
        value.firstNumber = Number(startNumber_, value.firstNumber);
        value.cover = cover_.IsOn();
        value.title = title_.Text().c_str();
        value.subtitle = subtitle_.Text().c_str();
        value.author = author_.Text().c_str();
        if (value == settings_) return;
        auto coverEnabled = value.cover && !settings_.cover;
        settings_ = std::move(value);
        InvalidatePreview();
        UpdateActions();
        if (coverEnabled)
        {
            JumpTo(0);
            coverFields_.StartBringIntoView();
        }
    }

    void PrintView::InvalidatePreview()
    {
        ++ticket_;
        worker_->Cancel();
        requestedPage_.reset();
        previewFailed_ = false;
        count_.reset();
        for (auto& [_, tile] : tiles_) { tile.image.Source(nullptr); tile.dpi = 0; }
        status_.Text(Localize(L"PrintPreparing"));
        Resize();
    }

    void PrintView::UpdateViewport()
    {
        if (layingOut_ || pageHeight_ <= 0 || previewPanel_.Visibility() != Visibility::Visible) return;
        auto columns = (std::min)(columns_, estimate_);
        auto width = (std::max)(scroller_.ViewportWidth(), columns * (pageWidth_ + paperGap) + paperGap);
        auto stride = pageHeight_ + paperGap;
        auto position = scroller_.VerticalOffset();
        auto viewport = scroller_.ViewportHeight();
        auto rowCount = (estimate_ - 1) / columns_ + 1;
        auto rowAt = [&](double y) { return (std::min)(rowCount - 1, static_cast<std::size_t>((std::max)(0., y - paperGap) / stride)); };
        auto firstRow = rowAt(position);
        auto lastRow = rowAt(position + viewport);
        auto activeRow = rowAt(position + (std::min)(viewport, pageHeight_) * .5);
        firstVisible_ = firstRow * columns_;
        lastVisible_ = (std::min)(estimate_ - 1, (lastRow + 1) * columns_ - 1);
        if (currentPage_ >= estimate_ || currentPage_ / columns_ != activeRow) currentPage_ = activeRow * columns_;
        auto first = firstRow ? (firstRow - 1) * columns_ : 0;
        auto last = (std::min)(estimate_ - 1, (lastRow + 2) * columns_ - 1);
        pages_.Width(width);
        pages_.Height(paperGap + rowCount * stride);
        for (auto it = tiles_.begin(); it != tiles_.end();)
        {
            if (it->first >= first && it->first <= last) { ++it; continue; }
            std::uint32_t index{};
            if (pages_.Children().IndexOf(it->second.paper, index)) pages_.Children().RemoveAt(index);
            it = tiles_.erase(it);
        }
        for (auto index = first; index <= last; ++index)
        {
            auto [it, inserted] = tiles_.try_emplace(index);
            auto& tile = it->second;
            if (inserted)
            {
                tile.paper.Background(SolidColorBrush(Windows::UI::Color{255, 255, 255, 255}));
                tile.paper.BorderBrush(SolidColorBrush(Windows::UI::Color{255, 198, 204, 211}));
                tile.paper.BorderThickness({1, 1, 1, 1});
                tile.paper.IsHitTestVisible(false);
                tile.image.Stretch(Stretch::Fill);
                tile.paper.Child(tile.image);
                pages_.Children().Append(tile.paper);
            }
            tile.paper.Width(pageWidth_);
            tile.paper.Height(pageHeight_);
            auto row = index / columns_, column = index % columns_;
            auto inRow = (std::min)(columns_, estimate_ - row * columns_);
            auto rowWidth = inRow * (pageWidth_ + paperGap) - paperGap;
            Canvas::SetLeft(tile.paper, (width - rowWidth) * .5 + column * (pageWidth_ + paperGap));
            Canvas::SetTop(tile.paper, paperGap + row * stride);
        }
        if (pageNumber_.FocusState() == FocusState::Unfocused) pageNumber_.Text(to_hstring(currentPage_ + 1));
        pageCount_.Text((count_ ? hstring(L"/ ") : hstring(L"/ ≈")) + to_hstring(estimate_));
        QueuePreview();
    }

    void PrintView::QueuePreview()
    {
        if (picking_ || saving_ || previewFailed_ || requestedPage_ || !root_.IsLoaded()
            || previewPanel_.Visibility() != Visibility::Visible) return;
        if (!timer_.IsRunning()) timer_.Start();
    }

    void PrintView::RequestVisiblePage()
    {
        if (picking_ || saving_ || requestedPage_ || previewFailed_ || !root_.IsLoaded()
            || previewPanel_.Visibility() != Visibility::Visible) return;
        auto request = [&](std::size_t page) {
            auto found = tiles_.find(page);
            if (found == tiles_.end() || found->second.dpi == dpi_) return false;
            requestedPage_ = page;
            worker_->Preview(++ticket_, source_, settings_, page, dpi_);
            return true;
        };
        if (request(currentPage_)) return;
        for (auto index = firstVisible_; index <= lastVisible_; ++index)
            if (request(index)) return;
        for (auto const& [page, _] : tiles_)
            if (request(page)) return;
    }

    void PrintView::ShowResult(std::uint64_t ticket, PrintWorkResult result)
    {
        if (ticket != ticket_) return;
        if (auto page = std::get_if<PrintPreviewPage>(&result))
        {
            auto deliveredDpi = static_cast<float>(page->pixels.width / PrintPaperDips(settings_).width * 96);
            requestedPage_.reset();
            count_ = page->count;
            estimate_ = (std::max)(std::size_t{1}, page->estimatedCount);
            try
            {
                if (auto it = tiles_.find(page->index); it != tiles_.end())
                {
                    auto const& pixels = page->pixels;
                    Imaging::WriteableBitmap bitmap(static_cast<int>(pixels.width), static_cast<int>(pixels.height));
                    auto buffer = bitmap.PixelBuffer();
                    BYTE* data{};
                    check_hresult(buffer.as<::Windows::Storage::Streams::IBufferByteAccess>()->Buffer(&data));
                    std::memcpy(data, pixels.bgra.data(), pixels.bgra.size());
                    bitmap.Invalidate();
                    it->second.image.Source(bitmap);
                    it->second.dpi = std::abs(deliveredDpi - dpi_) < 1 ? dpi_ : deliveredDpi;
                }
                status_.Text(L"");
                UpdateViewport();
            }
            catch (hresult_error const& error)
            {
                previewFailed_ = true;
                status_.Text(LocalizeFormat(L"PrintPreviewFailed", {error.message()}));
            }
        }
        else if (auto progress = std::get_if<PrintExportProgress>(&result))
        {
            status_.Text(LocalizeFormat(L"PrintSavingPage", {to_hstring(progress->savedPages)}));
        }
        else if (auto saved = std::get_if<PrintExportSaved>(&result))
        {
            saving_ = false;
            estimate_ = saved->pageCount;
            count_ = saved->pageCount;
            status_.Text(Localize(L"PrintSaved"));
            UpdateViewport();
            QueuePreview();
        }
        else if (std::holds_alternative<PrintWorkCancelled>(result))
        {
            if (saving_) status_.Text(Localize(L"StatusPdfCancelled"));
            saving_ = false;
            requestedPage_.reset();
            QueuePreview();
        }
        else if (auto failed = std::get_if<PrintWorkFailed>(&result))
        {
            auto key = saving_ ? L"StatusPdfFailed" : L"PrintPreviewFailed";
            previewFailed_ = !saving_;
            saving_ = false;
            requestedPage_.reset();
            status_.Text(LocalizeFormat(key, {failed->message}));
            ToolTipService::SetToolTip(status_, box_value(status_.Text()));
        }
        UpdateActions();
    }

    void PrintView::JumpTo(std::size_t page)
    {
        currentPage_ = (std::min)(page, estimate_ - 1);
        auto row = currentPage_ / columns_;
        auto inRow = (std::min)(columns_, estimate_ - row * columns_);
        auto contentWidth = inRow * (pageWidth_ + paperGap) - paperGap;
        auto left = (pages_.Width() - contentWidth) * .5 + (currentPage_ % columns_) * (pageWidth_ + paperGap);
        auto horizontal = (std::max)(0., left - paperGap);
        scroller_.ChangeView(horizontal, row * (pageHeight_ + paperGap), nullptr, true);
    }

    void PrintView::UpdateActions()
    {
        const bool busy = picking_ || saving_;
        for (auto const& control : {paper_.as<Control>(), orientation_.as<Control>(), paragraphs_.as<Control>(), margin_.as<Control>(),
            font_.as<Control>(), lineSpacing_.as<Control>(), paragraphSpacing_.as<Control>(), mathSpacing_.as<Control>(),
            numbering_.as<Control>(), cover_.as<Control>(),
            title_.as<Control>(), subtitle_.as<Control>(), author_.as<Control>()})
            control.IsEnabled(!busy);
        startNumber_.IsEnabled(!busy && settings_.pageNumbers != PrintPageNumbers::None);
        coverFields_.Visibility(settings_.cover ? Visibility::Visible : Visibility::Collapsed);
        refreshButton_.IsEnabled(!busy && refreshAvailable_);
        save_.IsEnabled(!busy && !previewFailed_);
        cancel_.Visibility(saving_ ? Visibility::Visible : Visibility::Collapsed);
        retry_.Visibility(previewFailed_ ? Visibility::Visible : Visibility::Collapsed);
    }

    void PrintView::Save()
    {
        if (picking_ || saving_) return;
        picking_ = true;
        UpdateActions();
        PickDestination(weak_from_this(), window_, Stem(source_->name));
    }

    fire_and_forget PrintView::PickDestination(std::weak_ptr<PrintView> weak, HWND window, hstring name)
    {
        try
        {
            Windows::Storage::Pickers::FileSavePicker picker;
            check_hresult(picker.as<IInitializeWithWindow>()->Initialize(window));
            picker.FileTypeChoices().Insert(Localize(L"PdfFileType"), single_threaded_vector<hstring>({L".pdf"}));
            picker.SuggestedFileName(name);
            auto file = co_await picker.PickSaveFileAsync();
            if (auto self = weak.lock())
            {
                self->picking_ = false;
                if (file)
                {
                    self->saving_ = true;
                    self->requestedPage_.reset();
                    self->status_.Text(Localize(L"StatusPreparingPdf"));
                    self->worker_->Export(++self->ticket_, self->source_, self->settings_, std::filesystem::path(file.Path().c_str()));
                }
                else self->QueuePreview();
                self->UpdateActions();
            }
        }
        catch (hresult_error const& error)
        {
            if (auto self = weak.lock())
            {
                self->picking_ = false;
                self->saving_ = false;
                self->status_.Text(LocalizeFormat(L"StatusPdfFailed", {error.message()}));
                self->UpdateActions();
            }
        }
    }
}
