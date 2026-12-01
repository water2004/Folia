#include "pch.h"

import folia.core.render_model;
import folia.core.theme;
import folia.core.types;
import folia.markdown.utf;
import folia.platform.editor_paragraph_layout;

#include "editor/rendering/layout/EditorContentPreparation.h"
#include "editor/rendering/layout/EditorTextLayoutEngine.h"
#include <dwrite_1.h>
#include <dwrite_3.h>

namespace winrt::Folia
{
    using folia::platform::editor::CodeSpanRanges;

    EditorTextLayoutEngine::EditorTextLayoutEngine(EditorRenderResources& resources, EditorStyleSheet const& styleSheet,
        folia::ParagraphLayout paragraphs, std::stop_token stop)
        : resources(resources), styleSheet(styleSheet), paragraphs(paragraphs), stop(stop)
    {
    }

    ::Microsoft::WRL::ComPtr<IDWriteTextLayout> EditorTextLayoutEngine::Create(std::wstring const& text, IDWriteTextFormat* format, float width) const
    {
        ::Microsoft::WRL::ComPtr<IDWriteTextLayout> layout;
        auto result = resources.dwriteFactory->CreateTextLayout(text.c_str(), static_cast<UINT32>(text.size()), format, width, 100000.0f, layout.GetAddressOf());
        if (FAILED(result)) return {};
        return layout;
    }

    namespace
    {
        void ApplyCodeSpanSpacing(IDWriteTextLayout* layout, std::vector<InlineStyleRange> const& ranges)
        {
            auto spans = CodeSpanRanges(ranges);
            if (spans.empty()) return;
            ::Microsoft::WRL::ComPtr<IDWriteTextLayout1> spaced;
            winrt::check_hresult(layout->QueryInterface(IID_PPV_ARGS(spaced.GetAddressOf())));
            UINT32 count = 0;
            layout->GetClusterMetrics(nullptr, 0, &count);
            std::vector<DWRITE_CLUSTER_METRICS> clusters(count);
            winrt::check_hresult(layout->GetClusterMetrics(clusters.data(), count, &count));
            std::vector<UINT32> starts{0};
            for (auto const& cluster : clusters) starts.push_back(starts.back() + cluster.length);
            for (auto const& span : spans) {
                auto first = std::upper_bound(starts.begin(), starts.end(), span.start) - starts.begin() - 1;
                auto last = std::lower_bound(starts.begin(), starts.end(), span.start + span.length) - starts.begin() - 1;
                // Pad the shaped boundary clusters, preserving surrogate pairs,
                // combining marks and every source/display caret offset.
                winrt::check_hresult(spaced->SetCharacterSpacing(3, first == last ? 3.f : 0.f, 0,
                    {starts[first], clusters[first].length}));
                if (first != last) winrt::check_hresult(spaced->SetCharacterSpacing(0, 3, 0,
                    {starts[last], clusters[last].length}));
            }
        }

        struct LogicalIndent
        {
            UINT32 lineStart = 0;
            UINT32 contentStart = 0;
            UINT32 lineEnd = 0;
            float width = 0.0f;
        };

        std::vector<LogicalIndent> FindLogicalLines(DisplayInlineText const& display, std::wstring const& text,
            bool includeUnindented)
        {
            std::vector<LogicalIndent> result;
            UINT32 lineStart = 0;
            while (lineStart <= text.size())
            {
                auto newline = text.find(L'\n', lineStart);
                auto lineEnd = newline == std::wstring::npos ? static_cast<UINT32>(text.size()) : static_cast<UINT32>(newline);
                auto contentStart = lineStart;
                while (contentStart < lineEnd && contentStart < display.displayToSource.size()
                    && display.displayToSource[contentStart].kind == EditorDisplayPositionKind::BoundaryDecoration
                    && display.displayToSource[contentStart].affinity == folia::TextAffinity::Downstream)
                {
                    ++contentStart;
                }
                if (lineEnd > contentStart && (includeUnindented || contentStart > lineStart))
                    result.push_back({lineStart, contentStart, lineEnd, 0.0f});
                if (newline == std::wstring::npos) break;
                lineStart = static_cast<UINT32>(newline + 1);
            }
            return result;
        }

