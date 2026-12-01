#include "pch.h"
#include "editor/rendering/layout/EditorDocumentPreparationPass.h"

namespace winrt::Folia
{
    using folia::BuildEditorViewportPlan;

    namespace
    {
        struct SourceScrollAnchor
        {
            folia::TextPosition position;
            float screenY = 0.0f;
        };

        std::optional<float> SourceScrollAnchorTop(
            EditorPreparedDocument::Block const& block,
            folia::TextPosition position,
            const folia::OwnerIndex& index)
        {
            auto const& content = block.Visuals();
            auto locate = [&](IDWriteTextLayout* layout, EditorDisplayMapping const& mapping,
                              float textTop) -> std::optional<float>
            {
                if (!layout || mapping.empty()) return {};
                bool containsOwner = false;
                mapping.for_each_run(0, mapping.size(), [&](auto, auto, auto first, auto)
                {
                    containsOwner = first.container_id == position.container_id;
                    return !containsOwner;
                });
                if (!containsOwner) return {};
                auto displayPosition = folia::platform::editor::DisplayPositionForSource(mapping, position);
                FLOAT x = 0.0f, y = 0.0f;
                DWRITE_HIT_TEST_METRICS hit{};
                if (FAILED(layout->HitTestTextPosition(static_cast<UINT32>(displayPosition),
                        FALSE, &x, &y, &hit))) return {};
                return textTop + y;
            };
            if (content.table)
            {
                const auto& table = content.table->visual;
                if (auto at = EditorTableCellIndex(table.SourceSpans(), position.container_id, index);
                    at && *at < table.cells.size()) {
                    const auto& cell = table.cells[*at];
                    return locate(cell.layout.Get(), cell.displayToSource, cell.textOrigin.y);
                }
                return {};
            }
            return locate(content.layout.Get(), content.display.displayToSource, content.textTop);
        }

        std::optional<SourceScrollAnchor> CaptureSourceScrollAnchor(
            EditorPreparedDocument::Block const& block,
            float documentTop,
            float scrollOffset,
            folia::RenderModel const& model)
        {
            if (!block.valid) return {};
            auto const& content = block.Visuals();
            std::optional<folia::TextPosition> position;
            auto closest = (std::numeric_limits<float>::max)();
            auto visit = [&](folia::platform::editor::EditorLayoutLines const& lines, float textTop)
            {
                if (!lines) return;
                for (auto const& line : *lines)
                {
                    auto top = documentTop + textTop + line.rect.top;
                    auto bottom = documentTop + textTop + line.rect.bottom;
                    if (bottom <= scrollOffset) continue;
                    auto distance = (std::max)(0.0f, top - scrollOffset);
                    if (distance >= closest) continue;
                    for (auto const& span : line.SourceSpans())
                    {
                        if (!model.editable_index.contains(span.container_id.v)) continue;
                        position = folia::TextPosition{
                            span.container_id, span.source_range.start, folia::TextAffinity::Downstream,
                        };
                        closest = distance;
                        break;
                    }
                }
            };
            if (content.table) {
                const auto& table = content.table->visual;
                const auto row = table.rowBoundaries.Interval(scrollOffset - documentTop);
                const auto end = (std::min)(table.rowCount, row + 2) * table.columnCount;
                for (auto cell = row * table.columnCount; cell < end; ++cell) {
                    const auto& visible = table.cells[cell];
                    visit(visible.layoutLines, visible.textOrigin.y);
                    if (closest == 0.0f) break;
                }
            }
            else
                visit(content.layoutLines, content.textTop);
            // The line box selects the first visible source position. Its top
            // can differ from DirectWrite's hit-test origin for that position.
            // Measure both sides of reflow using the same coordinate.
            if (position)
                if (auto localTop = SourceScrollAnchorTop(block, *position, model.editable_index))
                    return SourceScrollAnchor{*position, documentTop + *localTop - scrollOffset};
            return {};
        }
    }

    EditorDocumentPreparationPass::EditorDocumentPreparationPass(
        detail::EditorRenderFrame const& valueFrame,
        EditorRenderResources& valueResources,
        EditorStyleSheet const& valueStyleSheet,
        EditorInlineImageRenderer& valueInlineImages,
        EditorDocumentBlockPreparer& valueBlockPreparer,
        folia::platform::editor::EditorScrollState& valueScrollState,
        std::unique_ptr<EditorPreparedDocument>& valuePreparedDocument,
        folia::TextSelection valueSelection,
        float valueDocumentWidth,
        std::uint64_t valueThemeRevision,
        std::uint64_t valueEmbeddedGeneration,
        std::uint64_t valueRemoteImageGeneration,
        float valueScrollOffset,
        bool valuePrintMode)
        : frame(valueFrame),
          cache(
              valueFrame,
              valueStyleSheet,
              valueInlineImages,
              valueBlockPreparer,
              valuePreparedDocument),
          viewportMaterializer(
              valueFrame,
              valueResources,
              valueBlockPreparer,
              valueInlineImages,
              valueScrollState,
              valuePreparedDocument),
          embeddedContentUpdater(
              valueFrame,
              valueResources,
              valueInlineImages,
              valueBlockPreparer,
              valuePreparedDocument),
          retention(
              valueFrame,
              valueResources,
              valueInlineImages,
              valuePreparedDocument),
          scrollState(valueScrollState),
          resources(valueResources),
          preparedDocument(valuePreparedDocument),
          selection(valueSelection),
          documentWidth(valueDocumentWidth),
          themeRevision(valueThemeRevision),
          embeddedGeneration(valueEmbeddedGeneration),
          remoteImageGeneration(valueRemoteImageGeneration),
          scrollOffset(valueScrollOffset),
          printMode(valuePrintMode)
    {
    }

