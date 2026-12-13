// Translate literal source-view edits to the existing source/tree transaction
// model. Recognition is local; replay never invokes the block parser.
export module folia.core.source_patch_adapter;
import std;
import folia.markdown.ast;
import folia.markdown.block_tree;
import folia.markdown.document;
import folia.core.document_block_edit;
import folia.core.document_container_source;
import folia.core.document_edit_primitives;
import folia.core.document_editable_fallback;
import folia.core.document_ids;
import folia.core.document_operation_apply;
import folia.markdown.document_text;
import folia.core.document_transaction;
import folia.markdown.dialect;
import folia.markdown.ids;
import folia.markdown.inline_document;
import folia.markdown.metadata;
import folia.markdown.serializer;
import folia.core.source_patch;
import folia.core.source_patch_plan;
import folia.core.source_projection;
import folia.markdown.text_edit;

export namespace folia {

struct SourceDocumentPatch {
    DocumentTransaction transaction;
    SourceProjectionRegion region;
    std::size_t replacement_end;
    MarkdownSourceProjection projection;

    void update_projection(SourceProjectionIndex& index, const EditorDocument& document) const {
        index.replace(region, document, projection, replacement_end);
    }
};

inline SourceProjectionRegion source_region_for_operations(
    const EditorDocument& document,const SourceProjectionIndex& projection,
    std::span<const DocumentOperation> operations) {
    const auto count=document.root.children.size();
    std::size_t first=count-1,last=0;
    bool found=false;
    auto note_index=[&](std::size_t index) {
        index=(std::min)(index,count-1);
        first=(std::min)(first,index);last=(std::max)(last,index);found=true;
    };
    auto note_owner=[&](NodeId owner) {
        if (owner==document.root.id) return;
        if (const auto path=document_block_path(document,owner);path && !path->empty()) note_index(path->front());
    };
    for (const auto& operation:operations) {
        if (const auto* text=std::get_if<DocumentTextOperation>(&operation)) note_owner(text->forward.container_id);
        else if (const auto* tree=std::get_if<DocumentTreeEdit>(&operation)) {
            if (tree->parent_id==document.root.id) note_index(tree->index);
            else note_owner(tree->parent_id);
            if (tree->other_parent_id==document.root.id) note_index(tree->other_index);
            else note_owner(tree->other_parent_id);
            note_owner(tree->before.id);note_owner(tree->after.id);note_owner(tree->moved_id);
        } else if (std::holds_alternative<DocumentEndingEdit>(operation)) note_index(count-1);
    }
    if (!found) first=last=count-1;
    return projection.region(first ? first-1 : 0,(std::min)(last+2,count));
}

namespace source_patch_adapter_detail {

inline std::optional<std::pair<std::string, FrontmatterFormat>> frontmatter(std::span<const BlockNode> roots) {
    for (const auto& block : roots) {
        if (block.kind == BlockKind::Frontmatter)
            return std::pair{block.atomic_special().raw, block.atomic_special().fmt};
    }
    return std::nullopt;
}

inline bool same_source_syntax(const BlockNode& before, const BlockNode& after) {
    return before.kind == after.kind && before.separator_before == after.separator_before
        && before.children.size() == after.children.size()
        && !before.has_html_source() && !after.has_html_source() && before.kind != BlockKind::Table
        && before.text_special().opening_marker == after.text_special().opening_marker
        && before.text_special().closing_marker == after.text_special().closing_marker
        && before.text_special().level == after.text_special().level
        && before.item_special().marker == after.item_special().marker
        && before.list_special().start == after.list_special().start
        && before.list_special().tight == after.list_special().tight
        && before.inline_content().syntax_mode == after.inline_content().syntax_mode
        && before.block_source.tree().kind == after.block_source.tree().kind
        && before.atomic_special().math_delim == after.atomic_special().math_delim;
}

inline std::optional<TextEdit> bind_source_edit(const SourceProjectionBlock& root, const SourceTextPatch& edit) {
    if (edit.inserted.find_first_of(U"\r\n") != std::u32string::npos
        || edit.removed.find_first_of(U"\r\n") != std::u32string::npos
        || edit.range_before.start < root.begin || edit.range_before.end > root.end) return std::nullopt;

    const auto first = edit.range_before.start - root.begin;
    const auto last = edit.range_before.end - root.begin;
    for (const auto& owner : root.owners) {
        const auto& offsets = owner.source_to_serialized;
        const auto start = offsets.lower_bound(first);
        const auto end = offsets.lower_bound(last);
        if (start == offsets.end() || end == offsets.end() || *start != first || *end != last
            || static_cast<std::size_t>(end - start) != edit.range_before.length()) continue;
        if (std::adjacent_find(start, end + 1, [](auto a, auto b) { return a + 1 != b; }) != end + 1) continue;
        return TextEdit{owner.container_id, {static_cast<std::size_t>(start - offsets.begin()),
            static_cast<std::size_t>(end - offsets.begin())}, edit.inserted};
    }
    return std::nullopt;
}

using OwnerEdits = std::unordered_map<std::uint64_t, std::vector<std::size_t>>;

inline bool same_source_owners(const BlockNode& before, const BlockNode& after,
    std::span<const TextEdit> edits, const OwnerEdits& by_owner) {
    std::vector<std::pair<const BlockNode*, const BlockNode*>> pairs{{&before, &after}};
    std::unordered_map<std::uint64_t, NodeId> owner_ids;
    for (std::size_t i = 0; i < pairs.size(); ++i) {
        const auto [old, node] = pairs[i];
        if (!same_source_syntax(*old, *node)) return false;
        owner_ids.emplace(node->id.v, old->id);
        if (const auto edits_for_owner = by_owner.find(old->id.v); edits_for_owner != by_owner.end()) {
            auto expected = std::u32string(*editable_block_text_view(*old));
            for (auto edit : edits_for_owner->second) apply_text_edit(expected, edits[edit]);
            if (editable_block_text_view(*node) != std::u32string_view(expected)) return false;
        } else if (old->inline_content().source != node->inline_content().source
            || old->block_source.source() != node->block_source.source()) {
            return false;
        }
        for (std::size_t child = 0; child < old->children.size(); ++child)
            pairs.emplace_back(&old->children[child], &node->children[child]);
    }

    for (const auto& [old, node] : pairs) {
        const auto& old_lines = old->container_source().lines;
        const auto& parsed_lines = node->container_source().lines;
        if (old_lines.size() != parsed_lines.size()) return false;
        for (std::size_t i = 0; i < old_lines.size(); ++i) {
            const auto& original = old_lines[i];
            const auto& parsed = parsed_lines[i];
            const auto owner = owner_ids.find(parsed.anchor.owner_id.v);
            if (owner == owner_ids.end() || owner->second != original.anchor.owner_id
                || parsed.anchor.part != original.anchor.part || parsed.anchor.offset != original.anchor.offset
                || parsed.text != original.text || parsed.role != original.role || parsed.lazy != original.lazy) return false;
            if (original.anchor.part != ContainerAnchorPart::Source) continue;
            const auto edit_indices = by_owner.find(original.anchor.owner_id.v);
            if (edit_indices == by_owner.end()) continue;
            for (auto edit : edit_indices->second) {
                if (document_container_source::translate_anchor(edits[edit], original.anchor.offset) != original.anchor.offset)
                    return false;
            }
        }
    }
    return true;
}

// Keep text edits compact when the parser found the same owners and syntax
// around them. A change in ownership imports the parsed fragment instead.
inline std::optional<std::vector<TextEdit>> plan_text_edits(
    const EditorDocument& document, const SourceProjectionIndex& index,
    const SourcePatch& patch, const SourcePatchPlan& plan) {
    const auto& region = plan.region;
    if (region.last - region.first != plan.fragment.blocks.size()) return std::nullopt;

    std::vector<TextEdit> edits;
    OwnerEdits by_owner;
    std::unordered_set<std::size_t> touched;
    for (const auto& change : patch.edits) {
        const auto root = index.block_at(change.range_before.start);
        auto edit = bind_source_edit(index.block(root), change);
        if (!edit) return std::nullopt;
        const auto* owner = find_document_block(document, edit->container_id);
        if (!owner || owner->has_html_source()
            || (!editable_inline_document(*owner) && !editable_raw_block_source(*owner))) return std::nullopt;
        by_owner[edit->container_id.v].push_back(edits.size());
        edits.push_back(std::move(*edit));
        touched.insert(root);
    }

    auto retained = plan.retained.begin();
    for (auto i = region.first; i < region.last; ++i) {
        const auto j = i - region.first;
        const auto unchanged = retained != plan.retained.end() && retained->before == i && retained->after == j;
        if (retained != plan.retained.end() && retained->before == i) ++retained;
        if (!touched.contains(i)) {
            if (!unchanged) return std::nullopt;
            continue;
        }
        if (!same_source_owners(document.root.children[i], plan.fragment.blocks[j], edits, by_owner))
            return std::nullopt;
    }
    return edits;
}

inline void record_operation(EditorDocument& document, std::vector<DocumentOperation>& operations,
    DocumentOperation operation) {
    operations.push_back(std::move(operation));
    if (!apply_document_operation(document, operations.back(), true)) std::terminate();
}

inline void splice_roots(EditorDocument& document, SourcePatchPlan& plan,
    std::vector<DocumentOperation>& operations) {
    auto& roots = document.root.children;
    auto& blocks = plan.fragment.blocks;
    const auto splice = [&](std::size_t old_begin, std::size_t old_end,
        std::size_t new_begin, std::size_t new_end) {
        for (auto i = old_end; i > old_begin; --i) {
            DocumentTreeEdit remove;
            remove.kind = DocumentTreeEditKind::Remove;
            remove.parent_id = document.root.id;
            remove.index = i - 1;
            remove.before = roots[i - 1];
            record_operation(document, operations, std::move(remove));
        }
        for (auto i = new_begin; i < new_end; ++i) {
            auto& node = blocks[i];
            assign_fresh_document_ids(document, node);
            DocumentTreeEdit insert;
            insert.parent_id = document.root.id;
            insert.index = old_begin + i - new_begin;
            insert.after = std::move(node);
            record_operation(document, operations, std::move(insert));
        }
    };
    auto old_end = plan.region.last;
    auto new_end = blocks.size();
    for (const auto& [old_index, new_index] : plan.retained | std::views::reverse) {
        splice(old_index + 1, old_end, new_index + 1, new_end);
        old_end = old_index;
        new_end = new_index;
    }
    splice(plan.region.first, old_end, 0, new_end);
}

} // namespace source_patch_adapter_detail

inline std::optional<SourceDocumentPatch> apply_source_document_patch(
    EditorDocument& document, const SourceProjectionIndex& index,
    std::u32string_view source, const SourcePatch& patch, SourceRange* required_window = nullptr) {
    using namespace source_patch_adapter_detail;
    if (patch.edits.empty()) return std::nullopt;

    SourceRange required;
    auto plan = plan_source_document_patch(document, index, source, patch, required);
    if (!plan) {
        if (required_window) *required_window = required;
        return std::nullopt;
    }
    auto region = plan->region;
    const auto root_count = document.root.children.size();
    const auto before_metadata = frontmatter(std::span(document.root.children).subspan(region.first, region.last - region.first));
    const auto after_metadata = frontmatter(plan->fragment.blocks);
    auto text_edits = plan_text_edits(document, index, patch, *plan);
    const auto revision = document.revision;
    std::vector<DocumentOperation> operations;
    document_edit_detail::MutationRollback rollback(document, operations, revision);

    if (text_edits) {
        document_edit_detail::NodeAllocator allocator(document);
        for (auto& edit : *text_edits) {
            auto applied = document_edit_detail::edit_block_source(document, edit.container_id, edit.range,
                std::move(edit.replacement), allocator);
            if (!applied) throw std::logic_error("source edit lost its bound leaf");
            document_edit_detail::append_source_operation(operations, std::move(*applied));
        }
    } else {
        splice_roots(document, *plan, operations);
    }
    if (before_metadata != after_metadata) {
        auto metadata = after_metadata ? from_frontmatter(after_metadata->first, after_metadata->second)
                                       : metadata_from_text(source);
        record_operation(document, operations, DocumentMetadataEdit{document.metadata, std::move(metadata)});
    }
    if (region.last == root_count && plan->fragment.trailing_line_ending != document.trailing_line_ending) {
        record_operation(document, operations,
            DocumentEndingEdit{document.trailing_line_ending, std::move(plan->fragment.trailing_line_ending)});
    }
    if (plan->append_editable_destination) {
        append_document_editable_destination(document, &operations);
        region = index.region(region.first, root_count);
    }
    if (operations.empty()) return std::nullopt;

    const auto replacement_end = document.root.children.size() - (root_count - region.last);
    auto projection = project_markdown_region_source(document, region.first, replacement_end);
    document.revision = revision + 1;
    rollback.commit();
    return SourceDocumentPatch{make_recorded_document_transaction(std::move(operations), {}, {}, revision,
        document.revision, DocumentTransactionReason::Replace), region, replacement_end, std::move(projection)};
}

namespace source_patch_adapter_detail {

// Start with the touched roots and one neighbour on each side. Only the
// parser decides whether more context is needed to close a block.
inline std::optional<DocumentTransaction> replace_window(
    EditorDocument& document, TextSelection selection, std::size_t first, std::size_t last,
    const auto& make_patch) {
    const auto count = document.root.children.size();
    SourceRange window{first ? first - 1 : 0, (std::min)(last + 2, count)};
    for (;;) {
        auto source = serialize_markdown_region_projection(document, window.start, window.end);
        SourceProjectionIndex index;
        index.reset_window(document, source, window.start, window.end);
        const auto patch = make_patch(index, source.text);
        if (!patch || patch->edits.empty() || !apply_source_patch(source.text, *patch)) return std::nullopt;

        SourceRange required;
        auto applied = apply_source_document_patch(document, index, source.text, *patch, &required);
        if (!applied) {
            if (required.empty()) return std::nullopt;
            window = {required.start, (std::min)(count, (std::max)(required.end, window.end + window.length()))};
            continue;
        }
        auto& transaction = applied->transaction;
        transaction.selection_before = selection;
        // Selection endpoints outside the reparse keep their original owner.
        const auto restore = [&](TextPosition position, std::size_t after, TextAffinity affinity) {
            const auto before = index.offset(position);
            if (!before || *before < applied->region.begin || *before > applied->region.end) return position;
            return source_projection_detail::valid_position(document, source_projection_detail::owner_position(
                applied->projection.source_maps, after - applied->region.begin, affinity));
        };
        const auto& after = patch->selection_after;
        transaction.selection_after = {restore(selection.anchor, after.anchor, after.anchor_affinity),
            restore(selection.active, after.active, after.active_affinity)};
        if (selection.selects_cells() && transaction.selection_after.anchor.container_id == selection.anchor.container_id
            && transaction.selection_after.active.container_id == selection.active.container_id)
            transaction.selection_after = selection;
        return std::move(transaction);
    }
}

} // namespace source_patch_adapter_detail

inline std::optional<DocumentTransaction> replace_markdown_ranges(
    EditorDocument& document, TextSelection selection, std::span<const SourceReplacement> replacements,
    std::span<const SerializedBlockRange> boundaries) {
    if (replacements.empty() || boundaries.empty() || boundaries.size() != document.root.children.size())
        return std::nullopt;
    const auto root_at = [&](std::size_t offset) {
        const auto next = std::ranges::upper_bound(boundaries, offset, {}, &SerializedBlockRange::begin);
        return next == boundaries.begin() ? std::size_t{} : static_cast<std::size_t>(next - boundaries.begin() - 1);
    };
    const auto first = root_at(replacements.front().range.start);
    const auto last = root_at(replacements.back().range.end);
    if (last < first) return std::nullopt;
    return source_patch_adapter_detail::replace_window(document, selection, first, last,
        [&](const SourceProjectionIndex& index, std::u32string_view text) {
            const SourceSelection local{index.offset(selection.anchor).value_or(0), index.offset(selection.active).value_or(0),
                selection.anchor.affinity, selection.active.affinity};
            return source_replacement_patch(text, boundaries[index.first_block()].begin, replacements, local);
        });
}

inline std::optional<DocumentTransaction> replace_markdown_at_caret(
    EditorDocument& document, TextSelection selection, std::u32string_view before, std::u32string_view after) {
    if (!selection.is_caret() || before == after) return std::nullopt;
    const auto path = document_block_path(document, selection.active.container_id);
    if (!path || path->empty()) return std::nullopt;
    return source_patch_adapter_detail::replace_window(document, selection, path->front(), path->front(),
        [&](const SourceProjectionIndex& index, std::u32string_view) -> std::optional<SourcePatch> {
            const auto offset = index.offset(selection.active);
            if (!offset) return std::nullopt;
            return SourcePatch{{{{*offset, *offset + before.size()}, std::u32string(after), std::u32string(before)}},
                SourceSelection::caret(*offset, selection.active.affinity), SourceSelection::caret(*offset + after.size())};
        });
}

} // namespace folia