        struct FlowBreak
        {
            UINT32 position;
            float indent;
            bool forced = false;
        };

        using folia::platform::editor::ParagraphSpacing;
        using folia::platform::editor::ParagraphSpan;
        using folia::platform::editor::ParagraphSpanKind;

        std::vector<ParagraphSpan> ProtectedParagraphSpans(DisplayInlineText const& display)
        {
            std::vector<ParagraphSpan> spans;
            std::optional<folia::TextSpan> formula;
            for (auto const& overlay : display.mathOverlays)
            {
                if (overlay.displayMath) continue;
                if (formula == overlay.sourceSpan && overlay.displayStart <= spans.back().end + 1)
                    spans.back().end = overlay.displayStart + 1;
                else
                {
                    spans.push_back({overlay.displayStart, overlay.displayStart + 1, ParagraphSpanKind::Formula});
                    formula = overlay.sourceSpan;
                }
            }
            for (auto const& range : CodeSpanRanges(display.ranges))
                spans.push_back({range.start, range.start + range.length, ParagraphSpanKind::Verbatim});
            std::ranges::sort(spans, {}, &ParagraphSpan::start);
            return spans;
        }

        // Rebuild the display projection once, leaving all source positions
        // intact. Forced wraps and hanging indentation have no source text.
        void ApplyFlowBreaks(DisplayInlineText& display, std::vector<FlowBreak>& breaks,
            std::vector<ParagraphSpacing>& spacing)
        {
            if (breaks.empty()) return;
            std::ranges::sort(breaks, {}, &FlowBreak::position);
            std::u32string text;
            text.reserve(display.text.size() + 2 * breaks.size());
            EditorDisplayMapping mapping;
            std::vector<DisplayInlineText::IndentOverlay> indents;
            std::vector<UINT32> added{0};
            added.reserve(breaks.size() + 1);
            auto codepoint = display.text.begin();
            UINT32 oldPosition = 0, textPosition = 0;
            for (auto const& item : breaks)
            {
                mapping.insert(mapping.end(), display.displayToSource.begin() + oldPosition,
                    display.displayToSource.begin() + item.position);
                while (textPosition < item.position)
                {
                    textPosition += *codepoint > 0xffff ? 2 : 1;
                    text.push_back(*codepoint++);
                }
                auto point = display.displayToSource[item.position];
                point.kind = EditorDisplayPositionKind::BoundaryDecoration;
                point.affinity = folia::TextAffinity::Downstream;
                auto count = added.back();
                if (item.forced)
                {
                    text.push_back(U'\u2028');
                    mapping.push_back(point);
                    ++count;
                }
                if (item.indent > 0)
                {
                    indents.push_back({item.position + count, item.indent});
                    text.push_back(U'\uFFFC');
                    mapping.push_back(point);
                    ++count;
                }
                added.push_back(count);
                oldPosition = item.position;
            }
            text.append(codepoint, display.text.end());
            mapping.insert(mapping.end(), display.displayToSource.begin() + oldPosition, display.displayToSource.end());
            auto startOffset = [&](UINT32 base) {
                auto found = std::ranges::upper_bound(breaks, base, {}, &FlowBreak::position);
                return base + added[static_cast<std::size_t>(found - breaks.begin())];
            };
            auto endOffset = [&](UINT32 base) {
                auto found = std::ranges::lower_bound(breaks, base, {}, &FlowBreak::position);
                return base + added[static_cast<std::size_t>(found - breaks.begin())];
            };
            for (auto& range : display.ranges)
            {
                if (range.length) range.length = endOffset(range.start + range.length) - startOffset(range.start);
                range.start = startOffset(range.start);
            }
            auto shift = [&](auto& overlays) {
                for (auto& overlay : overlays) overlay.displayStart = startOffset(overlay.displayStart);
            };
            shift(display.mathOverlays);
            shift(display.imageOverlays);
            shift(display.mermaidOverlays);
            shift(display.indentOverlays);
            shift(display.blockSpacingOverlays);
            shift(display.taskCheckboxOverlays);
            for (auto& overlay : display.footnoteOverlays)
            {
                if (overlay.displayLength)
                    overlay.displayLength = endOffset(overlay.displayStart + overlay.displayLength)
                        - startOffset(overlay.displayStart);
                overlay.displayStart = startOffset(overlay.displayStart);
            }
            for (auto& space : spacing) space.start = startOffset(space.start);
            display.indentOverlays.insert(display.indentOverlays.end(), indents.begin(), indents.end());
            std::ranges::sort(display.indentOverlays, {}, &DisplayInlineText::IndentOverlay::displayStart);
            display.text = std::move(text);
            display.displayToSource = std::move(mapping);
        }

