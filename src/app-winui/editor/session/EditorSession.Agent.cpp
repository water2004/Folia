#include "pch.h"
#include "editor/session/EditorSession.h"

import folia.core.source_patch;
import folia.core.table_selection;
import folia.markdown.document;
import folia.markdown.document_text;
import folia.markdown.serializer;
import folia.markdown.text_edit;

namespace winrt::Folia
{
    namespace
    {
        // A snapshot already has the root boundaries. Only project the roots
        // containing the two endpoints, even for a selection across a long file.
        class TargetProjection
        {
        public:
            explicit TargetProjection(detail::EditorSessionCore const& core)
                : document_(core.editor.document()), blocks_(core.editSnapshot.blocks) {}

            std::optional<std::size_t> Offset(folia::TextPosition position)
            {
                auto path = folia::document_block_path(document_, position.container_id);
                if (!path || path->empty() || path->front() >= blocks_.size()) return {};
                const auto root = path->front();
                auto local = folia::serialized_offset_for_source_position(Project(root), position);
                if (!local) return {};
                return blocks_[root].begin + *local;
            }

            std::optional<folia::TextPosition> Position(std::size_t offset, folia::TextAffinity affinity)
            {
                const auto next = std::ranges::upper_bound(blocks_, offset, {}, &folia::SerializedBlockRange::begin);
                if (next == blocks_.begin()) return {};
                const auto root = static_cast<std::size_t>(next - blocks_.begin() - 1);
                return folia::source_position_for_serialized_offset(Project(root), offset - blocks_[root].begin, affinity);
            }

        private:
            folia::MarkdownSourceProjection const& Project(std::size_t root)
            {
                if (root_ != root)
                {
                    projection_ = folia::project_markdown_region_source(document_, root, root + 1);
                    root_ = root;
                }
                return projection_;
            }

            folia::EditorDocument const& document_;
            std::span<folia::SerializedBlockRange const> blocks_;
            std::optional<std::size_t> root_;
            folia::MarkdownSourceProjection projection_;
        };

        // Only the editor's own UTF-8 serialization crosses this boundary.
        bool ScalarStart(unsigned char byte) { return (byte & 0xc0) != 0x80; }

        bool IsBoundary(std::string_view text, std::size_t byte)
        {
            return byte == text.size() || (byte < text.size() && ScalarStart(text[byte])
                && !(byte && text[byte - 1] == '\r' && text[byte] == '\n'));
        }

        bool Advance(std::string_view text, std::size_t& byte, std::size_t scalars)
        {
            for (; scalars; --scalars)
            {
                if (byte == text.size()) return false;
                do { ++byte; } while (byte < text.size() && !ScalarStart(text[byte]));
            }
            return IsBoundary(text, byte);
        }

        std::optional<folia::SourceSelection> SourceSelectionForBytes(
            std::string_view text, std::size_t firstByte, std::size_t lastByte)
        {
            if (firstByte > lastByte || !IsBoundary(text, firstByte) || !IsBoundary(text, lastByte)) return {};
            const auto count = [](std::string_view part) {
                return static_cast<std::size_t>(std::ranges::count_if(part, ScalarStart));
            };
            const auto first = count(text.substr(0, firstByte));
            const auto last = first + count(text.substr(firstByte, lastByte - firstByte));
            return folia::SourceSelection{first, last, folia::TextAffinity::Downstream,
                first == last ? folia::TextAffinity::Downstream : folia::TextAffinity::Upstream};
        }
    }

    std::optional<EditorSession::AgentTarget> EditorSession::CaptureAgentTarget() const
    {
        AgentTarget target;
        target.revision = ContentState();
        folia::SourceRange range;
        if (auto source = core_->editor.source_editor())
        {
            range = source->selection().ordered_range();
            target.source = DocumentSnapshotUtf8();
        }
        else
        {
            auto selection = Selection();
            if (folia::document_table_cell_is_computed(core_->editor.document(), selection.active.container_id))
                return {};
            // A grid selection or merged cell can consist of disjoint source
            // spans. Never include intervening cells in a replacement.
            if (selection.selects_cells())
            {
                if (selection.anchor.container_id != selection.active.container_id) return {};
                auto contents = TableTextContents(selection.active);
                if (!contents) return {};
                selection = *contents;
            }
            if (selection.anchor.container_id != selection.active.container_id
                && (TableAddress(selection.anchor) || TableAddress(selection.active))) return {};

            target.source = DocumentSnapshotUtf8();
            TargetProjection projection(*core_);
            const auto anchor = projection.Offset(selection.anchor);
            const auto active = projection.Offset(selection.active);
            if (!anchor || !active) return {};
            range = folia::SourceSelection{*anchor, *active}.ordered_range();
        }

        if (!Advance(target.source, target.firstByte, range.start)) return {};
        target.lastByte = target.firstByte;
        if (!Advance(target.source, target.lastByte, range.length())) return {};
        return target;
    }

    std::optional<folia::TextSelection> EditorSession::RenderedAgentTarget(
        std::size_t firstByte, std::size_t lastByte) const
    {
        const auto source = SourceSelectionForBytes(DocumentSnapshotUtf8(), firstByte, lastByte);
        if (!source) return {};
        TargetProjection projection(*core_);
        auto anchor = projection.Position(source->anchor, source->anchor_affinity);
        auto active = projection.Position(source->active, source->active_affinity);
        const auto& document = core_->editor.document();
        if (!anchor || !active || !folia::document_editable_text_view(document, anchor->container_id)
            || !folia::document_editable_text_view(document, active->container_id)) return {};
        // A range entirely inside a hidden block prefix has no selectable
        // glyphs. Collapse at the next visible position instead of selecting
        // backwards into the preceding list item.
        const auto end = projection.Offset(*active);
        if (!end) return {};
        if (*end < source->anchor) active = anchor;
        return folia::snap_display_math_selection(document, {*anchor, *active});
    }

    bool EditorSession::RevealAgentTarget(std::size_t firstByte, std::size_t lastByte)
    {
        if (IsSourceMode())
        {
            auto selection = SourceSelectionForBytes(DocumentSnapshotUtf8(), firstByte, lastByte);
            if (!selection) return false;
            core_->editor.set_source_selection(*selection);
        }
        else
        {
            auto selection = RenderedAgentTarget(firstByte, lastByte);
            if (!selection) return false;
            core_->editor.set_selection(*selection);
        }
        return true;
    }
}
