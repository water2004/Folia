#include "pch.h"
#include "editor/session/EditorSession.h"
import folia.core.document_input_syntax;
import folia.markdown.block_source;
import folia.markdown.dialect;
import folia.markdown.document_text;
import folia.markdown.inline_cst;
import folia.markdown.inline_document;
import folia.markdown.utf;

namespace winrt::Folia {
namespace {
using namespace folia::completion;

struct SyntaxPosition {
    Structure structure;
    std::u32string_view prefix;
};

std::optional<Structure> pending_opening(std::u32string_view line, std::size_t offset,
    folia::MarkdownDialect const& dialect) {
    if (offset != line.size() || line.size() > max_line_tail || line.find_first_of(U"\r\n") != line.npos) return {};
    using namespace folia::document_input_rules::detail;
    if (auto opening = recognize_raw_block_opening(line, dialect)) {
        const auto last_line = std::u32string_view(opening->source).substr(opening->source.rfind(U'\n') + 1);
        return Structure{opening->block_kind == folia::BlockKind::MathBlock ? Block::Math : Block::Code,
            0, true, true, trim_horizontal(last_line)};
    }
    return {};
}

SyntaxPosition raw_structure(folia::BlockNode const& block, std::size_t offset) {
    Structure shape{block.kind == folia::BlockKind::MathBlock ? Block::Math : Block::Code};
    auto const& source = block.block_source.source();
    auto const& tree = block.block_source.tree();
    if (auto close = folia::block_source_marker_range(block.block_source, folia::BlockSourceTokenKind::ClosingMarker)) {
        if (offset > close->start) return {};
        shape.closing = source.substr(close->start, close->length());
        shape.closing_present = true;
    }
    if (auto open = folia::block_source_marker_range(block.block_source, folia::BlockSourceTokenKind::OpeningMarker)) {
        if (offset < open->end) return {};
        const auto line = std::u32string_view(source).substr(0, max_context_bytes).find_first_of(U"\r\n");
        shape.opening_line = offset <= line && (!folia::block_source_has_math_delimiters(block.block_source)
            || std::u32string_view(source).substr(open->end, offset - open->end).find_first_not_of(U" \t") == source.npos);
        if (shape.closing.empty()) {
            auto marker = source.substr(open->start, open->length());
            shape.closing = marker == U"\\[" ? U"\\]" : std::move(marker);
        }
    }
    shape.empty_body = tree.content.size() <= max_line_tail &&
        tree.content.find_first_not_of(U" \t\r\n") == tree.content.npos;
    const auto body = folia::block_source_content_range(block.block_source);
    const auto prefix = shape.block == Block::Math && offset >= body.start
        ? std::u32string_view(source).substr(body.start, offset - body.start) : std::u32string_view{};
    return {std::move(shape), prefix};
}

std::optional<SyntaxPosition> inline_math_structure(folia::InlineCstNodes const& nodes,
    std::u32string_view source, std::size_t offset) {
    for (auto const& node : nodes) {
        if (node.range.start > offset) break;
        if (!node.range.covers(offset)) continue;
        if (auto math = inline_math_structure(node.children, source, offset)) return math;
        if (node.kind != folia::InlineCstKind::InlineMath && node.kind != folia::InlineCstKind::Incomplete) continue;
        const auto* ranges = node.stored_delimiters();
        if (!ranges || !ranges->content.covers(offset)) continue;
        const auto opening = source.substr(ranges->opening.start, ranges->opening.length());
        if (opening != U"$" && opening != U"\\(") continue;
        return SyntaxPosition{{.block = Block::Math, .closing = opening == U"$" ? U"$" : U"\\)",
            .inline_only = true, .closing_present = ranges->closing.has_value()},
            source.substr(ranges->content.start, offset - ranges->content.start)};
    }
    return {};
}

SyntaxPosition document_structure(folia::EditorDocument const& document, folia::BlockNode const& block,
    folia::TextPosition caret) {
    SyntaxPosition result;
    auto& structure = result.structure;
    using folia::BlockKind;
    if (block.kind == BlockKind::MathBlock || block.kind == BlockKind::CodeBlock)
        result = raw_structure(block, caret.source_offset);
    else if (auto opening = block.kind == BlockKind::Paragraph
        ? pending_opening(block.inline_content().source, caret.source_offset, document.dialect) : std::nullopt)
        structure = std::move(*opening);
    else if (auto math = inline_math_structure(block.inline_content().tree.nodes,
        block.inline_content().source, caret.source_offset)) result = std::move(*math);
    else if (block.kind == BlockKind::Heading || block.kind == BlockKind::CalloutTitle) structure.block = Block::Heading;
    else if (block.kind == BlockKind::TableCell) structure.block = Block::Cell;
    auto owner = block.id;
    while (structure.depth < max_line_tail) {
        const auto locator = document.cached_block_locators.find(owner.v);
        if (locator == document.cached_block_locators.end()) break;
        owner = locator->second.parent_id;
        const auto* parent = folia::find_document_block(document, owner);
        if (!parent || parent->kind == BlockKind::Document) break;
        ++structure.depth;
        if (structure.block != Block::Prose) continue;
        if (parent->kind == BlockKind::ListItem || parent->kind == BlockKind::TaskListItem) structure.block = Block::List;
        if (parent->kind == BlockKind::BlockQuote || parent->kind == BlockKind::Callout) structure.block = Block::Quote;
    }
    return result;
}

std::string excerpt(std::u32string_view text, std::size_t limit) {
    auto result = folia::cps_to_utf8(text.substr(0, (std::min)(text.size(), limit)));
    if (result.size() > limit) {
        auto end = limit;
        while ((static_cast<unsigned char>(result[end]) & 0xc0) == 0x80) --end;
        result.resize(end);
    }
    return result;
}

void capture_syntax_prefix(Context& context, std::u32string_view prefix) {
    if (prefix.empty()) return;
    const auto count = std::ranges::count_if(context.prefix, [](unsigned char byte) { return (byte & 0xc0) != 0x80; });
    context.syntax_prefix = prefix.substr(prefix.size() - (std::min)(prefix.size(), static_cast<std::size_t>(count)));
}
}

std::optional<Context> EditorSession::CaptureCompletionContext(Budget budget) const {
    const auto selection = Selection();
    if (!selection.is_caret()) return {};
    auto const& document = core_->editor.document();
    if (auto editor = core_->editor.source_editor()) {
        const auto offset = editor->selection().active;
        SyntaxPosition syntax;
        if (auto position = core_->editor.document_position_at_source_offset(offset, selection.active.affinity)) {
            if (auto const* block = folia::find_document_block(document, position->container_id))
                syntax = document_structure(document, *block, *position);
        }
        auto context = capture(editor->source(), offset, {}, budget, {}, "\n", std::move(syntax.structure));
        capture_syntax_prefix(context, syntax.prefix);
        return context;
    }

    const auto* block = folia::find_document_block(document, selection.active.container_id);
    if (!block) return {};
    auto source = folia::editable_block_text_view(*block);
    if (!source || *source == U"\ufffc") return {};
    auto syntax = document_structure(document, *block, selection.active);
    std::vector<std::u32string_view> preceding, following;
    std::optional<std::string> heading;
    if (const auto active = document.cached_editable_index.find(block->id.v); active != document.cached_editable_index.end()) {
        auto const& order = document.cached_editable_order;
        auto remaining = (std::min)(budget.context_bytes, max_context_bytes);
        for (auto i = active->second; i > 0 && remaining > 2;) {
            const auto* neighbor = folia::find_document_block(document, order[--i]);
            const auto text = neighbor ? folia::editable_block_text_view(*neighbor) : std::nullopt;
            if (text) {
                preceding.push_back(*text);
                if (!heading && neighbor->kind == folia::BlockKind::Heading) heading = excerpt(*text, 256);
                remaining -= (std::min)(text->size(), remaining - 2) + 2;
            } else remaining -= 2;
        }
        std::ranges::reverse(preceding);
        remaining = (std::min)(budget.context_bytes, max_context_bytes);
        for (auto i = active->second + 1; i < order.size() && remaining > 2; ++i) {
            const auto* neighbor = folia::find_document_block(document, order[i]);
            const auto text = neighbor ? folia::editable_block_text_view(*neighbor) : std::nullopt;
            if (text) {
                following.push_back(*text);
                remaining -= (std::min)(text->size(), remaining - 2) + 2;
            } else remaining -= 2;
        }
    }
    auto context = capture(*source, selection.active.source_offset, preceding, budget, following, "\n\n", std::move(syntax.structure));
    capture_syntax_prefix(context, syntax.prefix);
    if (heading && !heading->empty())
        context.references.push_back({ReferenceKind::Document, "Current section:", std::move(*heading)});
    for (auto edit : core_->completionEdits) {
        if (edit.container_id == block->id) continue;
        const auto text = folia::document_editable_text_view(document, edit.container_id);
        if (!text || *text == U"\ufffc") continue;
        const auto offset = (std::min)(edit.source_offset, text->size());
        auto fragment = excerpt(text->substr(offset - (std::min)(offset, std::size_t{32})), 512);
        if (fragment.empty() || context.prefix.contains(fragment) || context.suffix.contains(fragment)) continue;
        context.references.push_back({ReferenceKind::RecentEdit, "Recently edited in the current document:", std::move(fragment)});
    }
    return context;
}

std::vector<std::string> EditorSession::CompletionExcerpts(std::size_t limit) const {
    std::vector<std::string> excerpts;
    auto add = [&](std::u32string_view text) {
        auto fragment = excerpt(text, (std::min)(limit, std::size_t{1024}));
        if (fragment.find_first_not_of(" \t\r\n") != fragment.npos && fragment != "\xef\xbf\xbc") {
            limit -= fragment.size();
            excerpts.push_back(std::move(fragment));
        }
    };
    if (auto source = core_->editor.source_editor()) {
        auto const& lines = source->lines();
        for (std::size_t i = 0; i < lines.size() && i < 128 && limit > 0; ++i) add(lines[i].text);
    } else {
        auto const& document = core_->editor.document();
        auto const& order = document.cached_editable_order;
        for (std::size_t i = 0; i < order.size() && i < 128 && limit > 0; ++i)
            if (auto text = folia::document_editable_text_view(document, order[i])) add(*text);
    }
    return excerpts;
}

void EditorSession::RecordCompletionEdits(folia::EditorDocumentChange const& change) {
    auto remember = [&](folia::TextPosition edit) {
        auto& recent = core_->completionEdits;
        std::erase_if(recent, [&](auto const& old) { return old.container_id == edit.container_id; });
        recent.insert(recent.begin(), edit);
        if (recent.size() > 8) recent.pop_back();
    };
    for (auto id : change.structural_anchors) remember({id});
    for (auto const& operation : change.text_operations) {
        auto const& edit = change.forward ? operation.forward : operation.inverse;
        remember({edit.container_id, edit.range.start});
    }
}
}
