// Recognize the affected region in the edited input and identify its
// unchanged blocks. The plan owns parsed nodes, never a regenerated string.
export module folia.core.source_patch_plan;
import std;
import folia.markdown.ast;
import folia.markdown.block_tree;
import folia.markdown.dialect;
import folia.markdown.document;
import folia.markdown.inline_cst;
import folia.markdown.inline_document;
import folia.markdown.parser;
import folia.markdown.text_edit;
import folia.core.document_edit_primitives;
import folia.core.document_references;
import folia.core.source_patch;
import folia.core.source_projection;

export namespace folia {

struct RetainedSourceBlock {
    std::size_t before;
    std::size_t after;
};

struct SourcePatchPlan {
    SourceProjectionRegion region;
    ParsedBlockFragment fragment;
    std::vector<RetainedSourceBlock> retained;
    bool append_editable_destination = false;
};

namespace source_patch_plan_detail {

inline std::vector<LinkDefinitionData> definitions(std::span<const BlockNode> roots) {
    std::vector<LinkDefinitionData> result;
    for (const auto& root : roots) walk_blocks(root, [&](const BlockNode& block) {
        if (const auto& definition = block.atomic_special().reference_definition) result.push_back(*definition);
    });
    return result;
}

// Source-identical blocks can acquire different inline semantics when a
// reference definition changes outside them.
inline bool same_semantics(const BlockNode& before, const BlockNode& after) {
    std::vector<std::pair<const BlockNode*, const BlockNode*>> blocks{{&before, &after}};
    while (!blocks.empty()) {
        const auto [old, node] = blocks.back();
        blocks.pop_back();
        const auto& old_inlines = old->inline_content();
        const auto& new_inlines = node->inline_content();
        if (old->kind != node->kind || old->children.size() != node->children.size()
            || old_inlines.syntax_mode != new_inlines.syntax_mode
            || old_inlines.tree.nodes.size() != new_inlines.tree.nodes.size()) return false;
        std::vector<std::pair<const InlineCstNode*, const InlineCstNode*>> nodes;
        for (std::size_t i = 0; i < old_inlines.tree.nodes.size(); ++i)
            nodes.emplace_back(&old_inlines.tree.nodes[i], &new_inlines.tree.nodes[i]);
        while (!nodes.empty()) {
            const auto [left, right] = nodes.back();
            nodes.pop_back();
            if (left->kind != right->kind || left->status != right->status || left->range != right->range
                || left->semantics() != right->semantics() || left->delimiter_ranges() != right->delimiter_ranges()
                || left->children.size() != right->children.size()) return false;
            for (std::size_t i = 0; i < left->children.size(); ++i)
                nodes.emplace_back(&left->children[i], &right->children[i]);
        }
        for (std::size_t i = 0; i < old->children.size(); ++i)
            blocks.emplace_back(&old->children[i], &node->children[i]);
    }
    return true;
}

inline std::size_t shifted(std::size_t offset, std::ptrdiff_t delta) {
    return static_cast<std::size_t>(static_cast<std::ptrdiff_t>(offset) + delta);
}

// Raw source outside the edit ranges is already known to be identical. Match
// those intervals to the parser's boundaries to keep their existing IDs.
inline std::vector<RetainedSourceBlock> retained_blocks(
    const BlockVec& roots, const SourceProjectionIndex& index, const SourcePatch& patch,
    const SourceProjectionRegion& region, const ParsedBlockFragment& fragment) {
    std::vector<RetainedSourceBlock> retained;
    auto next_edit = patch.edits.rbegin();
    auto next_block = fragment.block_sources.begin();
    std::ptrdiff_t delta = 0;
    for (auto i = region.first; i < region.last; ++i) {
        const auto& old = index.block(i);
        while (next_edit != patch.edits.rend() && next_edit->range_before.end <= old.begin) {
            delta += static_cast<std::ptrdiff_t>(next_edit->inserted.size())
                - static_cast<std::ptrdiff_t>(next_edit->removed.size());
            ++next_edit;
        }
        if (next_edit != patch.edits.rend() && next_edit->range_before.start < old.end) continue;

        const auto begin = shifted(old.begin - region.begin, delta);
        const auto end = shifted(old.end - region.begin, delta);
        next_block = std::ranges::lower_bound(next_block, fragment.block_sources.end(), begin, {}, &SourceRange::start);
        for (auto candidate = next_block; candidate != fragment.block_sources.end() && candidate->start == begin; ++candidate) {
            if (candidate->end != end) continue;
            const auto j = static_cast<std::size_t>(candidate - fragment.block_sources.begin());
            if (roots[i].separator_before != fragment.blocks[j].separator_before
                || !same_semantics(roots[i], fragment.blocks[j])) continue;
            retained.push_back({i, j});
            next_block = std::next(candidate);
            break;
        }
    }
    return retained;
}

inline bool has_editable_owner(const EditorDocument& document, const SourcePatchPlan& plan) {
    if (std::ranges::any_of(plan.fragment.blocks, [](const BlockNode& block) {
        return document_edit_detail::first_editable_position(block).has_value();
    })) return true;
    // Order endpoints suffice: every edited root is in one contiguous region.
    const auto& owners = document.cached_editable_order;
    if (owners.empty()) return false;
    return std::ranges::any_of(std::array{owners.front(), owners.back()}, [&](NodeId owner) {
        const auto path = document_block_path(document, owner);
        return path && !path->empty() && (path->front() < plan.region.first || path->front() >= plan.region.last);
    });
}

} // namespace source_patch_plan_detail

// If a bounded projection omits required context, report the enlarged range
// of direct roots to the caller before any document operation is applied.
inline std::optional<SourcePatchPlan> plan_source_document_patch(
    const EditorDocument& document, const SourceProjectionIndex& index,
    std::u32string_view source, const SourcePatch& patch, SourceRange& required) {
    using namespace source_patch_plan_detail;
    const auto first_touched = index.block_at(patch.edits.back().range_before.start);
    const auto last_touched = index.block_at(patch.edits.front().range_before.end);
    const auto& roots = document.root.children;
    const auto count = roots.size();
    const auto delta = source_patch_delta(patch);
    auto first = first_touched ? first_touched - 1 : 0;
    auto last = (std::min)(last_touched + 2, count);

    const auto is_projected = [&](std::size_t i) { return i >= index.first_block() && i < index.end_block(); };
    const auto blank = [&](std::size_t i) {
        if (is_projected(i) && index.block(i).begin == index.block(i).end) return true;
        const auto& node = roots[i];
        return node.kind == BlockKind::Paragraph
            && node.inline_content().source.find_first_not_of(U" \t\r\n") == std::u32string::npos;
    };
    const auto starts_line = [&](std::size_t i, std::ptrdiff_t displacement) {
        if (is_projected(i) && index.block(i).begin) {
            const auto before = source[shifted(index.block(i).begin, displacement) - 1];
            return before == U'\r' || before == U'\n';
        }
        const auto separator = roots[i].separator_before.view();
        return !separator || separator->ends_with(U'\r') || separator->ends_with(U'\n');
    };

    // Blank runs depend on both neighbours. A block's opening also depends
    // on any preceding syntax on the same physical line.
    while (first && (blank(first) || !starts_line(first, 0))) --first;

    SourcePatchPlan plan;
    for (;;) {
        while (last < count && (blank(last - 1) || !starts_line(last, delta))) ++last;
        if (first < index.first_block() || last > index.end_block()) {
            required = {first, last};
            return std::nullopt;
        }
        plan.region = index.region(first, last);
        const auto edited_end = shifted(plan.region.end, delta);
        const auto fragment = source.substr(plan.region.begin, edited_end - plan.region.begin);
        auto dialect = document.dialect;
        if (first) dialect.frontmatter = {false, false, false};
        auto reference = [&](const std::string& label, bool before) -> std::optional<InlineLinkDef> {
            for (const auto& binding : document_reference_bindings(document, label)) {
                const auto path = document_block_path(document, binding.owner);
                if (path && !path->empty() && (before ? path->front() < first : path->front() >= last))
                    return binding.syntax->target;
            }
            return std::nullopt;
        };
        plan.fragment = parse_block_fragment(fragment, dialect,
            [&](const std::string& label) { return reference(label, true); },
            [&](const std::string& label) { return reference(label, false); });

        if ((first || last != count)
            && definitions(std::span(roots).subspan(first, last - first)) != definitions(plan.fragment.blocks)) {
            first = 0;
            last = count;
            continue;
        }
        if (last == count) break;

        // The final old root is outside the edits. A matching physical range
        // proves the parser reached it with the same block boundary and left
        // no source detached as a document ending in this interior region.
        const auto& tail = index.block(last - 1);
        const SourceRange expected{shifted(tail.begin - plan.region.begin, delta), fragment.size()};
        if (!plan.fragment.blocks.empty() && plan.fragment.block_sources.back() == expected
            && plan.fragment.blocks.back().kind == roots[last - 1].kind) break;

        last += (std::min)(last - first, count - last);
    }

    if (!plan.fragment.blocks.empty())
        plan.fragment.blocks.front().separator_before = roots[first].separator_before;
    plan.append_editable_destination = !has_editable_owner(document, plan);
    if (plan.append_editable_destination && index.end_block() < count) {
        required = {first, count};
        return std::nullopt;
    }
    plan.retained = retained_blocks(roots, index, patch, plan.region, plan.fragment);
    return plan;
}

} // namespace folia