        DisplayInlineText SliceDisplay(DisplayInlineText const& source, UINT32 start, UINT32 end)
        {
            const auto sourceLength = static_cast<UINT32>(folia::utf16_len(source.text));
            start = (std::min)(start, sourceLength);
            end = (std::clamp)(end, start, sourceLength);
            DisplayInlineText result{folia::platform::editor::SliceInlineProjection(source, start, end)};
            result.mathBrackets = source.mathBrackets;
            result.pendingMermaid = source.pendingMermaid;
            for (auto overlay : source.mathOverlays)
            {
                if (overlay.displayStart < start || overlay.displayStart >= end) continue;
                overlay.displayStart -= start;
                result.mathOverlays.push_back(std::move(overlay));
            }
            for (auto overlay : source.blockSpacingOverlays)
            {
                if (overlay.displayStart < start || overlay.displayStart >= end) continue;
                overlay.displayStart -= start;
                result.blockSpacingOverlays.push_back(std::move(overlay));
            }
            for (auto overlay : source.imageOverlays)
            {
                if (overlay.displayStart < start || overlay.displayStart >= end) continue;
                overlay.displayStart -= start;
                result.imageOverlays.push_back(std::move(overlay));
            }
            for (auto overlay : source.mermaidOverlays)
            {
                if (overlay.displayStart < start || overlay.displayStart >= end) continue;
                overlay.displayStart -= start;
                result.mermaidOverlays.push_back(std::move(overlay));
            }
            for (auto overlay : source.taskCheckboxOverlays)
            {
                if (overlay.displayStart < start || overlay.displayStart >= end) continue;
                overlay.displayStart -= start;
                result.taskCheckboxOverlays.push_back(std::move(overlay));
            }
            for (auto overlay : source.footnoteOverlays)
            {
                auto overlayEnd = overlay.displayStart + overlay.displayLength;
                if (overlayEnd <= start || overlay.displayStart >= end) continue;
                overlay.displayStart = (std::max)(overlay.displayStart, start) - start;
                overlay.displayLength = (std::min)(overlayEnd, end) - (std::max)(overlayEnd - overlay.displayLength, start);
                result.footnoteOverlays.push_back(std::move(overlay));
            }
            return result;
        }

        std::optional<std::size_t> LogicalIndentAt(std::vector<LogicalIndent> const& indents, UINT32 position)
        {
            auto found = std::ranges::upper_bound(indents, position, {}, &LogicalIndent::contentStart);
            if (found != indents.begin() && (--found)->width > 0 && position < found->lineEnd)
                return static_cast<std::size_t>(found - indents.begin());
            return std::nullopt;
        }

        std::optional<std::uint8_t> HomogeneousHeadingLevel(std::vector<InlineStyleRange> const& ranges)
        {
            std::optional<std::uint8_t> level;
            for (auto const& range : ranges)
            {
                if (range.length == 0) continue;
                if (!range.style.heading_level) return std::nullopt;
                if (!level) level = *range.style.heading_level;
                else if (*level != *range.style.heading_level) return std::nullopt;
            }
            return level;
        }

        D2D1_COLOR_F ToD2D(folia::Color color)
        {
            constexpr auto scale = 1.0f / 255.0f;
            return D2D1::ColorF(
                color.r * scale,
                color.g * scale,
                color.b * scale,
                color.a * scale);
        }

        float BaseFontSize(folia::InlineStyle const& style, EditorStyleSheet const& styleSheet)
        {
            if (style.heading_level) return styleSheet.HeadingSize(*style.heading_level);
            return style.code != folia::CodeStyle::None ? styleSheet.code.size : styleSheet.body.size;
        }

