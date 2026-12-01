#pragma once

import folia.platform.editor_inline_layout;
import folia.platform.editor_inline_projection;
import folia.platform.editor_text_paint;
import folia.core.paragraph_breaks;

#include "editor/rendering/EditorRenderResources.h"
#include "editor/rendering/EditorStyleSheet.h"
#include "editor/rendering/layout/EditorFlowLayoutContext.h"

namespace winrt::Folia
{
    using folia::platform::editor::InlineStyleRange;
    struct DisplayInlineText;

    using folia::platform::editor::InlineRangeRectangles;
    using folia::platform::editor::SyntaxIconRectangles;

    void DrawInlinePresentationBackgrounds(
        EditorRenderResources& resources,
        EditorStyleSheet const& styleSheet,
        IDWriteTextLayout* layout,
        folia::platform::editor::EditorTextPaintPlan const& paintPlan,
        D2D1_POINT_2F origin,
        std::vector<InlineStyleRange> const& ranges);

    struct EditorTextLayoutEngine
    {
        EditorTextLayoutEngine(EditorRenderResources& resources, EditorStyleSheet const& styleSheet,
            folia::ParagraphLayout paragraphs = folia::ParagraphLayout::Standard, std::stop_token stop = {});

        ::Microsoft::WRL::ComPtr<IDWriteTextLayout> Create(std::wstring const& text, IDWriteTextFormat* format, float width) const;
        ::Microsoft::WRL::ComPtr<IDWriteTextLayout> CreateFlow(
            DisplayInlineText& display,
            IDWriteTextFormat* format,
            float width,
            std::function<void(IDWriteTextLayout*, DisplayInlineText const&)> const& configure,
            bool prose = false, bool justify = false) const;
        IDWriteTextFormat* FormatFor(bool code, std::vector<InlineStyleRange> const& ranges) const;
        EditorFlowTextFormat FormatKindFor(bool code, std::vector<InlineStyleRange> const& ranges) const;
        IDWriteTextFormat* FormatFor(EditorFlowTextFormat format) const;
        float LineHeightFor(bool code, std::vector<InlineStyleRange> const& ranges) const;
        float LineHeightFor(EditorFlowTextFormat format) const;
        void ApplyStyles(IDWriteTextLayout* layout, std::vector<InlineStyleRange> const& ranges) const;
        float ApplyLineGap(IDWriteTextLayout* layout, float themeAdvance, bool continues = false) const;
        float MeasureHeight(IDWriteTextLayout* layout, float fallbackHeight,
            bool enforceMinimum = true, float trailingGap = 0.0f) const;

    private:
        EditorRenderResources& resources;
        EditorStyleSheet const& styleSheet;
        folia::ParagraphLayout paragraphs;
        std::stop_token stop;
    };
}
