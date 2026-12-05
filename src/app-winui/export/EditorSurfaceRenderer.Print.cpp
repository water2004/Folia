#include "pch.h"

import std;
import folia.core.layout_plan;

#include "editor/rendering/EditorSurfaceRenderer.h"
#include "editor/rendering/layout/EditorPreparedDocument.h"

namespace winrt::Folia
{
    namespace
    {
        bool ImagesReady(EditorPreparedDocument::Block const& block)
        {
            auto ready = [](auto const& images) {
                return std::ranges::all_of(images, [](auto const& image) { return image.Loaded(); });
            };
            auto const& visuals = block.Visuals();
            return ready(visuals.images) && (!visuals.table
                || std::ranges::all_of(visuals.table->imageDraws, ready));
        }

        void DrawPageText(EditorRenderResources& resources, EditorFontStyle const& font,
            std::wstring_view text, D2D1_RECT_F region, float size, DWRITE_TEXT_ALIGNMENT alignment)
        {
            if (text.empty()) return;
            ::Microsoft::WRL::ComPtr<IDWriteTextFormat> format;
            check_hresult(resources.dwriteFactory->CreateTextFormat(font.family.c_str(), nullptr,
                font.weight, font.style, DWRITE_FONT_STRETCH_NORMAL, size, L"", format.GetAddressOf()));
            check_hresult(format->SetTextAlignment(alignment));
            resources.d2dContext->DrawTextW(text.data(), static_cast<UINT32>(text.size()), format.Get(),
                region, resources.textBrush.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }

        void DrawCover(EditorRenderResources& resources, EditorStyleSheet const& sheet,
            EditorPrintSettings const& settings, PrintPaperSize paper, float margin)
        {
            struct Part
            {
                std::wstring_view text;
                EditorFontStyle const& font;
                ID2D1Brush* brush;
                float fontSize;
                float gap;
            };
            auto const parts = std::array{
                Part{settings.title, *sheet.HeadingFont(1), resources.textBrush.Get(), 42, 0},
                Part{settings.subtitle, sheet.body, resources.mutedBrush.Get(), 20, 15},
                Part{settings.author, sheet.body, resources.textBrush.Get(), 15, 27},
            };
            struct Line
            {
                ::Microsoft::WRL::ComPtr<IDWriteTextLayout> layout;
                ID2D1Brush* brush;
                float top;
            };
            auto height = paper.height - 2 * margin;
            auto width = (paper.width - 2 * margin) * .86f;
            auto left = (paper.width - width) * .5f;
            auto scale = std::clamp(width / 560.f, .72f, 1.f);
            std::vector<Line> lines;
            float occupied = 0;
            auto measure = [&] {
                lines.clear();
                occupied = 0;
                for (auto const& part : parts)
                {
                    if (part.text.empty()) continue;
                    ::Microsoft::WRL::ComPtr<IDWriteTextFormat> format;
                    check_hresult(resources.dwriteFactory->CreateTextFormat(part.font.family.c_str(), nullptr,
                        part.font.weight, part.font.style, DWRITE_FONT_STRETCH_NORMAL, part.fontSize * scale, L"",
                        format.GetAddressOf()));
                    check_hresult(format->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER));
                    ::Microsoft::WRL::ComPtr<IDWriteTextLayout> layout;
                    check_hresult(resources.dwriteFactory->CreateTextLayout(part.text.data(),
                        static_cast<UINT32>(part.text.size()), format.Get(), width, height, layout.GetAddressOf()));
                    DWRITE_TEXT_METRICS metrics{};
                    check_hresult(layout->GetMetrics(&metrics));
                    if (!lines.empty()) occupied += part.gap * scale;
                    lines.push_back({std::move(layout), part.brush, occupied});
                    occupied += metrics.height;
                }
            };
            measure();
            if (occupied > height)
            {
                scale *= height / occupied * .95f;
                measure();
            }
            auto top = margin + std::clamp(height * .42f - occupied * .5f, 0.0f, (std::max)(0.0f, height - occupied));
            for (auto const& line : lines)
                resources.d2dContext->DrawTextLayout({left, top + line.top}, line.layout.Get(), line.brush);
        }
    }