        float BaseLineHeight(folia::InlineStyle const& style, EditorStyleSheet const& styleSheet)
        {
            if (style.heading_level)
            {
                auto const* heading = styleSheet.HeadingFont(*style.heading_level);
                return heading ? heading->lineHeight : styleSheet.body.lineHeight;
            }
            return style.code != folia::CodeStyle::None ? styleSheet.code.lineHeight : styleSheet.body.lineHeight;
        }
    }

    void DrawInlinePresentationBackgrounds(
        EditorRenderResources& resources,
        EditorStyleSheet const& styleSheet,
        IDWriteTextLayout* layout,
        folia::platform::editor::EditorTextPaintPlan const& paintPlan,
        D2D1_POINT_2F origin,
        std::vector<InlineStyleRange> const& ranges)
    {
        if (!layout || !resources.d2dContext) return;
        for (auto const& span : CodeSpanRanges(ranges)) {
            for (auto rect : InlineRangeRectangles(layout, span.start, span.length, origin)) {
                rect.top += 2; rect.bottom -= 1;
                resources.d2dContext->FillRoundedRectangle(D2D1::RoundedRect(rect, 4, 4),
                    resources.inlineCodeBackgroundBrush.Get());
            }
        }

        struct PresentationPaint
        {
            std::optional<folia::Color> background;
            bool highlight = false;
            bool inlineCode = false;
            bool operator==(PresentationPaint const&) const = default;
        };
        UINT32 start = 0, end = 0;
        PresentationPaint paint;
        ::Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> backgroundBrush, underlineBrush;
        auto fill = [&](ID2D1SolidColorBrush* brush, D2D1_COLOR_F color, auto const& rectangles, bool underline) {
            brush->SetColor(color);
            for (auto rect : rectangles) {
                if (underline) {
                    rect.top = (std::max)(rect.top, rect.bottom - styleSheet.highlightUnderlineWidth);
                    resources.d2dContext->FillRectangle(rect, brush);
                } else if (paint.inlineCode) {
                    rect.top += 2; rect.bottom -= 1;
                    resources.d2dContext->FillRoundedRectangle(D2D1::RoundedRect(rect, 4, 4), brush);
                } else resources.d2dContext->FillRectangle(rect, brush);
            }
        };
        auto draw = [&] {
            if (start == end) return;
            const auto background = paint.background ? ToD2D(*paint.background) : styleSheet.highlightBackgroundColor;
            const auto underline = styleSheet.highlightUnderlineColor;
            const bool drawUnderline = paint.highlight && underline.a > 0 && styleSheet.highlightUnderlineWidth > 0;
            if (background.a <= 0 && !drawUnderline) return;
            const auto rectangles = paint.inlineCode
                ? InlineRangeRectangles(layout, start, end - start, origin)
                : folia::platform::editor::MergeTextRangeRectangles(
                    paintPlan.BackgroundMetrics(start, end - start, origin));
            if (background.a > 0) {
                if (!backgroundBrush && FAILED(resources.d2dContext->CreateSolidColorBrush(background, backgroundBrush.GetAddressOf()))) return;
                fill(backgroundBrush.Get(), background, rectangles, false);
            }
            if (drawUnderline) {
                if (!underlineBrush && FAILED(resources.d2dContext->CreateSolidColorBrush(underline, underlineBrush.GetAddressOf()))) return;
                fill(underlineBrush.Get(), underline, rectangles, true);
            }
        };

        for (auto const& range : ranges) {
            auto const& presentation = range.style.presentation;
            if (range.length == 0 || !presentation) continue;
            const PresentationPaint next{
                presentation->background,
                !range.marker && presentation->highlight,
                !range.marker && !presentation->highlight && range.style.code == folia::CodeStyle::Inline,
            };
            if (!next.background && !next.highlight) continue;
            // Foreground style changes within a highlight share the same painted run.
            if (range.start != end || next != paint) {
                draw();
                start = range.start;
                paint = next;
            }
            end = range.start + range.length;
        }
        draw();
    }

