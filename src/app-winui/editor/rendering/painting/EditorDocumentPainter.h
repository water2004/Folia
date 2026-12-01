#pragma once

import folia.markdown.owner_index;
import folia.platform.editor_interaction;

#include "editor/rendering/layout/EditorContentPreparation.h"
#include "editor/rendering/EditorCaretAnimation.h"
#include "editor/rendering/EditorRenderResources.h"
#include "editor/rendering/EditorStyleSheet.h"
#include "editor/rendering/media/EditorEmbeddedDraw.h"
#include "editor/session/EditorRenderFrame.h"

namespace winrt::Folia
{
    using folia::platform::editor::EditorInteractionMap;

    class EditorDocumentPainter
    {
    public:
        struct PositionedMath
        {
            DisplayInlineText::MathOverlay const* overlay = nullptr;
            float localX = 0.0f;
            float localTop = 0.0f;
            std::size_t line = 0;
        };

        EditorDocumentPainter(
            EditorRenderResources& resources,
            EditorStyleSheet const& styleSheet,
            EditorInteractionMap& interactionMap,
            TreeSitterHighlighter& treeSitter,
            std::optional<D2D1_POINT_2F> pointerPosition,
            bool printMode,
            float documentRight,
            folia::TextSelection selection,
            folia::NodeId tableTextOwner,
            std::span<const detail::EditorSearchHighlight> searchHighlights,
            folia::OwnerIndex const& editableIndex);

        void DrawTaskCheckboxes(
            IDWriteTextLayout* layout,
            D2D1_POINT_2F origin,
            std::vector<DisplayInlineText::TaskCheckboxOverlay> const& overlays);
        void RegisterFootnotes(
            IDWriteTextLayout* layout,
            D2D1_POINT_2F origin,
            std::vector<DisplayInlineText::FootnoteOverlay> const& overlays);
        void BeginSelectionFrame(EditorSelectionAnimation& animation, float scrollOffset,
            double now, std::uint64_t revision);
        void ApplyNestedCodeHighlights(
            DisplayInlineText& display,
            folia::RenderBlock const& parent);
        void DrawFlowDecorations(
            IDWriteTextLayout* layout,
            D2D1_POINT_2F origin,
            folia::RenderBlock const& parent,
            DisplayInlineText const& display);
        void DrawSyntaxMarkers(
            IDWriteTextLayout* layout,
            D2D1_POINT_2F origin,
            DisplayInlineText const& display);
        void DrawInlineText(folia::NodeId owner, IDWriteTextLayout* layout, D2D1_POINT_2F origin,
            DisplayInlineText const& display, EditorDisplayMapping const& mapping, ID2D1Brush* textBrush,
            std::shared_ptr<const folia::platform::editor::EditorTextPaintPlan> const& paintPlan,
            folia::platform::editor::EditorLayoutLines const& lines,
            std::optional<D2D1_RECT_F> selectionBackground = std::nullopt);

        static std::vector<PositionedMath> PaintMath(IDWriteTextLayout* layout,
            D2D1_POINT_2F origin, std::vector<DisplayInlineText::MathOverlay> const& overlays, float width,
            EditorRenderResources& resources, EditorDrawMath const& draw, EditorDrawMathFallback const& fallback,
            float scale = 1);

        static std::vector<PositionedMath> PositionMath(
            IDWriteTextLayout* layout,
            std::vector<DisplayInlineText::MathOverlay> const& overlays,
            float width);

    private:
        void DrawSelection(folia::NodeId owner, folia::platform::editor::EditorTextPaintPlan const& paintPlan,
            D2D1_POINT_2F origin, EditorDisplayMapping const& mapping, std::pair<std::size_t, std::size_t> visible);
        void DrawSearchHighlights(folia::platform::editor::EditorTextPaintPlan const& paintPlan, D2D1_POINT_2F origin,
            EditorDisplayMapping const& mapping, std::pair<std::size_t, std::size_t> visible);
        bool PositionLess(folia::TextPosition left, folia::TextPosition right) const;

        EditorRenderResources& resources;
        EditorStyleSheet const& styleSheet;
        EditorInteractionMap& interactionMap;
        TreeSitterHighlighter& treeSitter;
        std::optional<D2D1_POINT_2F> pointerPosition;
        bool printMode = false;
        float documentRight = 0.0f;
        folia::TextSelection selection;
        folia::NodeId tableTextOwner;
        std::span<const detail::EditorSearchHighlight> searchHighlights;
        folia::OwnerIndex const& editableIndex;
        folia::TextPosition selectionStart;
        folia::TextPosition selectionEnd;
        EditorSelectionAnimation* selectionAnimation = nullptr;
    };
}