    struct EditorSurfaceRenderer::PrintLayout
    {
        struct Heading
        {
            std::size_t block;
            folia::TextPosition position;
            std::uint32_t level;
            std::string title;
        };

        explicit PrintLayout(EditorPrintSettings value)
            : settings(std::move(value)), paper(PrintPaperDips(settings)),
              margin(std::clamp(settings.marginMm, 10, 35) * printDipPerMillimeter) {}

        EditorPrintSettings settings;
        PrintPaperSize paper;
        float margin;
        std::vector<folia::PrintBlockExtent> extents;
        std::vector<folia::PrintPageSlice> pages;
        std::optional<std::vector<Heading>> headings;
        std::size_t nextBlock = 0;
        std::size_t estimate = 1;
        float nextTop = 0;
        bool complete = false;
    };

    void EditorSurfaceRenderer::InitializeForPrint(EditorPrintSettings settings)
    {
        if (resources.Ready()) throw std::logic_error("Print renderer already initialized");
        printLayout = std::make_shared<PrintLayout>(std::move(settings));
        auto const& layout = *printLayout;
        SetTextLayout(layout.settings.text);
        SetParagraphLayout(layout.settings.paragraphs);
        styleSheet.horizontalPadding = 0;
        styleSheet.verticalPadding = 0;
        styleSheet.canvasColor = D2D1::ColorF(D2D1::ColorF::White);
        printMode = true;
        resources.InitializeOffscreen(styleSheet, layout.paper.width - 2 * layout.margin,
            layout.paper.height - 2 * layout.margin - (layout.settings.pageNumbers == PrintPageNumbers::None ? 0 : 14));
        resources.EnsureFrameResources(styleSheet);
        renderCache.Attach(nullptr, {});
        renderCache.images.EnablePrintSources();
    }

    std::size_t EditorSurfaceRenderer::PreparedPrintPages() const noexcept
    {
        return printLayout->pages.size() + (printLayout->settings.cover ? 1 : 0);
    }

    bool EditorSurfaceRenderer::HasMorePrintPages() const noexcept
    {
        return !printLayout->complete;
    }

    std::size_t EditorSurfaceRenderer::EstimatedPrintPages() const noexcept
    {
        auto minimum = PreparedPrintPages() + (HasMorePrintPages() ? 1 : 0);
        return HasMorePrintPages() ? (std::max)(minimum, printLayout->estimate) : minimum;
    }