    ::Microsoft::WRL::ComPtr<IDWriteTextLayout> EditorTextLayoutEngine::CreateFlow(
        DisplayInlineText& display,
        IDWriteTextFormat* format,
        float width,
        std::function<void(IDWriteTextLayout*, DisplayInlineText const&)> const& configure,
        bool prose, bool justify) const
    {
        auto build = [&](DisplayInlineText const& value, float availableWidth,
                         std::span<const ParagraphSpacing> spacing = {})
        {
            auto layout = Create(ToWide(value.text), format, availableWidth);
            if (!layout) return layout;
            ApplyStyles(layout.Get(), value.ranges);
            ApplyMathInlineObjects(layout.Get(), value.mathOverlays);
            ApplyBlockSpacingInlineObjects(layout.Get(), value);
            ApplyIndentInlineObjects(layout.Get(), value.indentOverlays);
            ApplyTaskCheckboxInlineObjects(layout.Get(), value.taskCheckboxOverlays);
            if (!spacing.empty())
            {
                ::Microsoft::WRL::ComPtr<IDWriteTextLayout1> extended;
                winrt::check_hresult(layout.As(&extended));
                for (auto space : spacing)
                {
                    FLOAT leading = 0, trailing = 0, minimum = 0;
                    winrt::check_hresult(extended->GetCharacterSpacing(space.start, &leading, &trailing, &minimum, nullptr));
                    winrt::check_hresult(extended->SetCharacterSpacing(
                        leading + space.leading, trailing + space.trailing, minimum, {space.start, space.length}));
                }
            }
            if (configure) configure(layout.Get(), value);
            return layout;
        };

        auto optimal = prose && paragraphs == folia::ParagraphLayout::Optimal;
        auto initial = build(display, width);
        if (!initial || (!optimal && !display.displayToSource.contains_kind(EditorDisplayPositionKind::BoundaryDecoration)))
            return initial;
        UINT32 lineCount = 0;
        initial->GetLineMetrics(nullptr, 0, &lineCount);
        if (!optimal && lineCount <= 1) return initial;

        auto nativeText = ToWide(display.text);
        auto lines = FindLogicalLines(display, nativeText, optimal);
        if (lines.empty()) return initial;
        for (auto& line : lines)
        {
            if (line.contentStart == line.lineStart) continue;
            FLOAT x = 0, y = 0;
            DWRITE_HIT_TEST_METRICS hit{};
            if (SUCCEEDED(initial->HitTestTextPosition(line.contentStart, FALSE, &x, &y, &hit)))
                line.width = (std::max)(0.f, x);
        }
        std::vector<FlowBreak> breaks;
        std::vector<ParagraphSpacing> spacing;
        std::vector<bool> planned(lines.size(), false);
        if (optimal)
        {
            folia::platform::editor::ParagraphMeasurer measure(*initial.Get(), nativeText);
            auto spans = ProtectedParagraphSpans(display);
            for (std::size_t index = 0; index < lines.size(); ++index)
            {
                if (stop.stop_requested()) throw winrt::hresult_canceled();
                auto const& line = lines[index];
                auto code = std::ranges::any_of(display.ranges, [&](auto const& range) {
                    return range.style.code == folia::CodeStyle::Block && range.start < line.lineEnd
                        && range.start + range.length > line.contentStart;
                });
                if (code) continue;
                auto plan = measure.Plan(line.contentStart, line.lineEnd, width - line.width, justify, spans, stop);
                if (!plan) continue;
                planned[index] = true;
                for (auto end : plan->breaks) breaks.push_back({end, line.width, true});
                spacing.insert(spacing.end(), plan->spacing.begin(), plan->spacing.end());
            }
        }

        // Lines that need native wrapping still share the hanging-indent path.
        std::vector<DWRITE_LINE_METRICS> metrics(lineCount);
        if (FAILED(initial->GetLineMetrics(metrics.data(), lineCount, &lineCount))) return initial;
        UINT32 lineStart = 0;
        bool configuredSlice = false;
        for (auto const& metric : std::span(metrics).first(lineCount))
        {
            if (lineStart && lineStart < nativeText.size() && nativeText[lineStart - 1] != L'\n')
            {
                auto index = LogicalIndentAt(lines, lineStart);
                if (index && !planned[*index])
                {
                    planned[*index] = true;
                    auto const& indent = lines[*index];
                    auto content = SliceDisplay(display, indent.contentStart, indent.lineEnd);
                    auto layout = build(content, (std::max)(1.f, width - indent.width));
                    configuredSlice = true;
                    UINT32 count = 0;
                    if (layout) layout->GetLineMetrics(nullptr, 0, &count);
                    std::vector<DWRITE_LINE_METRICS> wrapped(count);
                    if (count > 1 && SUCCEEDED(layout->GetLineMetrics(wrapped.data(), count, &count)))
                    {
                        auto offset = indent.contentStart;
                        for (auto const& row : std::span(wrapped).first(count))
                        {
                            if (offset != indent.contentStart && offset < indent.lineEnd)
                                breaks.push_back({offset, indent.width});
                            offset += row.length;
                        }
                    }
                }
            }
            lineStart += metric.length;
        }
        if (breaks.empty() && spacing.empty() && !configuredSlice) return initial;
        ApplyFlowBreaks(display, breaks, spacing);
        return build(display, width, spacing);
    }
    IDWriteTextFormat* EditorTextLayoutEngine::FormatFor(bool code, std::vector<InlineStyleRange> const& ranges) const
    {
        return FormatFor(FormatKindFor(code, ranges));
    }

