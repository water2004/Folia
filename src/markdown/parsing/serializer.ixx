// Canonical public serializer facade. The one action/event visitor owns
// Markdown formatting; this module preserves the established public API and
// projection types while exposing only finalized text and source maps.
export module folia.markdown.serializer;
import std;
import folia.markdown.selection;
import folia.markdown.ast;
import folia.markdown.document;
import folia.markdown.document_text;
import folia.markdown.ids;
import folia.markdown.inline_parser;
import folia.markdown.serializer_visitor;
import folia.markdown.serializer_writer;
import folia.markdown.text_edit;
import folia.markdown.source_offset_map;
import folia.markdown.utf;

export namespace folia {

// Formatting is used only for newly inserted syntax. Existing inline source
// remains character-exact, including its original destination/title spelling.
inline std::u32string serialize_link_destination(std::u32string_view destination, bool force_angle = false) {
    const auto angle = force_angle || destination.find_first_of(U" \t\r\n()<>\\") != std::u32string_view::npos;
    std::u32string result = angle ? U"<" : U"";
    for (auto c : destination) {
        if (c == U'&') { result += U"&amp;"; continue; }
        if (c == U'\n') { result += U"%0A"; continue; }
        if (c == U'\r') { result += U"%0D"; continue; }
        if (c == U'\t') { result += U"%09"; continue; }
        if (c == U'\\' || c == U'<' || c == U'>' || c == U'|') result += U'\\';
        result += c;
    }
    if (angle) result += U'>';
    return result;
}

inline std::u32string serialize_link_label(std::u32string_view label) {
    // A label may itself contain Markdown formatting and balanced brackets.
    // Escape only unmatched brackets; retain existing source escapes verbatim.
    std::vector<std::size_t> openings;
    std::vector<bool> escape(label.size(), false);
    const auto opaque = inline_link_label_opaque_ranges(label);
    auto next_opaque = std::size_t{0};
    for (std::size_t index = 0; index < label.size(); ++index) {
        if (next_opaque < opaque.size() && opaque[next_opaque].start == index) {
            index = opaque[next_opaque++].end - 1;
            continue;
        }
        if (label[index] == U'\\' && index + 1 < label.size()) { ++index; continue; }
        if (label[index] == U'|') escape[index] = true;
        if (label[index] == U'[') openings.push_back(index);
        else if (label[index] == U']') {
            if (openings.empty()) escape[index] = true;
            else openings.pop_back();
        }
    }
    for (auto index : openings) escape[index] = true;
    std::u32string result;
    for (std::size_t index = 0; index < label.size(); ++index) {
        if (escape[index]) result += U'\\';
        result += label[index];
    }
    // A trailing escape must not consume the generated closing bracket.
    std::size_t trailing = 0;
    for (auto index = label.size(); index > 0 && label[index - 1] == U'\\'; --index) ++trailing;
    if (trailing % 2 != 0) result += U'\\';
    return result;
}

inline std::u32string serialize_link_title(std::u32string_view title) {
    std::u32string result{U"\""};
    for (auto value : title) {
        if (value == U'&') { result += U"&amp;"; continue; }
        if (value == U'\r') { result += U"&#13;"; continue; }
        if (value == U'\n') { result += U"&#10;"; continue; }
        if (value == U'\\' || value == U'\"' || value == U'|') result += U'\\';
        result += value;
    }
    result += U'\"';
    return result;
}

inline std::u32string serialize_link_source(std::u32string_view destination,
    std::u32string_view label, const std::optional<std::u32string>& title = {}) {
    auto result = U"[" + serialize_link_label(label) + U"](" + serialize_link_destination(destination);
    if (title) result += U' ' + serialize_link_title(*title);
    result += U')';
    return result;
}

inline std::u32string serialize_image_source(std::u32string_view destination,
    std::u32string_view alt = {}, bool force_angle_destination = true) {
    std::u32string result = U"![";
    for (auto c : alt) {
        if (c == U'&') { result += U"&amp;"; continue; }
        if (c == U'\\' || c == U'[' || c == U']' || c == U'|') result += U'\\';
        result += c;
    }
    result += U"](" + serialize_link_destination(destination, force_angle_destination) + U")";
    return result;
}

inline std::u32string serialize_html_attribute_value(std::u32string_view value) {
    return serializer_detail::serializer_html_escape_attribute(value);
}

inline std::u32string serialize_html_link_source(std::u32string_view destination,
    std::u32string_view label_source, const std::optional<std::u32string>& title = {}) {
    auto result = U"<a href=\"" + serializer_detail::serializer_html_escape_attribute(destination) + U"\"";
    if (title) result += U" title=\"" + serializer_detail::serializer_html_escape_attribute(*title) + U"\"";
    return result + U">" + std::u32string(label_source) + U"</a>";
}

inline std::u32string serialize_html_image_source(std::u32string_view destination, std::u32string_view alt) {
    return U"<img src=\"" + serializer_detail::serializer_html_escape_attribute(destination)
        + U"\" alt=\"" + serializer_detail::serializer_html_escape_attribute(alt) + U"\">";
}

struct SerializedSourceMap {
    NodeId container_id{};
    // Index i stores the exact serialized Markdown offset for source offset i.
    // Finalized maps are compact; the writer separately owns mutable first-
    // emission-wins slots while HTML and container source is being emitted.
    SourceOffsetMap source_to_serialized;
};

using SerializedBlockRange=serializer_detail::SerializerBlockRange;

struct MarkdownSourceProjection {
    std::size_t source_length = 0;
    std::vector<SerializedSourceMap> source_maps;
    // Presentation boundaries of the requested direct blocks, not a second
    // position inside an editable owner. Used to update the source view locally.
    std::vector<SerializedBlockRange> blocks;
};

struct SerializedMarkdownProjection : MarkdownSourceProjection {
    std::u32string text;
};

inline std::optional<std::size_t> serialized_offset_for_source_position(
    MarkdownSourceProjection const& projection,
    TextPosition position) {
    for (const auto& map : projection.source_maps) {
        if (map.container_id != position.container_id || map.source_to_serialized.empty()) continue;
        const auto local = (std::min)(position.source_offset, map.source_to_serialized.size() - 1);
        return map.source_to_serialized[local];
    }
    return std::nullopt;
}

inline std::optional<TextPosition> source_position_for_serialized_offset(
    MarkdownSourceProjection const& projection,
    std::size_t serialized_offset,
    TextAffinity affinity = TextAffinity::Downstream) {
    serialized_offset = (std::min)(serialized_offset, projection.source_length);
    std::optional<TextPosition> preceding;
    std::optional<TextPosition> following;
    std::size_t preceding_offset = 0;
    std::size_t following_offset = (std::numeric_limits<std::size_t>::max)();
    for (const auto& map : projection.source_maps) {
        std::size_t local = 0;
        for (const auto projected : map.source_to_serialized) {
            const TextPosition candidate{map.container_id, local, affinity};
            if (projected == serialized_offset) return candidate;
            if (projected < serialized_offset && (!preceding || projected >= preceding_offset)) {
                preceding = candidate;
                preceding_offset = projected;
            }
            if (projected > serialized_offset && (!following || projected < following_offset)) {
                following = candidate;
                following_offset = projected;
            }
            ++local;
        }
    }
    if (affinity == TextAffinity::Upstream) return preceding ? preceding : following;
    return following ? following : preceding;
}

namespace serializer_facade_detail {

inline MarkdownSourceProjection to_source_projection(serializer_detail::SerializerEmission& emission) {
    MarkdownSourceProjection projection;
    projection.source_length = emission.source_length;
    projection.blocks = std::move(emission.blocks);
    projection.source_maps.reserve(emission.source_maps.size());
    for (auto& map : emission.source_maps) {
        SourceOffsetMap positions(map.source_to_serialized.begin(), map.source_to_serialized.end());
        // Release the writer's dense owner slots as each finalized projection
        // is transferred, instead of overlapping both complete representations.
        map.source_to_serialized = std::vector<std::size_t>{};
        projection.source_maps.push_back({map.owner, std::move(positions)});
    }
    return projection;
}

inline SerializedMarkdownProjection to_public_projection(serializer_detail::SerializerEmission emission) {
    return {to_source_projection(emission), std::move(emission.text)};
}

} // namespace serializer_facade_detail

// Serialize an already-structured Markdown fragment without treating it as a
// complete-document save. Clipboard copy and local block reparse use this path.
inline std::u32string serialize_markdown_fragment(BlockVec const& blocks,
    std::size_t begin = 0, std::size_t end = (std::numeric_limits<std::size_t>::max)()) {
    auto emission = serializer_detail::serialize_blocks(blocks, begin, end, serializer_detail::SerializerOutput::Text);
    return std::move(emission.text);
}

inline SerializedMarkdownProjection serialize_markdown_fragment_projection(
    BlockVec const& blocks, std::size_t begin=0,
    std::size_t end=(std::numeric_limits<std::size_t>::max)()) {
    return serializer_facade_detail::to_public_projection(
        serializer_detail::serialize_blocks(blocks,begin,end));
}

inline SerializedMarkdownProjection serialize_markdown_region_projection(
    const EditorDocument& document,std::size_t begin,std::size_t end) {
    auto emission=serializer_detail::serialize_blocks(document.root.children,begin,end);
    if (end==document.root.children.size()) serializer_detail::append_document_ending(emission,document);
    return serializer_facade_detail::to_public_projection(std::move(emission));
}

inline MarkdownSourceProjection project_markdown_region_source(
    const EditorDocument& document, std::size_t begin, std::size_t end) {
    using serializer_detail::SerializerOutput;
    auto emission = serializer_detail::serialize_blocks(document.root.children, begin, end, SerializerOutput::Projection);
    if (end == document.root.children.size()) serializer_detail::append_document_ending(emission, document, SerializerOutput::Projection);
    return serializer_facade_detail::to_source_projection(emission);
}

struct MarkdownSourceSlice {
    std::u32string text;
    std::optional<std::size_t> cursor;
};

// Project only the selected source owners and the branches that contain them.
// The normal serializer supplies formatting and prefix provenance. Only the
// requested caret is mapped; a long clipped owner needs no dense source map.
inline MarkdownSourceSlice serialize_markdown_slice(
    const EditorDocument& document, std::span<const TextSpan> spans,
    std::size_t source_budget, std::optional<TextPosition> cursor = {}) {
    serializer_detail::SerializerSlice slice;
    slice.source_budget = source_budget;
    for (auto const& span : spans) {
        auto path = document_block_path(document, span.container_id);
        if (!path || path->empty()) continue;
        auto const* node = &document.root;
        for (auto step : *path) {
            auto [entry, inserted] = slice.branches.try_emplace(&node->children, SourceRange{step, step + 1});
            if (!inserted) {
                entry->second.start = (std::min)(entry->second.start, step);
                entry->second.end = (std::max)(entry->second.end, step + 1);
            }
            node = &node->children[step];
        }
        slice.sources.emplace(span.container_id.v, span.source_range);
    }
    if (slice.sources.empty()) return {};

    auto range_for = [&](BlockNode const& node) {
        const auto branch = slice.branches.find(&node.children);
        return branch != slice.branches.end() ? branch->second : SourceRange{};
    };
    struct Frame { const BlockNode* node; SourceRange children; std::size_t begin; };
    std::vector<Frame> pending{{&document.root, range_for(document.root), 0}};
    slice.anchors.push_back(document.root.id);
    while (!pending.empty()) {
        auto& frame = pending.back();
        if (frame.children.empty()) {
            if (frame.node->has_container_source()) {
                slice.anchor_ranges.emplace(frame.node->id.v, SourceRange{frame.begin, slice.anchors.size()});
            }
            pending.pop_back();
            continue;
        }
        const auto& child = frame.node->children[frame.children.start++];
        pending.push_back({&child, range_for(child), slice.anchors.size()});
        slice.anchors.push_back(child.id);
    }

    serializer_detail::SerializerActionVisitor visitor(&slice);
    visitor.serialize(document.root.children);
    serializer_detail::SerializerPlanArena arena;
    serializer_detail::SerializerLinePlanner planner(visitor.writer(), arena);
    const auto lines = planner.build();
    auto result = serializer_detail::emit_serializer_lines(arena, lines, visitor.writer().events(),
        serializer_detail::SerializerOutput::Text, cursor);
    if (!spans.empty() && !document.cached_editable_order.empty()
        && spans.back().container_id == document.cached_editable_order.back()) {
        if (auto text = document_editable_text_view(document, spans.back().container_id);
            text && spans.back().source_range.end == text->size()) {
            serializer_detail::append_document_ending(result, document);
        }
    }
    return {std::move(result.text), result.cursor};
}

inline SerializedMarkdownProjection serialize_markdown_projection(
    EditorDocument const& document) {
    return serializer_facade_detail::to_public_projection(
        serializer_detail::serialize_document(document));
}

inline std::u32string serialize_markdown_cps(EditorDocument const& document) {
    return serializer_detail::serialize_document(document, serializer_detail::SerializerOutput::Text).text;
}

inline std::string serialize_markdown(EditorDocument const& document) {
    return cps_to_utf8(serialize_markdown_cps(document));
}

// Retain only direct block boundaries from a snapshot. External Markdown
// changes can then be localized without keeping a second copy of the text.
inline std::string serialize_markdown_with_boundaries(
    const EditorDocument& document, std::vector<SerializedBlockRange>& boundaries) {
    auto emission = serializer_detail::serialize_document(document, serializer_detail::SerializerOutput::Text);
    boundaries = std::move(emission.blocks);
    return cps_to_utf8(emission.text);
}

// A freshly loaded document may have no captured boundaries. Stop after
// planning its lines, before emitting any text or per-character cursor maps.
inline std::vector<SerializedBlockRange> markdown_block_boundaries(const EditorDocument& document) {
    serializer_detail::SerializerActionVisitor visitor;
    visitor.serialize(document.root.children);
    serializer_detail::SerializerPlanArena arena;
    serializer_detail::SerializerLinePlanner planner(visitor.writer(), arena);
    planner.build();
    std::vector<SerializedBlockRange> result;
    result.reserve(document.root.children.size());
    auto remaining = planner.block_ranges();
    for (const auto& root : document.root.children) {
        const auto found = std::ranges::find(remaining, root.id, &SerializedBlockRange::owner);
        if (found == remaining.end()) throw std::logic_error("missing Markdown block boundary");
        result.push_back(*found);
        remaining = remaining.subspan(static_cast<std::size_t>(found - remaining.begin()) + 1);
    }
    return result;
}

} // namespace folia
