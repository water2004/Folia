#include "pch.h"
#include "editor/session/EditorSession.h"
import folia.core.document_content_context;
import folia.core.document_input_syntax;
import folia.core.source_style;
import folia.markdown.block_source;
import folia.markdown.dialect;
import folia.markdown.document_text;
import folia.markdown.utf;

namespace winrt::Folia {
namespace {
using namespace folia::completion;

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

Structure raw_structure(folia::BlockNode const& block, std::size_t offset) {
    Structure shape{block.kind == folia::BlockKind::MathBlock ? Block::Math : Block::Code};
    auto const& source = block.block_source.source();
    auto const& tree = block.block_source.tree();
    if (auto close = folia::block_source_marker_range(block.block_source, folia::BlockSourceTokenKind::ClosingMarker)) {
        if (offset >= close->end) return {};
        shape.closing = source.substr(close->start, close->length());
    }
    if (auto open = folia::block_source_marker_range(block.block_source, folia::BlockSourceTokenKind::OpeningMarker)) {
        if (offset <= open->start) return {};
        const auto line = std::u32string_view(source).substr(0, max_context_bytes).find_first_of(U"\r\n");
        shape.opening_line = offset <= line;
        if (shape.closing.empty()) {
            auto marker = source.substr(open->start, open->length());
            shape.closing = marker == U"\\[" ? U"\\]" : std::move(marker);
        }
    }
    shape.empty_body = tree.content.size() <= max_line_tail &&
        tree.content.find_first_not_of(U" \t\r\n") == tree.content.npos;
    return shape;
}

Structure rendered_structure(folia::EditorDocument const& document, folia::BlockNode const& block,
    folia::TextPosition caret) {
    Structure result;
    using folia::BlockKind;
    if (block.kind == BlockKind::MathBlock || block.kind == BlockKind::CodeBlock)
        result = raw_structure(block, caret.source_offset);
    else if (block.kind == BlockKind::Heading || block.kind == BlockKind::CalloutTitle) result.block = Block::Heading;
    else if (block.kind == BlockKind::TableCell) result.block = Block::Cell;
    else if (auto opening = pending_opening(block.inline_content().source, caret.source_offset, document.dialect))
        result = std::move(*opening);
    else if (folia::document_content_context_at(document, caret) == folia::DocumentContentContext::Math) {
        result.block = Block::Math;
        result.inline_only = true;
    }
    auto owner = block.id;
    while (result.depth < max_line_tail) {
        const auto locator = document.cached_block_locators.find(owner.v);
        if (locator == document.cached_block_locators.end()) break;
        owner = locator->second.parent_id;
        const auto* parent = folia::find_document_block(document, owner);
        if (!parent || parent->kind == BlockKind::Document) break;
        ++result.depth;
        if (result.block != Block::Prose) continue;
        if (parent->kind == BlockKind::ListItem || parent->kind == BlockKind::TaskListItem) result.block = Block::List;
        if (parent->kind == BlockKind::BlockQuote || parent->kind == BlockKind::Callout) result.block = Block::Quote;
    }
    return result;
}

Structure source_structure(folia::SourceLine const& line, std::size_t offset) {
    Structure result;
    if (!line.state_before.in_fence())
        if (auto opening = pending_opening(line.text, offset, folia::default_dialect())) return *opening;
    if (line.state_before.in_fence() || line.state_after.in_fence()) {
        result.block = Block::Code;
        result.opening_line = !line.state_before.in_fence();
        auto const& fence = line.state_before.in_fence() ? line.state_before : line.state_after;
        result.closing.assign((std::min)(fence.fence_length, max_line_tail), fence.fence_character);
    } else if (std::ranges::any_of(line.styles, [offset](auto const& span) {
        return span.kind == folia::SourceSyntaxKind::Math && span.range.start <= offset && offset <= span.range.end;
    })) {
        result.block = Block::Math;
        result.inline_only = true;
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

void add_structure(Context& context) {
    static constexpr std::array labels{"paragraph", "heading", "list item", "quotation", "table cell", "code block", "math"};
    auto const& structure = context.structure;
    if (structure.block == Block::Prose && !structure.depth) return;
    std::string text = labels.at(static_cast<std::size_t>(structure.block));
    if (structure.depth) text += ", nested in " + std::to_string(structure.depth) + " containers";
    if (!structure.closing.empty()) text += "\nClosing marker: " + excerpt(structure.closing, 128);
    context.references.push_back({ReferenceKind::Related, "Markdown structure at the cursor:", std::move(text)});
}
}

std::optional<Context> EditorSession::CaptureCompletionContext(Budget budget) const {
    const auto selection = Selection();
    if (!selection.is_caret()) return {};
    if (auto editor = core_->editor.source_editor()) {
        const auto offset = editor->selection().active;
        auto const& lines = editor->lines();
        auto found = std::ranges::upper_bound(lines, offset, {}, &folia::SourceLine::source_start);
        if (found == lines.begin()) return {};
        --found;
        if (found->id != selection.active.container_id) {
            if (found == lines.begin() || (found - 1)->id != selection.active.container_id) return {};
            --found;
        }
        auto context = capture(editor->source(), found->source_start + selection.active.source_offset,
            {}, budget, {}, "\n", source_structure(*found, selection.active.source_offset));
        add_structure(context);
        return context;
    }

    auto const& document = core_->editor.document();
    const auto* block = folia::find_document_block(document, selection.active.container_id);
    if (!block) return {};
    auto source = folia::editable_block_text_view(*block);
    if (!source || *source == U"\ufffc") return {};
    auto structure = rendered_structure(document, *block, selection.active);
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
    auto context = capture(*source, selection.active.source_offset, preceding, budget, following, "\n\n", std::move(structure));
    add_structure(context);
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
