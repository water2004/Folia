#include "pch.h"
#include "editor/session/EditorSession.h"
import folia.core.document_content_context;
import folia.core.document_input_syntax;
import folia.core.table_selection;
import folia.markdown.block_source;
import folia.markdown.document_text;
import folia.markdown.inline_document;
import folia.markdown.serializer;
import folia.markdown.utf;

namespace winrt::Folia {
namespace {
using namespace folia::completion;

Structure structure_at(folia::EditorDocument const& document, folia::TextPosition caret) {
    const auto path = folia::document_block_path(document, caret.container_id);
    if (!path || path->empty()) return {};
    using folia::BlockKind;
    Structure result{.depth = path->size() - 1};
    const auto* block = &document.root;
    for (auto index : *path) {
        block = &block->children[index];
        switch (block->kind) {
            case BlockKind::BlockQuote:
            case BlockKind::Callout: result.block = Block::Quote; break;
            case BlockKind::ListItem:
            case BlockKind::TaskListItem: result.block = Block::List; break;
            case BlockKind::Heading:
            case BlockKind::CalloutTitle: result.block = Block::Heading; break;
            case BlockKind::TableCell: result.block = Block::Cell; break;
            default: break;
        }
    }
    switch (folia::document_content_context_at(document, caret)) {
        case folia::DocumentContentContext::Math: result.block = Block::Math; break;
        case folia::DocumentContentContext::Code: result.block = Block::Code; break;
        default: break;
    }
    result.has_fence = result.block == Block::Math || result.block == Block::Code;
    if (folia::editable_raw_block_source(*block)) {
        const auto& raw = block->block_source;
        const auto opening = folia::block_source_marker_range(raw, folia::BlockSourceTokenKind::OpeningMarker);
        result.starts_fenced_body = opening && caret.source_offset >= opening->end
            && caret.source_offset <= folia::block_source_content_range(raw).start;
    } else if (block->kind == BlockKind::Paragraph) {
        // A freshly typed display opener stays in a paragraph until its closer
        // exists. Use the same marker recognition as the editor's block input.
        const auto& source = block->inline_content().source;
        if (caret.source_offset == source.size()
            && folia::document_input_rules::detail::recognize_display_math_opening(source, document.dialect)) {
            result.block = Block::Math;
            result.has_fence = true;
            result.starts_fenced_body = true;
        }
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

folia::MarkdownSourceSlice project_context(folia::EditorDocument const& document,
    folia::TextPosition caret, std::u32string_view source, std::size_t limit) {
    const auto local = (std::min)(caret.source_offset, source.size());
    const auto before = (std::min)(local, limit);
    const auto after = (std::min)(source.size() - local, limit);
    std::vector<folia::TextSpan> spans;
    auto const& order = document.cached_editable_order;
    const auto index = folia::document_editable_order_position(document, caret.container_id);
    if (index) {
        auto room = limit - before;
        for (auto at = *index; at > 0 && room > 2;) {
            const auto id = order[--at];
            const auto text = folia::document_editable_text_view(document, id);
            if (!text) continue;
            const auto take = (std::min)(room - 2, text->size());
            spans.push_back({id, {text->size() - take, text->size()}});
            room -= take + 2;
        }
        std::ranges::reverse(spans);
    }
    spans.push_back({caret.container_id, {local - before, local + after}});
    if (index) {
        auto room = limit - after;
        for (auto at = *index + 1; at < order.size() && room > 2; ++at) {
            const auto id = order[at];
            const auto text = folia::document_editable_text_view(document, id);
            if (!text) continue;
            const auto take = (std::min)(room - 2, text->size());
            spans.push_back({id, {0, take}});
            room -= take + 2;
        }
    }
    return folia::serialize_markdown_slice(document, spans, limit, caret);
}

// A physical pipe separates cells unless it is escaped in the Markdown row.
std::size_t table_cell_continuation(std::u32string_view left, std::u32string_view proposal) {
    const auto first = left.find_last_not_of(U'\\');
    bool escaped = (left.size() - (first == left.npos ? 0 : first + 1)) % 2 != 0;
    for (std::size_t index = 0; index < proposal.size(); ++index) {
        const auto c = proposal[index];
        if (c == U'\r' || c == U'\n' || (c == U'|' && !escaped)) return index;
        escaped = c == U'\\' && !escaped;
    }
    return proposal.size();
}
}

std::optional<Context> EditorSession::CaptureCompletionContext(Budget budget) const {
    const auto selection = Selection();
    if (!selection.is_caret()) return {};
    const auto& document = core_->editor.document();
    auto caret = std::optional{selection.active};
    folia::MarkdownSourceSlice projection;
    std::u32string_view source;
    std::size_t offset;
    if (const auto* sourceEditor = core_->editor.source_editor()) {
        source = sourceEditor->source();
        offset = sourceEditor->selection().active;
        caret = core_->editor.document_position_at_source_offset(offset, selection.active.affinity);
    } else {
        const auto text = folia::document_editable_text_view(document, selection.active.container_id);
        if (!text || *text == U"\ufffc") return {};
        projection = project_context(document, selection.active, *text, (std::min)(budget.context_bytes, max_context_bytes));
        if (!projection.cursor) return {};
        source = projection.text;
        offset = *projection.cursor;
    }
    auto context = capture(source, offset, budget, caret ? structure_at(document, *caret) : Structure{});
    for (auto edit : core_->completionEdits) {
        if (caret && edit.container_id == caret->container_id) continue;
        const auto text = folia::document_editable_text_view(document, edit.container_id);
        if (!text || *text == U"\ufffc") continue;
        const auto at = (std::min)(edit.source_offset, text->size());
        const auto begin = at - (std::min)(at, std::size_t{32});
        const folia::TextSpan span{edit.container_id, {begin, (std::min)(text->size(), begin + 512)}};
        auto fragment = excerpt(folia::serialize_markdown_slice(document, {&span, 1}, 512).text, 512);
        if (fragment.empty() || context.prefix.contains(fragment) || context.suffix.contains(fragment)) continue;
        context.references.push_back({ReferenceKind::RecentEdit, "Recently edited in the current document:", std::move(fragment)});
    }
    return context;
}

Edit EditorSession::ClipCompletionEdit(Edit edit) const {
    if (core_->editor.source_editor()) return edit;
    const auto caret = Selection().active;
    const auto& document = core_->editor.document();
    const auto* block = folia::find_document_block(document, caret.container_id);
    if (!block || folia::document_table_cell_is_computed(document, caret.container_id)) return {};
    const auto text = folia::editable_block_text_view(*block);
    if (!text || caret.source_offset > text->size()) return {};

    if (block->kind == folia::BlockKind::TableCell && block->inline_content().syntax_mode != folia::InlineSyntaxMode::HtmlText) {
        const auto end = table_cell_continuation(text->substr(0, caret.source_offset), edit.after);
        if (end != edit.after.size()) edit = prefix_edit(edit, end);
    }
    const auto right = text->substr(caret.source_offset);
    const auto shared = std::ranges::mismatch(edit.before, right).in1 - edit.before.begin();
    edit.before.resize(static_cast<std::size_t>(shared));
    if (edit.before.empty() && edit.after.find_first_not_of(U" \t\r\n") == edit.after.npos) return {};
    return edit;
}

std::optional<std::u32string> EditorSession::CompletionSearchSource(std::size_t characterLimit) const {
    if (auto source = core_->editor.source_editor()) {
        if (source->source().size() > characterLimit) return {};
        return source->source();
    }
    auto const& document = core_->editor.document();
    auto const& order = document.cached_editable_order;
    if (order.size() > characterLimit) return {};
    std::vector<folia::TextSpan> spans;
    std::size_t remaining = characterLimit;
    for (auto id : order) {
        auto text = folia::document_editable_text_view(document, id);
        if (!text) continue;
        if (text->size() > remaining) return {};
        remaining -= text->size();
        spans.push_back({id, {0, text->size()}});
    }
    auto projected = folia::serialize_markdown_slice(document, spans, characterLimit);
    if (projected.text.size() > characterLimit) return {};
    return std::move(projected.text);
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