    bool EditorSurfaceRenderer::PreparePrintPage(detail::EditorRenderFrame const& frame, std::size_t index)
    {
        if (layoutPreparationStop.stop_requested()) throw hresult_canceled();
        auto& layout = *printLayout;
        if (index < PreparedPrintPages() || layout.complete) return true;

        DrawDocument(frame, layout.nextTop, true);
        auto& document = *preparedDocument;
        auto const& geometry = document.geometry;
        if (layout.extents.size() != geometry.Size())
        {
            layout.extents.resize(geometry.Size());
            for (std::size_t i = geometry.Size(); i > 0;)
            {
                --i;
                auto placement = geometry.At(i);
                auto following = frame.renderModel.blocks[i].fragment_continues && i + 1 < geometry.Size()
                    ? layout.extents[i + 1].following_fragments + 1 : 0;
                layout.extents[i] = {placement.top, placement.bottom, following};
            }
            bool keepWithNext = false;
            for (std::size_t i = 0; i < layout.extents.size(); ++i)
            {
                auto const& block = frame.renderModel.blocks[i];
                keepWithNext = block.text_heading_level != 0
                    || (keepWithNext && block.kind == folia::RenderBlockKind::Blank);
                layout.extents[i].keep_with_next = keepWithNext;
            }
            layout.estimate = folia::plan_print_pages(layout.extents, 0, document.totalHeight,
                resources.surfaceHeightDip).size() + (layout.settings.cover ? 1 : 0);
        }

        auto synchronize = [&](std::size_t i) {
            auto placement = geometry.At(i);
            layout.extents[i].top = placement.top;
            layout.extents[i].bottom = placement.bottom;
        };
        auto boundary = layout.nextTop + resources.surfaceHeightDip;
        auto first = geometry.FirstIntersecting(layout.nextTop);
        auto end = first;
        bool ready = true;
        bool waitingForMath = false;
        auto imagesPending = renderCache.images.HasPendingImages();
        for (; end < geometry.Size() && geometry.At(end).top < boundary; ++end)
        {
            synchronize(end);
            synchronize(end + layout.extents[end].following_fragments);
            auto& block = document.blocks[end];
            if (!block.valid) { ready = false; continue; }
            if (!(block.pendingImage || block.pendingMermaid || block.pendingMath
                || (imagesPending && block.containsImage && !ImagesReady(block)))) continue;
            waitingForMath = waitingForMath || block.pendingMath;
            block.ReleaseVisualContent();
            document.embeddedBlocks.erase(end);
            document.layoutBlocks.erase(end);
            ready = false;
        }
        if (end < geometry.Size())
        {
            synchronize(end);
            synchronize(end + layout.extents[end].following_fragments);
        }
        if (waitingForMath) mathJax.WaitForIdle(layoutPreparationStop);
        if (!ready) return false;

        auto remaining = std::span<folia::PrintBlockExtent const>{layout.extents}.subspan(layout.nextBlock);
        auto step = folia::plan_next_print_page(remaining, layout.nextTop, document.totalHeight,
            resources.surfaceHeightDip);
        // A block that already spans pages may begin in the room left after
        // preceding complete blocks. Cut at a measured line or table row.
        if (step.has_more && end > first)
        {
            auto i = end - 1;
            auto placement = geometry.At(i);
            auto const& visual = document.blocks[i].Visuals();
            auto oversizedCut = std::abs(step.slice.source_bottom - boundary) < .02f;
            auto roomForTallBlock = placement.bottom - placement.top > resources.surfaceHeightDip
                && placement.top >= step.slice.source_bottom && placement.top < boundary;
            if ((oversizedCut || roomForTallBlock) && placement.bottom > boundary)
            {
                auto begin = (std::max)(layout.nextTop, placement.top);
                float cut = begin;
                auto offer = [&](float y) { if (y <= boundary) cut = (std::max)(cut, y); };
                if (visual.table)
                {
                    auto const& table = visual.table->visual;
                    auto row = table.rowBoundaries.Interval(boundary - placement.top);
                    offer(placement.top + table.rowBoundaries[row]);
                }
                else if (visual.layoutLines)
                {
                    for (auto const& line : *visual.layoutLines)
                        offer(placement.top + visual.textTop + line.rect.bottom);
                }
                if (cut > begin + .02f)
                {
                    step.slice.source_bottom = cut;
                    step.next_source_top = cut;
                }
            }
        }
        layout.pages.push_back(step.slice);
        layout.nextBlock += step.consumed_blocks;
        layout.nextTop = step.next_source_top;
        layout.complete = !step.has_more;
        return index < PreparedPrintPages() || layout.complete;
    }