    EditorDocumentPreparationResult EditorDocumentPreparationPass::Prepare(std::stop_token stop)
    {
        // A fragment can hold many source owners and wrapped lines. Preserve
        // the first visible source boundary and its screen Y, so reflow above
        // it inside the same fragment cannot move the user's reading position.
        std::optional<SourceScrollAnchor> sourceAnchor;
        std::optional<folia::NodeId> anchorOwner;
        std::size_t anchorIndex = 0;
        float anchorTop = 0.0f;
        auto initialScrollOffset = scrollOffset;
        if (!printMode && preparedDocument && preparedDocument->geometry.Initialized()
            && !preparedDocument->blocks.empty())
        {
            anchorIndex = (std::min)(preparedDocument->geometry.FirstIntersecting(scrollOffset),
                preparedDocument->blocks.size() - 1);
            auto const& anchor = preparedDocument->blocks[anchorIndex];
            anchorOwner = preparedDocument->FirstSurvivingOwner(anchorIndex, frame.renderModel.editable_index)
                .value_or(anchor.sourceId);
            anchorTop = preparedDocument->geometry.At(anchorIndex).top;
            sourceAnchor = CaptureSourceScrollAnchor(anchor, anchorTop, scrollOffset, frame.renderModel);
        }
        cache.Reconcile(selection, documentWidth, themeRevision);
        cache.EnsureGeometry(stop);
        auto restoreAnchor = [&]
        {
            if (!anchorOwner || preparedDocument->blocks.empty()) return;
            std::optional<float> anchoredOffset;
            if (sourceAnchor)
            {
                if (auto found = preparedDocument->FindOwnerBlock(sourceAnchor->position.container_id))
                {
                    auto index = *found;
                    viewportMaterializer.EnsurePrepared(index, true, true);
                    if (auto localTop = SourceScrollAnchorTop(
                            preparedDocument->blocks[index], sourceAnchor->position, frame.renderModel.editable_index))
                        anchoredOffset = preparedDocument->geometry.At(index).top
                            + *localTop - sourceAnchor->screenY;
                }
            }
            auto currentIndex = preparedDocument->FindOwnerBlock(*anchorOwner)
                .value_or((std::min)(anchorIndex, preparedDocument->blocks.size() - 1));
            auto target = anchoredOffset.value_or(initialScrollOffset
                + preparedDocument->geometry.At(currentIndex).top - anchorTop);
            auto shift = target - scrollOffset;
            if (shift != 0.0f)
            {
                scrollState.Shift(shift, (std::numeric_limits<float>::max)());
                scrollOffset = scrollState.Offset();
            }
        };
        restoreAnchor();
        auto viewport = viewportMaterializer.Materialize(scrollOffset, printMode);
        scrollOffset = viewport.scrollOffset;
        invalidateRequested = invalidateRequested || viewport.invalidateRequested;
        invalidateRequested = embeddedContentUpdater.Update(
                scrollOffset,
                printMode,
                viewport.scrollingForward,
                viewport.viewportActive,
                embeddedGeneration,
                remoteImageGeneration)
            || invalidateRequested;
        cache.ReconcileTrailingPreview();
        invalidateRequested = viewportMaterializer.MaterializeTrailingPreview(
                scrollOffset, printMode, embeddedGeneration)
            || invalidateRequested;
        cache.ReconcileTrailingPreview();
        auto offsetBeforeEmbeddedAnchor = scrollOffset;
        restoreAnchor();
        if (scrollOffset != offsetBeforeEmbeddedAnchor) invalidateRequested = true;
        retention.ReleaseOutside(scrollOffset, printMode);

        auto paintPlan = BuildEditorViewportPlan(
            preparedDocument->geometry,
            scrollOffset,
            resources.surfaceHeightDip,
            printMode,
            true,
            viewportPolicy);
        return {
            .scrollOffset = scrollOffset,
            .visible = paintPlan.visible,
            .invalidateRequested = invalidateRequested,
        };
    }

}