    EditorFlowTextFormat EditorTextLayoutEngine::FormatKindFor(bool code, std::vector<InlineStyleRange> const& ranges) const
    {
        if (code) return EditorFlowTextFormat::Code;
        if (auto const level = HomogeneousHeadingLevel(ranges))
        {
            switch (*level)
            {
                case 1: return EditorFlowTextFormat::Heading1;
                case 2: return EditorFlowTextFormat::Heading2;
                case 3: return EditorFlowTextFormat::Heading3;
                default: break;
            }
        }
        return EditorFlowTextFormat::Body;
    }

    IDWriteTextFormat* EditorTextLayoutEngine::FormatFor(EditorFlowTextFormat format) const
    {
        switch (format)
        {
            case EditorFlowTextFormat::Code: return resources.codeFormat.Get();
            case EditorFlowTextFormat::Heading1: return resources.heading1Format.Get();
            case EditorFlowTextFormat::Heading2: return resources.heading2Format.Get();
            case EditorFlowTextFormat::Heading3: return resources.heading3Format.Get();
            default: return resources.textFormat.Get();
        }
    }

    float EditorTextLayoutEngine::LineHeightFor(bool code, std::vector<InlineStyleRange> const& ranges) const
    {
        return LineHeightFor(FormatKindFor(code, ranges));
    }

    float EditorTextLayoutEngine::LineHeightFor(EditorFlowTextFormat format) const
    {
        switch (format)
        {
            case EditorFlowTextFormat::Code: return styleSheet.code.lineHeight;
            case EditorFlowTextFormat::Heading1: return styleSheet.heading1.lineHeight;
            case EditorFlowTextFormat::Heading2: return styleSheet.heading2.lineHeight;
            case EditorFlowTextFormat::Heading3: return styleSheet.heading3.lineHeight;
            default: return styleSheet.body.lineHeight;
        }
    }