    folia::platform::PrintPage EditorSurfaceRenderer::RecordPrintPage(
        detail::EditorRenderFrame const& frame, std::size_t index)
    {
        if (layoutPreparationStop.stop_requested()) throw hresult_canceled();
        auto& layout = *printLayout;
        auto const& settings = layout.settings;
        auto const margin = layout.margin;
        auto const size = layout.paper;
        const bool cover = settings.cover && index == 0;
        auto const bodyIndex = index - (settings.cover && !cover ? 1 : 0);
        auto const slice = cover ? folia::PrintPageSlice{} : layout.pages.at(bodyIndex);
        auto& context = PrintDeviceContext();
        folia::platform::PrintPage page{D2D1::SizeF(size.width, size.height)};
        check_hresult(context.CreateCommandList(page.commands.GetAddressOf()));
        context.SetTarget(page.commands.Get());
        context.SetTransform(D2D1::Matrix3x2F::Identity());
        context.BeginDraw();
        bool clipped = false;
        auto finish = [&] {
            if (clipped) context.PopAxisAlignedClip();
            auto status = context.EndDraw();
            context.SetTarget(nullptr);
            return status;
        };
        try
        {
            context.Clear(styleSheet.canvasColor);
            if (cover)
                DrawCover(resources, styleSheet, settings, size, margin);
            else
            {
                context.SetTransform(D2D1::Matrix3x2F::Translation(margin, margin));
                context.PushAxisAlignedClip(D2D1::RectF(0, 0, resources.surfaceWidthDip,
                    std::clamp(slice.height(), 1.0f, resources.surfaceHeightDip)), D2D1_ANTIALIAS_MODE_ALIASED);
                clipped = true;
                DrawDocument(frame, slice.source_top);
                auto captureLinks = [&](auto const& items) {
                    for (auto const& item : items)
                    {
                        if (item.kind != folia::InlineRenderItem::Kind::Link) continue;
                        auto const& target = item.special().semantic().href;
                        if (target.empty()) continue;
                        for (auto rect : interactionMap.TextRangeBounds(item.source_span))
                        {
                            rect.left = (std::max)(0.0f, rect.left);
                            rect.top = (std::max)(0.0f, rect.top);
                            rect.right = (std::min)(resources.surfaceWidthDip, rect.right);
                            rect.bottom = (std::min)(slice.height(), rect.bottom);
                            if (rect.right > rect.left && rect.bottom > rect.top)
                                page.links.push_back({D2D1::RectF(rect.left + margin, rect.top + margin,
                                    rect.right + margin, rect.bottom + margin), target});
                        }
                    }
                };
                auto captureBitmaps = [&](auto const& images) {
                    for (auto const& draw : images)
                    {
                        if (!draw.image || !draw.image->printSource) continue;
                        auto const& image = *draw.image;
                        if (std::ranges::none_of(page.bitmaps, [&](auto const& existing) {
                            return existing.bitmap.Get() == image.bitmap.Get();
                        }))
                            page.bitmaps.push_back({image.bitmap, image.printSource});
                    }
                };
                auto const& geometry = preparedDocument->geometry;
                auto first = geometry.FirstIntersecting(slice.source_top);
                auto end = first;
                for (; end < geometry.Size(); ++end)
                {
                    if (geometry.At(end).top >= slice.source_bottom) break;
                    auto const& block = frame.renderModel.blocks[end];
                    captureLinks(block.inline_items);
                    if (block.kind == folia::RenderBlockKind::Table)
                        for (auto const& cell : block.special().table_cells) captureLinks(cell);
                    auto const& visuals = preparedDocument->blocks[end].Visuals();
                    captureBitmaps(visuals.images);
                    if (visuals.table)
                        for (auto const& images : visuals.table->imageDraws) captureBitmaps(images);
                }
                if (!layout.headings)
                {
                    auto& headings = layout.headings.emplace();
                    for (auto const* item : frame.renderModel.outline.flat_items())
                        if (auto block = preparedDocument->FindOwnerBlock(item->position.container_id);
                            block && !item->title_plain_text.empty())
                            headings.push_back({*block, item->position, item->level, item->title_plain_text});
                    std::ranges::stable_sort(headings, {}, &PrintLayout::Heading::block);
                }
                auto const& headings = *layout.headings;
                for (auto heading = std::ranges::lower_bound(headings, first, {}, &PrintLayout::Heading::block);
                    heading != headings.end() && heading->block < end; ++heading)
                {
                    if (auto bounds = CaretBounds(heading->position);
                        bounds && bounds->top >= 0 && bounds->top < slice.height())
                        page.bookmarks.push_back({heading->title, heading->level, margin + bounds->top});
                }
                context.PopAxisAlignedClip();
                clipped = false;
                context.SetTransform(D2D1::Matrix3x2F::Identity());
                if (settings.pageNumbers != PrintPageNumbers::None)
                {
                    auto alignment = DWRITE_TEXT_ALIGNMENT_CENTER;
                    if (settings.pageNumbers == PrintPageNumbers::Left) alignment = DWRITE_TEXT_ALIGNMENT_LEADING;
                    if (settings.pageNumbers == PrintPageNumbers::Right) alignment = DWRITE_TEXT_ALIGNMENT_TRAILING;
                    auto bottom = size.height - margin * .42f;
                    DrawPageText(resources, styleSheet.body, std::to_wstring(bodyIndex + settings.firstNumber),
                        D2D1::RectF(margin, bottom - 17, size.width - margin, bottom), 12, alignment);
                }
            }
        }
        catch (...)
        {
            finish();
            throw;
        }
        check_hresult(finish());
        check_hresult(page.commands->Close());
        return page;
    }
}