    void EditorTextLayoutEngine::ApplyStyles(IDWriteTextLayout* layout, std::vector<InlineStyleRange> const& ranges) const
    {
        if (!layout) return;
        bool requiresDefaultLineSpacing = false;
        for (auto const& range : ranges)
        {
            DWRITE_TEXT_RANGE textRange{ range.start, range.length };
            if (range.style.bold) layout->SetFontWeight(DWRITE_FONT_WEIGHT_SEMI_BOLD, textRange);
            if (range.style.italic) layout->SetFontStyle(DWRITE_FONT_STYLE_ITALIC, textRange);
            if (range.style.link || range.style.underline) layout->SetUnderline(true, textRange);
            if (range.style.strikethrough) layout->SetStrikethrough(true, textRange);
            if (range.style.code != folia::CodeStyle::None)
            {
                layout->SetFontFamilyName(styleSheet.code.family.c_str(), textRange);
                layout->SetFontSize(styleSheet.code.size, textRange);
                auto brush = range.style.code == folia::CodeStyle::Inline
                    ? resources.inlineCodeBrush.Get() : resources.codeBrush.Get();
                if (brush) layout->SetDrawingEffect(brush, textRange);
            }
            if (range.style.heading_level)
            {
                auto level = *range.style.heading_level;
                auto const* heading = styleSheet.HeadingFont(level);
                if (heading && range.style.code == folia::CodeStyle::None)
                    layout->SetFontFamilyName(heading->family.c_str(), textRange);
                layout->SetFontSize(styleSheet.HeadingSize(level), textRange);
                auto weight = heading ? heading->weight : DWRITE_FONT_WEIGHT_SEMI_BOLD;
                if (range.style.bold && weight < DWRITE_FONT_WEIGHT_SEMI_BOLD)
                    weight = DWRITE_FONT_WEIGHT_SEMI_BOLD;
                layout->SetFontWeight(weight, textRange);
                auto fontStyle = heading ? heading->style : styleSheet.body.style;
                if (range.style.italic) fontStyle = DWRITE_FONT_STYLE_ITALIC;
                layout->SetFontStyle(fontStyle, textRange);
            }
            if (range.completion)
            {
                layout->SetFontWeight(DWRITE_FONT_WEIGHT_NORMAL, textRange);
                layout->SetFontStyle(DWRITE_FONT_STYLE_NORMAL, textRange);
                layout->SetStrikethrough(range.style.strikethrough, textRange);
                layout->SetUnderline(FALSE, textRange);
                if (resources.mutedBrush) layout->SetDrawingEffect(resources.mutedBrush.Get(), textRange);
                continue;
            }
            if (range.marker)
            {
                auto size = BaseFontSize(range.style, styleSheet);
                layout->SetFontSize(size, textRange);
                layout->SetFontWeight(DWRITE_FONT_WEIGHT_NORMAL, textRange);
                layout->SetFontStyle(DWRITE_FONT_STYLE_NORMAL, textRange);
                layout->SetUnderline(false, textRange);
                layout->SetStrikethrough(false, textRange);
                if (range.icon != SyntaxIcon::None)
                {
                    auto block = range.iconPlacement == SyntaxIconPlacement::Block;
                    auto iconSize = (block ? BaseLineHeight(range.style, styleSheet) : size) * styleSheet.marker.sizeEm;
                    ApplySyntaxIconObject(layout, range.start, range.length,
                        iconSize, block ? 0.0f : size * styleSheet.marker.gapEm);
                    requiresDefaultLineSpacing = requiresDefaultLineSpacing || iconSize > BaseLineHeight(range.style, styleSheet);
                }
                if (resources.mutedBrush) layout->SetDrawingEffect(resources.mutedBrush.Get(), textRange);
            }
            if (range.footnoteControl)
            {
                auto const reference = *range.footnoteControl == EditorFootnoteControlKind::Reference;
                layout->SetFontSize(styleSheet.body.size * (reference ? 1.1f : 0.82f), textRange);
                layout->SetFontWeight(DWRITE_FONT_WEIGHT_SEMI_BOLD, textRange);
                if (resources.accentBrush) layout->SetDrawingEffect(resources.accentBrush.Get(), textRange);
            }
            auto syntaxIndex = static_cast<std::size_t>(range.syntax);
            if (range.syntax != SyntaxHighlightKind::None && syntaxIndex < resources.syntaxBrushes.size() && resources.syntaxBrushes[syntaxIndex])
            {
                layout->SetDrawingEffect(resources.syntaxBrushes[syntaxIndex].Get(), textRange);
            }
            if (auto const& presentation = range.style.presentation; presentation && !range.marker)
            {
                if (presentation->font_family)
                {
                    auto family = winrt::to_hstring(*presentation->font_family);
                    layout->SetFontFamilyName(family.c_str(), textRange);
                }
                if (presentation->font_weight)
                {
                    layout->SetFontWeight(
                        static_cast<DWRITE_FONT_WEIGHT>(*presentation->font_weight),
                        textRange);
                }
                if (presentation->font_italic)
                {
                    layout->SetFontStyle(
                        *presentation->font_italic
                            ? DWRITE_FONT_STYLE_ITALIC
                            : DWRITE_FONT_STYLE_NORMAL,
                        textRange);
                }
                const auto fontSize = presentation->absolute_font_size
                    ? *presentation->absolute_font_size * styleSheet.fontScale
                    : BaseFontSize(range.style, styleSheet) * presentation->relative_font_scale;
                if (presentation->absolute_font_size
                    || std::abs(presentation->relative_font_scale - 1.0f) > 0.001f)
                {
                    layout->SetFontSize(std::clamp(fontSize, 6.0f, 144.0f), textRange);
                    requiresDefaultLineSpacing = requiresDefaultLineSpacing
                        || fontSize > BaseLineHeight(range.style, styleSheet);
                }
                if (presentation->foreground && resources.d2dContext)
                {
                    ::Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush;
                    if (SUCCEEDED(resources.d2dContext->CreateSolidColorBrush(
                            ToD2D(*presentation->foreground),
                            brush.GetAddressOf())))
                    {
                        layout->SetDrawingEffect(brush.Get(), textRange);
                    }
                }
                if (presentation->baseline != folia::InlineBaseline::Normal)
                {
                    ::Microsoft::WRL::ComPtr<IDWriteTypography> typography;
                    if (SUCCEEDED(resources.dwriteFactory->CreateTypography(typography.GetAddressOf())))
                    {
                        DWRITE_FONT_FEATURE feature{
                            presentation->baseline == folia::InlineBaseline::Superscript
                                ? DWRITE_FONT_FEATURE_TAG_SUPERSCRIPT
                                : DWRITE_FONT_FEATURE_TAG_SUBSCRIPT,
                            1};
                        if (SUCCEEDED(typography->AddFontFeature(feature)))
                            layout->SetTypography(typography.Get(), textRange);
                    }
                }
            }
        }
        if (requiresDefaultLineSpacing)
            layout->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_DEFAULT, 0.0f, 0.0f);
        ApplyCodeSpanSpacing(layout, ranges);
    }

    float EditorTextLayoutEngine::ApplyLineGap(IDWriteTextLayout* layout, float themeAdvance, bool continues) const
    {
        if (!layout || styleSheet.lineGapScale == 1.0f) return 0.0f;
        // Use the theme's nominal leading. The first shaped glyph can be
        // taller than the theme advance, especially with a fallback font.
        const auto themeGap = (std::max)(0.0f, themeAdvance - layout->GetFontSize());
        const auto extra = themeGap * (styleSheet.lineGapScale - 1.0f);
        if (extra == 0.0f) return 0.0f;

        DWRITE_TEXT_METRICS text{};
        if (FAILED(layout->GetMetrics(&text)) || text.lineCount == 0 || (text.lineCount == 1 && !continues))
            return 0.0f;
        DWRITE_LINE_SPACING_METHOD method{};
        float advance = 0, baseline = 0;
        if (FAILED(layout->GetLineSpacing(&method, &advance, &baseline))) return 0.0f;
        if (method == DWRITE_LINE_SPACING_METHOD_UNIFORM) {
            winrt::check_hresult(layout->SetLineSpacing(method, advance + extra, baseline));
            return extra;
        }

        // A natural line can contain a tall formula or image. Put the additional
        // leading below its content and preserve the natural baseline.
        ::Microsoft::WRL::ComPtr<IDWriteTextLayout3> extended;
        if (extra < 0.0f || FAILED(layout->QueryInterface(IID_PPV_ARGS(extended.GetAddressOf())))) return 0.0f;
        std::vector<DWRITE_LINE_METRICS> lines(text.lineCount);
        UINT32 count = 0;
        if (FAILED(layout->GetLineMetrics(lines.data(), text.lineCount, &count)) || count == 0) return 0.0f;
        auto fraction = extra / (std::max)(1.0f, themeAdvance);
        DWRITE_LINE_SPACING spacing{DWRITE_LINE_SPACING_METHOD_PROPORTIONAL, 1.0f + fraction,
            1.0f, 0.0f, DWRITE_FONT_LINE_GAP_USAGE_DEFAULT};
        winrt::check_hresult(extended->SetLineSpacing(&spacing));
        return lines[count - 1].height * fraction;
    }

    float EditorTextLayoutEngine::MeasureHeight(IDWriteTextLayout* layout, float fallbackHeight,
        bool enforceMinimum, float trailingGap) const
    {
        if (!layout) return fallbackHeight;
        DWRITE_TEXT_METRICS metrics{};
        if (FAILED(layout->GetMetrics(&metrics))) return fallbackHeight;
        auto height = metrics.height - trailingGap;
        return enforceMinimum ? (std::max)(fallbackHeight, height) : height;
    }
}
