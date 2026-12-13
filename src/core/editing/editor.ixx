// folia.core.editor — owns the authoritative block tree, its single selection,
// reversible operation history, and the command pipeline.
export module folia.core.editor;
import std;
import folia.markdown.table_metadata;
import folia.core.types;
import folia.markdown.ids;
import folia.markdown.selection;
import folia.core.command;
import folia.core.input;
import folia.core.input_command;
import folia.markdown.utf;
import folia.markdown.dialect;
import folia.markdown.document;
import folia.markdown.document_text;
import folia.markdown.ast;
import folia.markdown.block_tree;
import folia.core.document_edit;
import folia.core.document_text_navigation;
import folia.core.document_indentation;
import folia.core.document_editable_fallback;
import folia.core.document_history;
import folia.core.document_operation_apply;
import folia.core.document_search_replace;
import folia.core.document_index_update;
import folia.core.document_transaction;
import folia.core.table_selection;
import folia.core.table_commands;
import folia.core.table_calculation;
import folia.markdown.document_symbols;
import folia.markdown.text_edit;
import folia.markdown.symbols;
import folia.markdown.outline;
import folia.markdown.parser;
import folia.markdown.serializer;
import folia.core.search;
import folia.core.source_editor;
import folia.core.source_commands;
import folia.core.source_patch;
import folia.core.source_projection;
import folia.core.source_patch_adapter;

export namespace folia {

struct EditorDocumentChange {
    std::vector<DocumentTextOperation> text_operations;
    std::vector<DocumentTreeDelta> tree_deltas;
    std::vector<NodeId> structural_anchors;
    std::vector<NodeId> moved_roots;
    bool structural = false;
    bool structural_locality_known = true;
    bool structural_outline_may_change = false;
    bool forward = true;
    std::uint64_t revision_before = 0;
    std::uint64_t revision_after = 0;
};

inline EditorDocumentChange summarize_document_change(
    const std::vector<DocumentOperation>& operations,
    bool forward,
    std::uint64_t revision_before,
    std::uint64_t revision_after) {
    EditorDocumentChange change;
    change.forward = forward;
    change.revision_before = revision_before;
    change.revision_after = revision_after;
    auto subtree_has_heading = [&](auto& self, const BlockNode& block) -> bool {
        if (block.kind == BlockKind::Heading) return true;
        return std::ranges::any_of(block.children, [&](const auto& child) {
            return self(self, child);
        });
    };
    for (const auto& operation : operations) {
        if (const auto* text = std::get_if<DocumentTextOperation>(&operation)) {
            change.text_operations.push_back(*text);
        } else if (const auto* tree_operation=std::get_if<DocumentTreeEdit>(&operation)) {
            change.structural = true;
            const auto& tree = *tree_operation;
            change.tree_deltas.push_back(summarize_tree_delta(tree, forward));
            if (tree.kind == DocumentTreeEditKind::Move) {
                change.structural_anchors.push_back(tree.parent_id);
                change.structural_anchors.push_back(tree.other_parent_id);
                change.structural_anchors.push_back(tree.moved_id);
                change.moved_roots.push_back(tree.moved_id);
            } else {
                if (tree.parent_id.v != 0) {
                    change.structural_anchors.push_back(tree.parent_id);
                }
                if (tree.before.id.v != 0) {
                    change.structural_anchors.push_back(tree.before.id);
                }
                if (tree.after.id.v != 0) {
                    change.structural_anchors.push_back(tree.after.id);
                }
                change.structural_outline_may_change =
                    change.structural_outline_may_change
                    || subtree_has_heading(subtree_has_heading, tree.before)
                    || subtree_has_heading(subtree_has_heading, tree.after);
            }
        } else {
            change.structural=true;
        }
    }
    std::ranges::sort(change.structural_anchors, {}, &NodeId::v);
    if (!forward) std::ranges::reverse(change.tree_deltas);
    change.structural_anchors.erase(
        std::unique(change.structural_anchors.begin(), change.structural_anchors.end()),
        change.structural_anchors.end());
    std::ranges::sort(change.moved_roots, {}, &NodeId::v);
    change.moved_roots.erase(
        std::unique(change.moved_roots.begin(), change.moved_roots.end()),
        change.moved_roots.end());
    return change;
}

// The source projection exists only while ingesting an external Markdown stream.
struct MarkdownStream {
    SourceProjectionIndex index;
    std::u32string source;
    std::size_t accepted = 0;
};

// Optional metadata from the Markdown read that precedes a batch of edits.
// An undo followed by a new edit can reuse a revision, so bind to history state.
struct MarkdownEditSnapshot {
    std::uint64_t content_state{};
    std::vector<SerializedBlockRange> blocks;
};

class Editor {
public:
    Editor() { rebuild_document_full_({}); }
    explicit Editor(
        std::string text,
        MarkdownDialect dialect = default_dialect(),
        ParseProgressCallback progress = {})
        : dialect_(std::move(dialect)) {
        rebuild_document_full_(std::move(text), std::nullopt, std::move(progress));
    }

    const EditorDocument& document() const { return document_; }
    const DocumentSymbolIndex& symbols() const { return symbols_; }
    const Outline& outline() const { return outline_; }
    std::u32string text_cps() const { return source_view_ ? source_view_->editor.source() : serialize_markdown_cps(document_); }
    std::string text_utf8() const { return source_view_ ? cps_to_utf8(source_view_->editor.source()) : serialize_markdown(document_); }
    std::u32string markdown_cps() const { return text_cps(); }
    std::string markdown_utf8() const { return text_utf8(); }
    const TextSelection& selection() const { return rendered_selection_.value(); }
    std::optional<std::u32string> editable_source(NodeId id) const {
        return document_editable_text(document_, id);
    }
    std::u32string selected_text_cps() const {
        if (source_view_) return source_view_->editor.selected_text();
        if (auto merged = document_selected_merged_table_text(document_, *rendered_selection_)) return std::move(*merged);
        return document_selected_text(document_, rendered_selection_.value()).value_or(std::u32string{});
    }
    std::u32string selected_markdown_cps() const {
        if (source_view_) return source_view_->editor.selected_text();
        return document_selected_markdown(document_, rendered_selection_.value()).value_or(std::u32string{});
    }
    std::uint64_t revision() const { return document_.revision; }
    std::uint64_t content_state() const noexcept { return document_history_.state(); }
    void set_selection(TextSelection selection) {
        const auto anchor_length = document_edit_detail::editable_length(document_, selection.anchor.container_id);
        const auto active_length = document_edit_detail::editable_length(document_, selection.active.container_id);
        if (!anchor_length || !active_length || selection.anchor.source_offset > *anchor_length
            || selection.active.source_offset > *active_length) throw std::out_of_range("selection is outside editable source");
        rendered_selection_.value() = snap_display_math_selection(document_, std::move(selection));
    }
    MarkdownDialect const& dialect() const { return dialect_; }
    void set_dialect(MarkdownDialect dialect) {
        auto markdown = serialize_markdown(document_);
        const auto next_revision = document_.revision + 1;
        dialect_ = std::move(dialect);
        rebuild_document_full_(std::move(markdown), next_revision);
    }
    bool has_undo() const { return document_history_.has_undo(); }
    bool has_redo() const { return document_history_.has_redo(); }
    std::optional<EditorDocumentChange> take_last_document_change() {
        return std::exchange(last_document_change_, std::nullopt);
    }

    std::optional<DocumentTransaction> execute_document_enter(TextSelection selection) {
        auto transaction = document_edit_table_cell_text(document_, selection,
            [&](auto selected) { return document_enter(document_, selected); });
        if (!transaction) return std::nullopt;
        if (transaction->revision_before == transaction->revision_after) {
            rendered_selection_.value() = transaction->selection_after;
        } else {
            apply_document_transaction_(*transaction);
        }
        return transaction;
    }

    std::optional<DocumentTransaction> execute_document_insert_text(TextSelection selection, std::u32string_view text) {
        if (document_table_cell_is_computed(document_, selection.active.container_id)) return std::nullopt;
        auto inline_selection = document_table_text_selection(document_, selection).value_or(selection);
        auto transaction = document_edit_table_cell_text(document_, inline_selection,
            [&](auto selected) { return document_insert_text(document_, selected, text); });
        if (!transaction) return std::nullopt;
        transaction->selection_before = selection;
        if (transaction->revision_before == transaction->revision_after) {
            rendered_selection_.value() = transaction->selection_after;
        } else {
            apply_document_transaction_(*transaction);
        }
        return transaction;
    }

    bool execute_document_replace_text(TextSpan range, std::u32string_view text, TextSelection after) {
        if (document_table_cell_is_computed(document_, range.container_id)) return false;
        auto before = rendered_selection_.value();
        const TextSelection target{{range.container_id, range.source_range.start},
            {range.container_id, range.source_range.end}};
        auto transaction = document_edit_table_cell_text(document_, target, [&](auto selected) {
            const auto delta = selected.anchor.source_offset - range.source_range.start;
            for (auto* position : {&after.anchor, &after.active}) {
                if (position->container_id != range.container_id) continue;
                position->container_id = selected.active.container_id;
                position->source_offset += delta;
            }
            return document_replace_text(document_, selected,
                {selected.active.container_id, {selected.anchor.source_offset, selected.active.source_offset}}, text, after);
        });
        if (!transaction) return false;
        transaction->selection_before = before;
        transaction->selection_after = after;
        apply_document_transaction_(*transaction);
        return true;
    }

    std::optional<DocumentTransaction> execute_document_replace_matches(
        std::span<const RenderedSearchMatch> matches) {
        auto transaction = document_replace_rendered_matches(
            document_, rendered_selection_.value(), matches);
        if (!transaction) return std::nullopt;
        apply_document_transaction_(*transaction);
        return transaction;
    }

    std::optional<DocumentTransaction> execute_document_paste_text(TextSelection selection, std::u32string_view text,
        std::optional<TextSpan> range = {}, bool structured_table_clipboard = false) {
        if (text.empty() && !range) return std::nullopt;
        const auto before = selection;
        if (range) {
            auto length = document_edit_detail::editable_length(document_, range->container_id);
            if (!length || !range->source_range.valid_for(*length)) return std::nullopt;
            selection = {{range->container_id, range->source_range.start, TextAffinity::Downstream},
                         {range->container_id, range->source_range.end, TextAffinity::Upstream}};
        }
        auto transaction = document_edit_table_cell_text(document_, selection, [&](auto selected) {
            return text.empty() ? document_delete_selection(document_, selected)
                : document_paste_text(document_, selected, text, structured_table_clipboard);
        });
        if (!transaction) return std::nullopt;
        transaction->selection_before = before;
        apply_document_transaction_(*transaction);
        return transaction;
    }

    std::optional<DocumentTransaction> execute_document_insert_soft_break(TextSelection selection) {
        if (document_table_cell_is_computed(document_, selection.active.container_id)) return std::nullopt;
        auto inline_selection = document_table_text_selection(document_, selection);
        auto transaction = document_edit_table_cell_text(document_,
            inline_selection ? TextSelection::caret(inline_selection->active) : selection,
            [&](auto selected) { return document_insert_soft_break(document_, selected); });
        if (!transaction) return std::nullopt;
        transaction->selection_before = selection;
        apply_document_transaction_(*transaction);
        return transaction;
    }

    bool execute_document_move(DocumentMove movement, bool extend_selection) {
        if (rendered_selection_->selects_cells()) {
            auto row = static_cast<int>(movement == DocumentMove::Down) - static_cast<int>(movement == DocumentMove::Up);
            auto column = static_cast<int>(movement == DocumentMove::Right) - static_cast<int>(movement == DocumentMove::Left);
            if (row != 0 || column != 0) {
                auto moved = document_table_step(document_, *rendered_selection_, row, column, extend_selection);
                if (!moved) return false;
                rendered_selection_ = *moved;
                return true;
            }
        } else if (movement == DocumentMove::Left || movement == DocumentMove::Right) {
            if (auto moved = document_move_merged_table_text(document_, *rendered_selection_,
                    movement == DocumentMove::Right, extend_selection)) {
                rendered_selection_ = *moved;
                return true;
            }
        }
        auto selection = document_move_selection(document_, rendered_selection_.value(), movement, extend_selection);
        if (!selection) return false;
        rendered_selection_.value() = *selection;
        return true;
    }

    std::optional<DocumentTransaction> execute_document_delete_backward(TextSelection selection) {
        auto transaction = document_edit_table_cell_text(document_, selection,
            [&](auto selected) { return document_delete_backward(document_, selected); });
        if (!transaction) return std::nullopt;
        apply_document_transaction_(*transaction);
        return transaction;
    }

    std::optional<DocumentTransaction> execute_document_delete_forward(TextSelection selection) {
        auto transaction = document_edit_table_cell_text(document_, selection,
            [&](auto selected) { return document_delete_forward(document_, selected); });
        if (!transaction) return std::nullopt;
        apply_document_transaction_(*transaction);
        return transaction;
    }

    std::optional<DocumentTransaction> execute_document_delete_selection(TextSelection selection) {
        auto transaction = document_edit_table_cell_text(document_, selection,
            [&](auto selected) { return document_delete_selection(document_, selected); });
        if (!transaction) return std::nullopt;
        apply_document_transaction_(*transaction);
        return transaction;
    }

    std::optional<DocumentTransaction> execute_document_indent_list_item(TextSelection selection) {
        auto transaction = document_indent_list_item(document_, selection);
        if (!transaction) return std::nullopt;
        apply_document_transaction_(*transaction);
        return transaction;
    }

    std::optional<DocumentTransaction> execute_document_outdent_list_item(TextSelection selection) {
        auto transaction = document_outdent_list_item(document_, selection);
        if (!transaction) return std::nullopt;
        apply_document_transaction_(*transaction);
        return transaction;
    }

    std::optional<DocumentTransaction> execute_document_toggle_inline_format(TextSelection selection, InlineFormat kind) {
        auto transaction = document_edit_table_cell_text(document_, selection,
            [&](auto selected) { return document_toggle_inline_format(document_, selected, kind); });
        if (!transaction) return std::nullopt;
        apply_document_transaction_(*transaction);
        return transaction;
    }

    std::optional<DocumentTransaction> execute_document_set_heading(TextSelection selection, std::uint8_t level) {
        auto transaction = document_set_heading(document_, selection, level);
        if (!transaction) return std::nullopt;
        apply_document_transaction_(*transaction);
        return transaction;
    }

    std::optional<DocumentTransaction> execute_document_toggle_block_quote(TextSelection selection) {
        auto transaction = document_toggle_block_quote(document_, selection);
        if (!transaction) return std::nullopt;
        apply_document_transaction_(*transaction);
        return transaction;
    }

    std::optional<DocumentTransaction> execute_document_toggle_list(TextSelection selection, bool ordered, bool task) {
        const auto style = task ? ListStyle::Task : ordered ? ListStyle::Ordered : ListStyle::Bullet;
        auto transaction = document_toggle_list(document_, selection, style);
        if (!transaction) return std::nullopt;
        apply_document_transaction_(*transaction);
        return transaction;
    }

    std::optional<DocumentTransaction> execute_document_toggle_task_checkbox(TextSelection selection) {
        auto transaction = document_toggle_task_checkbox(document_, selection);
        if (!transaction) return std::nullopt;
        apply_document_transaction_(*transaction);
        return transaction;
    }

    std::optional<DocumentTransaction> execute_document_insert_link(TextSelection selection, const Command& command) {
        auto title = command.title ? std::optional<std::string>{cps_to_utf8(*command.title)} : std::nullopt;
        auto transaction = document_edit_table_cell_text(document_, selection, [&](auto selected) {
            return document_insert_link(document_, selected, cps_to_utf8(command.href), std::move(title));
        });
        if (!transaction) return std::nullopt;
        apply_document_transaction_(*transaction);
        return transaction;
    }

    std::optional<DocumentTransaction> execute_document_insert_image(TextSelection selection, const Command& command) {
        auto transaction = document_edit_table_cell_text(document_, selection, [&](auto selected) {
            return document_insert_image(document_, selected, cps_to_utf8(command.path), cps_to_utf8(command.alt));
        });
        if (!transaction) return std::nullopt;
        apply_document_transaction_(*transaction);
        return transaction;
    }

    std::optional<DocumentTransaction> execute_document_insert_atomic_block(TextSelection selection, const Command& command) {
        BlockNode block;
        if (command.kind == CommandKind::InsertCodeBlock) {
            auto language = command.lang ? std::optional<std::string>{cps_to_utf8(*command.lang)} : std::nullopt;
            block = make_code_block(std::move(language));
        } else if (command.kind == CommandKind::InsertMathBlock) {
            block = make_math_block();
        } else if (command.kind == CommandKind::InsertToc) {
            block = make_toc_block();
        } else if (command.kind == CommandKind::InsertTable) {
            block = make_table_block(document_, command.rows, command.cols);
        } else {
            return std::nullopt;
        }
        auto transaction = document_insert_atomic_block(document_, selection, std::move(block));
        if (!transaction) return std::nullopt;
        apply_document_transaction_(*transaction);
        return transaction;
    }

    std::optional<DocumentTransaction> execute_document_set_code_block_language(
        TextSelection selection,
        const Command& command) {
        auto transaction = document_set_code_block_language(
            document_,
            selection,
            command.lang.value_or(std::u32string{}));
        if (!transaction) return std::nullopt;
        apply_document_transaction_(*transaction);
        return transaction;
    }

    std::optional<DocumentTransaction> execute_document_table_edit(
        TextSelection selection,
        DocumentTableEdit edit,
        TableAlignment alignment = TableAlignment::None,
        std::size_t requested_index = 0,
        const TableFormatEdit* appearance = nullptr) {
        auto transaction = document_edit_table(document_, selection, edit, alignment, requested_index, appearance);
        if (!transaction) return std::nullopt;
        if (transaction->revision_before == transaction->revision_after) {
            rendered_selection_.value() = transaction->selection_after;
        } else {
            apply_document_transaction_(*transaction);
        }
        return transaction;
    }

    std::optional<DocumentTransaction> execute_document_toggle_callout(TextSelection selection, const Command& command) {
        auto transaction = document_toggle_callout(document_, selection, cps_to_utf8(command.callout_kind));
        if (!transaction) return std::nullopt;
        apply_document_transaction_(*transaction);
        return transaction;
    }

    std::optional<DocumentTransaction> execute_document_insert_footnote(TextSelection selection, const Command&) {
        auto transaction = document_insert_footnote(document_, symbols_, selection);
        if (!transaction) return std::nullopt;
        apply_document_transaction_(*transaction);
        return transaction;
    }

    std::optional<DocumentTransaction> execute_document_create_footnote_definition(
        TextSelection selection,
        std::string label) {
        auto transaction = document_create_footnote_definition(
            document_, symbols_, selection, std::move(label));
        if (!transaction) return std::nullopt;
        apply_document_transaction_(*transaction);
        return transaction;
    }

    bool undo() { return replay_history_(false); }
    bool redo() { return replay_history_(true); }

    const SourceEditor* source_editor() const { return source_view_ ? &source_view_->editor : nullptr; }

    // Read a semantic owner through the maintained source-view projection.
    std::optional<TextPosition> document_position_at_source_offset(std::size_t offset, TextAffinity affinity) const {
        if (!source_view_ || source_view_->index.blocks().empty() || offset > source_view_->index.size()) return {};
        auto const& index = source_view_->index;
        const auto position = index.position(document_, offset, affinity);
        return index.offset(position) == offset ? std::optional{position} : std::nullopt;
    }

    void set_source_selection(SourceSelection selection) {
        if (!source_view_) throw std::logic_error("source view is not active");
        source_view_->editor.set_selection(selection);
    }

    MarkdownStream begin_markdown_stream() const {
        auto projection = serialize_markdown_projection(document_);
        MarkdownStream stream;
        stream.index.reset(document_, projection);
        stream.accepted = projection.text.size();
        stream.source = std::move(projection.text);
        return stream;
    }

    std::optional<EditorDocumentChange> append_markdown(MarkdownStream& stream, std::u32string_view delta) {
        stream.source.append(delta);
        if (stream.accepted == stream.source.size()) return {};
        const auto before = selection();
        const auto anchor = stream.index.offset(before.anchor).value_or(0);
        const auto active = stream.index.offset(before.active).value_or(0);
        SourcePatch patch;
        patch.edits.push_back({{stream.accepted, stream.accepted}, stream.source.substr(stream.accepted), {}});
        auto applied = apply_source_document_patch(document_, stream.index, stream.source, patch);
        if (!applied) return {};
        applied->update_projection(stream.index, document_);
        stream.accepted = stream.source.size();
        auto const& tx = applied->transaction;
        auto change = summarize_document_change(tx.operations, true, tx.revision_before, tx.revision_after);
        refresh_derived_from_document_(change, tx.operations);
        editable_fallback_ = document_editable_fallback(document_);
        rendered_selection_ = TextSelection{
            stream.index.position(document_, anchor, before.anchor.affinity),
            stream.index.position(document_, active, before.active.affinity)};
        return change;
    }

    bool enter_source_mode() {
        if (source_view_) return false;
        const auto selected=selection();
        auto projection=serialize_markdown_projection(document_);
        SourceViewState view;
        view.index.reset(document_,projection);
        const SourceSelection source_selection{
            view.index.offset(selected.anchor).value_or(0),view.index.offset(selected.active).value_or(0),
            selected.anchor.affinity,selected.active.affinity};
        view.editor=SourceEditor(std::move(projection.text));
        view.editor.set_selection(source_selection);
        source_view_=std::move(view);
        rendered_selection_.reset();
        last_document_change_.reset();
        return true;
    }

    bool exit_source_mode() {
        if (!source_view_) return false;
        const auto selected=source_view_->editor.selection();
        const auto restored=TextSelection{
            source_view_->index.position(document_,selected.anchor,selected.anchor_affinity),
            source_view_->index.position(document_,selected.active,selected.active_affinity)};
        source_view_.reset();
        rendered_selection_=snap_display_math_selection(document_, restored);
        last_document_change_.reset();
        return true;
    }

    bool replace_source(SourceRange range,std::u32string replacement) {
        if (!source_view_) return false;
        const auto revision = source_view_->editor.revision();
        if (!source_view_->editor.replace(range,std::move(replacement))) return false;
        return source_view_->editor.revision() == revision || commit_source_patch_();
    }

    bool replace_all_source(std::span<const SourceReplacement> replacements) {
        if (!source_view_) return false;
        const auto revision = source_view_->editor.revision();
        if (!source_view_->editor.replace_all(replacements)) return false;
        return source_view_->editor.revision() == revision || commit_source_patch_();
    }

    std::string markdown_snapshot_utf8(MarkdownEditSnapshot& snapshot) const {
        MarkdownEditSnapshot captured{content_state()};
        std::string text;
        if (source_view_) {
            text = cps_to_utf8(source_view_->editor.source());
            for (const auto& block : source_view_->index.blocks())
                captured.blocks.push_back({block.id, block.begin, block.end});
        } else {
            text = serialize_markdown_with_boundaries(document_, captured.blocks);
        }
        snapshot = std::move(captured);
        return text;
    }

    bool apply_document_edits(std::span<const SourceReplacement> edits, const MarkdownEditSnapshot& snapshot = {}) {
        if (edits.empty() || (snapshot.content_state && snapshot.content_state != content_state())) return false;
        if (source_view_)
            return source_view_->editor.apply_document_edits(edits) && commit_source_patch_();

        const auto computed = snapshot.content_state ? std::vector<SerializedBlockRange>{} : markdown_block_boundaries(document_);
        auto transaction = replace_markdown_ranges(document_, selection(), edits, snapshot.content_state ? snapshot.blocks : computed);
        if (!transaction) return false;
        transaction->selection_after = snap_display_math_selection(document_, transaction->selection_after);
        document_history_.push(*transaction);
        rendered_selection_ = transaction->selection_after;
        finish_source_patch_(*transaction);
        return true;
    }

    bool execute_command(const Command& cmd) {
        last_document_change_.reset();
        if (cmd.kind == CommandKind::Undo) return undo();
        if (cmd.kind == CommandKind::Redo) return redo();
        if (cmd.kind == CommandKind::TabForward || cmd.kind == CommandKind::TabBackward) {
            const auto backward = cmd.kind == CommandKind::TabBackward;
            const auto indent = backward ? CommandKind::OutdentText : CommandKind::IndentText;
            if (source_view_) return execute_command({.kind = indent});
            const auto& selection = rendered_selection_.value();
            const auto* owner = find_document_block(document_, selection.active.container_id);
            // The innermost editing surface owns Tab. A list ancestor must
            // not intercept code indentation or navigation between cells.
            if (owner && selection.anchor.container_id == selection.active.container_id
                && editable_raw_block_source(*owner))
                return execute_command({.kind = indent});
            if (owner && owner->kind == BlockKind::TableCell)
                return execute_command({.kind = backward
                    ? CommandKind::MoveTableCellPrevious : CommandKind::MoveTableCellNext});
            return execute_editor_tab(backward,
                [&](const Command& action) { return execute_command(action); });
        }
        if (cmd.kind == CommandKind::MovePageUp || cmd.kind == CommandKind::MovePageDown) {
            Command line;
            line.kind = cmd.kind == CommandKind::MovePageUp ? CommandKind::MoveUp : CommandKind::MoveDown;
            line.extend_selection = cmd.extend_selection;
            bool moved = false;
            for (std::size_t count = 0; count < cmd.page_line_count; ++count) {
                const auto source_before = source_view_ ? source_view_->editor.selection() : SourceSelection{};
                const auto rich_before = rendered_selection_;
                if (!execute_command(line)) break;
                if (source_view_ ? source_before == source_view_->editor.selection() : rich_before == rendered_selection_)
                    break;
                moved = true;
            }
            return moved;
        }
        if (source_view_) return execute_source_command_(cmd);
        if (cmd.kind == CommandKind::SortTableRows || cmd.kind == CommandKind::FillTableSelection) {
            const auto selection = *rendered_selection_;
            auto edit = cmd.kind == CommandKind::SortTableRows
                ? document_sort_table(document_, selection, cmd.table_index != 0)
                : cmd.table_fill_target ? document_fill_table(document_, selection, *cmd.table_fill_target, cmd.table_copy_fill)
                    : std::nullopt;
            if (!edit) return false;
            apply_document_transaction_(*edit);
            return true;
        }
        if (cmd.kind == CommandKind::DeleteTable) {
            auto edit = document_delete_table(document_, *rendered_selection_);
            if (!edit) return false;
            apply_document_transaction_(*edit);
            return true;
        }
        if (cmd.kind == CommandKind::CommitTableCell || cmd.kind == CommandKind::SetTableCellValue
            || cmd.kind == CommandKind::ToggleTableCheckbox || cmd.kind == CommandKind::MakeTableCheckbox) {
            const auto selection = *rendered_selection_;
            auto edit = cmd.kind == CommandKind::ToggleTableCheckbox || cmd.kind == CommandKind::MakeTableCheckbox
                ? document_toggle_table_checkbox(document_, selection, cmd.kind == CommandKind::MakeTableCheckbox)
                : document_commit_table_cell(document_, selection, cmd.kind == CommandKind::SetTableCellValue
                    ? std::optional<std::u32string_view>{cmd.text} : std::nullopt);
            if (!edit) return false;
            apply_document_transaction_(*edit);
            return true;
        }
        if (cmd.kind == CommandKind::MoveSelection) {
            if (!cmd.move_destination) return false;
            auto destination = *cmd.move_destination;
            auto transaction = document_edit_table_cell_text(document_, *rendered_selection_,
                [&](auto selected) { return document_move_selection(document_, selected, destination); }, &destination);
            if (!transaction) return false;
            apply_document_transaction_(*transaction);
            return true;
        }
        if (cmd.kind == CommandKind::IndentText || cmd.kind == CommandKind::OutdentText) {
            auto transaction = document_indent_text(document_, rendered_selection_.value(),
                cmd.kind == CommandKind::OutdentText);
            if (!transaction) return false;
            apply_document_transaction_(*transaction);
            return true;
        }
        if (cmd.kind == CommandKind::MoveWordLeft || cmd.kind == CommandKind::MoveWordRight
            || cmd.kind == CommandKind::MoveParagraphStart || cmd.kind == CommandKind::MoveParagraphEnd) {
            const auto movement = cmd.kind == CommandKind::MoveWordLeft ? DocumentTextMove::WordLeft
                : cmd.kind == CommandKind::MoveWordRight ? DocumentTextMove::WordRight
                : cmd.kind == CommandKind::MoveParagraphStart ? DocumentTextMove::ParagraphStart
                : DocumentTextMove::ParagraphEnd;
            const auto selected = document_move_text_selection(document_, rendered_selection_.value(),
                movement, cmd.extend_selection);
            if (!selected) return false;
            rendered_selection_ = *selected;
            return true;
        }
        if (cmd.kind == CommandKind::DeleteWordBackward || cmd.kind == CommandKind::DeleteWordForward) {
            auto transaction = document_edit_table_cell_text(document_, *rendered_selection_, [&](auto selected) {
                return document_delete_word(document_, selected, cmd.kind == CommandKind::DeleteWordBackward);
            });
            if (!transaction) return false;
            apply_document_transaction_(*transaction);
            return true;
        }
        if (cmd.kind == CommandKind::ReplaceSourceText) {
            return cmd.replacement && execute_document_replace_text(
                cmd.replacement->range, cmd.text, cmd.replacement->selection_after);
        }
        if (cmd.kind == CommandKind::ReplaceMarkdownAtCaret) {
            auto transaction = replace_markdown_at_caret(document_, *rendered_selection_, cmd.source_to_replace, cmd.text);
            if (!transaction) return false;
            apply_document_transaction_(*transaction);
            return true;
        }
        if (cmd.kind == CommandKind::MoveLeft || cmd.kind == CommandKind::MoveRight
            || cmd.kind == CommandKind::MoveUp || cmd.kind == CommandKind::MoveDown
            || cmd.kind == CommandKind::MoveLineStart || cmd.kind == CommandKind::MoveLineEnd
            || cmd.kind == CommandKind::MoveDocumentStart || cmd.kind == CommandKind::MoveDocumentEnd) {
            auto movement = DocumentMove::Left;
            switch (cmd.kind) {
                case CommandKind::MoveRight: movement = DocumentMove::Right; break;
                case CommandKind::MoveUp: movement = DocumentMove::Up; break;
                case CommandKind::MoveDown: movement = DocumentMove::Down; break;
                case CommandKind::MoveLineStart: movement = DocumentMove::LineStart; break;
                case CommandKind::MoveLineEnd: movement = DocumentMove::LineEnd; break;
                case CommandKind::MoveDocumentStart: movement = DocumentMove::DocumentStart; break;
                case CommandKind::MoveDocumentEnd: movement = DocumentMove::DocumentEnd; break;
                default: break;
            }
            return execute_document_move(movement, cmd.extend_selection);
        }
        if (cmd.kind == CommandKind::SelectAll) {
            const auto& current = *rendered_selection_;
            auto selection = current.selects_cells() ? std::nullopt : document_table_cell_contents(document_, current.active);
            if (!selection || document_table_text_owner(document_, current.anchor) != document_table_text_owner(document_, current.active))
                selection = document_select_all(document_);
            if (!selection) return false;
            rendered_selection_.value() = *selection;
            return true;
        }
        if (cmd.kind == CommandKind::FormatDocument) {
            auto transaction = document_format_markdown(document_, rendered_selection_.value());
            if (!transaction) return false;
            apply_document_transaction_(*transaction);
            return true;
        }
        if (cmd.kind == CommandKind::ToggleCallout
            || cmd.kind == CommandKind::InsertFootnote
            || cmd.kind == CommandKind::CreateFootnoteDefinition) {
            const auto changed = cmd.kind == CommandKind::ToggleCallout
                ? execute_document_toggle_callout(rendered_selection_.value(), cmd).has_value()
                : cmd.kind == CommandKind::InsertFootnote
                    ? execute_document_insert_footnote(rendered_selection_.value(), cmd).has_value()
                    : execute_document_create_footnote_definition(rendered_selection_.value(), cmd.footnote_label).has_value();
            return changed;
        }
        if (cmd.kind == CommandKind::MoveTableCellNext || cmd.kind == CommandKind::MoveTableCellPrevious
            || cmd.kind == CommandKind::InsertTableRowAbove || cmd.kind == CommandKind::InsertTableRowBelow
            || cmd.kind == CommandKind::DeleteTableRow || cmd.kind == CommandKind::MoveTableRowUp
            || cmd.kind == CommandKind::MoveTableRowDown || cmd.kind == CommandKind::InsertTableColumnLeft
            || cmd.kind == CommandKind::InsertTableColumnRight || cmd.kind == CommandKind::DeleteTableColumn
            || cmd.kind == CommandKind::MoveTableColumnLeft || cmd.kind == CommandKind::MoveTableColumnRight
            || cmd.kind == CommandKind::SetTableColumnAlignment || cmd.kind == CommandKind::SetTableColumnWidth
            || cmd.kind == CommandKind::SetTableAppearance
            || cmd.kind == CommandKind::DuplicateTableRows || cmd.kind == CommandKind::DuplicateTableColumns
            || cmd.kind == CommandKind::NormalizeTable
            || cmd.kind == CommandKind::InsertTableRowAt || cmd.kind == CommandKind::InsertTableColumnAt
            || cmd.kind == CommandKind::MoveTableRowTo || cmd.kind == CommandKind::MoveTableColumnTo) {
            auto edit = DocumentTableEdit::Normalize;
            switch (cmd.kind) {
                case CommandKind::MoveTableCellNext: edit = DocumentTableEdit::MoveCellNext; break;
                case CommandKind::MoveTableCellPrevious: edit = DocumentTableEdit::MoveCellPrevious; break;
                case CommandKind::InsertTableRowAbove: edit = DocumentTableEdit::InsertRowAbove; break;
                case CommandKind::InsertTableRowBelow: edit = DocumentTableEdit::InsertRowBelow; break;
                case CommandKind::DeleteTableRow: edit = DocumentTableEdit::DeleteRow; break;
                case CommandKind::MoveTableRowUp: edit = DocumentTableEdit::MoveRowUp; break;
                case CommandKind::MoveTableRowDown: edit = DocumentTableEdit::MoveRowDown; break;
                case CommandKind::InsertTableColumnLeft: edit = DocumentTableEdit::InsertColumnLeft; break;
                case CommandKind::InsertTableColumnRight: edit = DocumentTableEdit::InsertColumnRight; break;
                case CommandKind::DeleteTableColumn: edit = DocumentTableEdit::DeleteColumn; break;
                case CommandKind::MoveTableColumnLeft: edit = DocumentTableEdit::MoveColumnLeft; break;
                case CommandKind::MoveTableColumnRight: edit = DocumentTableEdit::MoveColumnRight; break;
                case CommandKind::SetTableColumnAlignment: edit = DocumentTableEdit::SetColumnAlignment; break;
                case CommandKind::SetTableColumnWidth: edit = DocumentTableEdit::SetColumnWidth; break;
                case CommandKind::SetTableAppearance: edit = DocumentTableEdit::SetAppearance; break;
                case CommandKind::DuplicateTableRows: edit = DocumentTableEdit::DuplicateRows; break;
                case CommandKind::DuplicateTableColumns: edit = DocumentTableEdit::DuplicateColumns; break;
                case CommandKind::InsertTableRowAt: edit = DocumentTableEdit::InsertRowAt; break;
                case CommandKind::InsertTableColumnAt: edit = DocumentTableEdit::InsertColumnAt; break;
                case CommandKind::MoveTableRowTo: edit = DocumentTableEdit::MoveRowTo; break;
                case CommandKind::MoveTableColumnTo: edit = DocumentTableEdit::MoveColumnTo; break;
                default: break;
            }
            return execute_document_table_edit(rendered_selection_.value(), edit, cmd.table_alignment,
                cmd.table_index, cmd.table_format ? &*cmd.table_format : nullptr).has_value();
        }
        if (cmd.kind == CommandKind::InsertCodeBlock || cmd.kind == CommandKind::InsertMathBlock
            || cmd.kind == CommandKind::InsertToc || cmd.kind == CommandKind::InsertTable) {
            return execute_document_insert_atomic_block(rendered_selection_.value(), cmd).has_value();
        }
        if (cmd.kind == CommandKind::SetCodeBlockLanguage) {
            return execute_document_set_code_block_language(rendered_selection_.value(), cmd).has_value();
        }
        if (cmd.kind == CommandKind::InsertLink || cmd.kind == CommandKind::InsertImage) {
            const auto changed = cmd.kind == CommandKind::InsertLink
                ? execute_document_insert_link(rendered_selection_.value(), cmd).has_value()
                : execute_document_insert_image(rendered_selection_.value(), cmd).has_value();
            return changed;
        }
        if (cmd.kind == CommandKind::SetHeading || cmd.kind == CommandKind::ClearHeading
            || cmd.kind == CommandKind::ToggleBlockQuote || cmd.kind == CommandKind::ToggleUnorderedList
            || cmd.kind == CommandKind::ToggleOrderedList || cmd.kind == CommandKind::ToggleTaskList
            || cmd.kind == CommandKind::ToggleTaskCheckbox) {
            bool changed = false;
            if (cmd.kind == CommandKind::SetHeading || cmd.kind == CommandKind::ClearHeading) {
                changed = execute_document_set_heading(rendered_selection_.value(),
                    cmd.kind == CommandKind::ClearHeading ? 0 : (std::min)(cmd.level, std::uint8_t{6})).has_value();
            } else if (cmd.kind == CommandKind::ToggleBlockQuote) {
                changed = execute_document_toggle_block_quote(rendered_selection_.value()).has_value();
            } else if (cmd.kind == CommandKind::ToggleTaskCheckbox) {
                changed = execute_document_toggle_task_checkbox(rendered_selection_.value()).has_value();
            } else {
                changed = execute_document_toggle_list(rendered_selection_.value(),
                    cmd.kind == CommandKind::ToggleOrderedList,
                    cmd.kind == CommandKind::ToggleTaskList).has_value();
            }
            return changed;
        }
        if (cmd.kind == CommandKind::ToggleStrong || cmd.kind == CommandKind::ToggleEmphasis
            || cmd.kind == CommandKind::ToggleStrikethrough || cmd.kind == CommandKind::ToggleInlineCode
            || cmd.kind == CommandKind::InsertMathInline) {
            auto kind = InlineFormat::Strong;
            if (cmd.kind == CommandKind::ToggleEmphasis) kind = InlineFormat::Emphasis;
            else if (cmd.kind == CommandKind::ToggleStrikethrough) kind = InlineFormat::Strikethrough;
            else if (cmd.kind == CommandKind::ToggleInlineCode) kind = InlineFormat::Code;
            else if (cmd.kind == CommandKind::InsertMathInline) kind = InlineFormat::Math;
            return execute_document_toggle_inline_format(rendered_selection_.value(), kind).has_value();
        }
        if (cmd.kind == CommandKind::InsertText || cmd.kind == CommandKind::Paste) {
            const auto changed = cmd.kind == CommandKind::Paste
                ? execute_document_paste_text(rendered_selection_.value(), cmd.text, cmd.paste_range, cmd.paste_as_table_grid).has_value()
                : execute_document_insert_text(rendered_selection_.value(), cmd.text).has_value();
            return changed;
        }
        if (cmd.kind == CommandKind::IndentListItem || cmd.kind == CommandKind::OutdentListItem) {
            const auto changed = cmd.kind == CommandKind::IndentListItem
                ? execute_document_indent_list_item(rendered_selection_.value()).has_value()
                : execute_document_outdent_list_item(rendered_selection_.value()).has_value();
            return changed;
        }
        if (cmd.kind == CommandKind::InsertNewline || cmd.kind == CommandKind::InsertSoftBreak) {
            const auto changed = cmd.kind == CommandKind::InsertNewline
                ? execute_document_enter(rendered_selection_.value()).has_value()
                : execute_document_insert_soft_break(rendered_selection_.value()).has_value();
            return changed;
        }
        if (cmd.kind == CommandKind::DeleteBackward || cmd.kind == CommandKind::DeleteForward || cmd.kind == CommandKind::DeleteSelection) {
            bool changed = false;
            if (!rendered_selection_.value().is_caret() || cmd.kind == CommandKind::DeleteSelection) {
                changed = execute_document_delete_selection(rendered_selection_.value()).has_value();
            } else if (cmd.kind == CommandKind::DeleteBackward) {
                changed = execute_document_delete_backward(rendered_selection_.value()).has_value();
            } else {
                changed = execute_document_delete_forward(rendered_selection_.value()).has_value();
            }
            return changed;
        }
        return false;
    }

    // Translate an input event to a Command (common key bindings). Returns
    // std::nullopt for events that don't synthesise a command (composition,
    // scroll, focus — handled elsewhere).
    std::optional<Command> handle_input(const EditorInputEvent& ev) {
        using K = EditorInputEvent::Kind;
        if (ev.kind == K::ClipboardPaste) {
            Command command;
            command.kind = CommandKind::Paste;
            command.text = ev.paste_payload;
            return command;
        }
        if (ev.kind == K::TextInput) {
            if (ev.text_input.kind == TextInputEvent::Kind::InsertText && !ev.text_input.text.empty()) {
                return Command::InsertText(ev.text_input.text);
            }
            return std::nullopt;
        }
        if (ev.kind == K::KeyDown) return default_editor_key_command(ev.key);
        return std::nullopt;
    }

    void set_caret(TextPosition position) { set_selection(TextSelection::caret(position)); }

private:
    EditorDocument document_;
    DocumentSymbolIndex symbols_;
    DocumentSymbolContributions symbol_contributions_;
    Outline outline_;
    DocumentHistory document_history_{1000};
    TableCalculationCache table_calculations_;
    std::optional<EditorDocumentChange> last_document_change_;
    std::optional<TextSelection> rendered_selection_{TextSelection{}};
    std::optional<DocumentEditableFallback> editable_fallback_;
    struct SourceViewState { SourceEditor editor; SourceProjectionIndex index; };
    std::optional<SourceViewState> source_view_;
    MarkdownDialect dialect_ = default_dialect();

    SourceSelection projected_selection_(const TextSelection& selection) const {
        const auto& index=source_view_->index;
        return {index.offset(selection.anchor).value_or(0),index.offset(selection.active).value_or(0),
            selection.anchor.affinity,selection.active.affinity};
    }

    bool execute_source_command_(const Command& command) {
        auto& source=source_view_->editor;
        const auto revision = source.revision();
        bool handled=false;
        switch (command.kind) {
            case CommandKind::MoveSelection: {
                if (!command.move_destination) return false;
                const auto& position = *command.move_destination;
                auto line = std::ranges::find(source.lines(), position.container_id, &SourceLine::id);
                if (line == source.lines().end() || position.source_offset > line->text.size()) return false;
                auto destination = line->source_start + position.source_offset;
                auto range = source.selection().ordered_range();
                if (range.empty() || range.covers(destination)) return false;
                const std::array replacements{
                    SourceReplacement{range, {}},
                    SourceReplacement{SourceRange::empty_at(destination), source.selected_text()},
                };
                auto caret = destination < range.start ? destination + range.length() : destination;
                handled = source.replace_all_with_selection(replacements, SourceSelection::caret(caret));
                break;
            }
            case CommandKind::InsertText:
                handled=source.insert_text(command.text);break;
            case CommandKind::ReplaceMarkdownAtCaret: {
                const auto selection=source.selection();
                if (!selection.is_caret() || !std::u32string_view(source.source()).substr(selection.active)
                    .starts_with(command.source_to_replace)) return false;
                handled=source.replace({selection.active, selection.active + command.source_to_replace.size()}, command.text);
                break;
            }
            case CommandKind::Paste: {
                if (!command.paste_range) { handled=source.insert_text(command.text);break; }
                const auto& span = *command.paste_range;
                const auto line = std::ranges::find(source.lines(), span.container_id, &SourceLine::id);
                if (line == source.lines().end() || !span.source_range.valid_for(line->text.size())) return false;
                handled = source.replace({line->source_start + span.source_range.start,
                    line->source_start + span.source_range.end}, command.text);
                break;
            }
            case CommandKind::ReplaceSourceText: {
                if (!command.replacement) return false;
                const auto& replacement = *command.replacement;
                const auto line = std::ranges::find(source.lines(), replacement.range.container_id, &SourceLine::id);
                if (line == source.lines().end() || !replacement.range.source_range.valid_for(line->text.size())) return false;
                const SourceRange range{line->source_start + replacement.range.source_range.start,
                    line->source_start + replacement.range.source_range.end};
                const auto delta = static_cast<std::ptrdiff_t>(command.text.size()) - static_cast<std::ptrdiff_t>(range.length());
                auto project = [&](TextPosition position) -> std::optional<std::size_t> {
                    const auto selected_line = std::ranges::find(source.lines(), position.container_id, &SourceLine::id);
                    if (selected_line == source.lines().end()) return std::nullopt;
                    const auto line_length = selected_line->id == line->id
                        ? line->text.size() - replacement.range.source_range.length() + command.text.size()
                        : selected_line->text.size();
                    if (position.source_offset > line_length) return std::nullopt;
                    auto start = static_cast<std::ptrdiff_t>(selected_line->source_start);
                    if (selected_line->id != line->id && selected_line->source_start >= range.end) start += delta;
                    if (start < 0) return std::nullopt;
                    return static_cast<std::size_t>(start) + position.source_offset;
                };
                auto anchor = project(replacement.selection_after.anchor);
                auto active = project(replacement.selection_after.active);
                if (!anchor || !active) return false;
                handled = source.replace_with_selection(range, command.text,
                    {*anchor, *active, replacement.selection_after.anchor.affinity, replacement.selection_after.active.affinity});
                break;
            }
            case CommandKind::InsertNewline:
            case CommandKind::InsertSoftBreak: handled=source.insert_newline();break;
            case CommandKind::DeleteBackward: handled=source.delete_backward();break;
            case CommandKind::DeleteForward: handled=source.delete_forward();break;
            case CommandKind::DeleteWordBackward: handled=source.delete_word_backward();break;
            case CommandKind::DeleteWordForward: handled=source.delete_word_forward();break;
            case CommandKind::DeleteSelection: handled=!source.selection().is_caret() && source.replace_selection({});break;
            case CommandKind::IndentListItem:
            case CommandKind::IndentText: handled=source.indent();break;
            case CommandKind::OutdentListItem:
            case CommandKind::OutdentText: handled=source.outdent();break;
            case CommandKind::FormatDocument: {
                auto formatted=format_markdown_source(source.source(),source.selection(),dialect_);
                handled=source.replace_document(std::move(formatted.source),formatted.selection);break;
            }
            case CommandKind::SelectAll: source.select_all();return true;
            case CommandKind::MoveLeft: source.move_left(command.extend_selection);return true;
            case CommandKind::MoveRight: source.move_right(command.extend_selection);return true;
            case CommandKind::MoveWordLeft: source.move_word_left(command.extend_selection);return true;
            case CommandKind::MoveWordRight: source.move_word_right(command.extend_selection);return true;
            case CommandKind::MoveUp: source.move_up(command.extend_selection);return true;
            case CommandKind::MoveDown: source.move_down(command.extend_selection);return true;
            case CommandKind::MoveLineStart: source.move_line_start(command.extend_selection);return true;
            case CommandKind::MoveLineEnd: source.move_line_end(command.extend_selection);return true;
            case CommandKind::MoveDocumentStart: source.move_document_start(command.extend_selection);return true;
            case CommandKind::MoveDocumentEnd: source.move_document_end(command.extend_selection);return true;
            case CommandKind::MoveParagraphStart: source.move_paragraph_start(command.extend_selection);return true;
            case CommandKind::MoveParagraphEnd: source.move_paragraph_end(command.extend_selection);return true;
            default:
                if (command.kind == CommandKind::CreateFootnoteDefinition
                    && find_footnote_definition(symbols_, command.footnote_label)) return false;
                handled = execute_source_markup_command(source, command, dialect_, document_, source_view_->index,
                    command.kind == CommandKind::InsertFootnote ? next_footnote_label(symbols_) : std::string{});
                break;
        }
        return handled && (source.revision() == revision || commit_source_patch_());
    }

    bool commit_source_patch_() {
        auto& view=*source_view_;
        auto patch=view.editor.take_patch();
        if (!patch) return false;
        const auto selected_before=view.index.capture(patch->selection_before);
        auto applied=apply_source_document_patch(document_,view.index,view.editor.source(),*patch);
        if (!applied) {
            if (!view.editor.apply_projection_patch(*patch,false)) std::terminate();
            return false;
        }
        applied->update_projection(view.index, document_);
        const auto selected_after=view.index.capture(patch->selection_after);
        const auto& transaction=applied->transaction;
        document_history_.push_source(transaction,selected_before,selected_after);
        finish_source_patch_(transaction);
        return true;
    }

    void finish_source_patch_(const DocumentTransaction& transaction) {
        last_document_change_=summarize_document_change(transaction.operations,true,
            transaction.revision_before,transaction.revision_after);
        refresh_derived_from_document_(*last_document_change_,transaction.operations);
        editable_fallback_ = document_editable_fallback(document_);
    }

    bool replay_history_(bool forward) {
        last_document_change_.reset();
        const auto* entry=forward ? document_history_.next_redo() : document_history_.next_undo();
        if (!entry) return false;
        const auto selected=entry->selection;
        auto change=summarize_document_change(entry->operations,forward,
            forward ? entry->revision_before : entry->revision_after,
            forward ? entry->revision_after : entry->revision_before);
        std::optional<SourceProjectionRegion> source_region;
        if (source_view_) source_region=source_region_for_operations(document_,source_view_->index,entry->operations);
        TextSelection restored=rendered_selection_.value_or(TextSelection{});
        if (!(forward ? document_history_.redo(document_,restored) : document_history_.undo(document_,restored))) return false;
        const auto* applied=forward ? document_history_.next_undo() : document_history_.next_redo();
        if (!applied) std::terminate();
        last_document_change_=std::move(change);
        refresh_derived_from_document_(*last_document_change_,applied->operations);
        editable_fallback_ = document_editable_fallback(document_);
        if (source_view_) {
            auto& view=*source_view_;
            const auto [first,last]=view.index.current_region(document_,*source_region);
            auto projection=serialize_markdown_region_projection(document_,first,last);
            auto temporary=view.editor.selection();
            const auto new_size=view.editor.source().size()-(source_region->end-source_region->begin)+projection.text.size();
            temporary.anchor=(std::min)(temporary.anchor,new_size);temporary.active=(std::min)(temporary.active,new_size);
            auto replacement=minimal_source_replacement({source_region->begin,source_region->end},
                std::u32string_view(view.editor.source()).substr(source_region->begin,source_region->end-source_region->begin),projection.text);
            if (replacement) {
                SourcePatch patch{{std::move(*replacement)},view.editor.selection(),temporary};
                if (!view.editor.apply_projection_patch(patch,true)) std::terminate();
            }
            view.index.replace(*source_region,document_,projection,last);
            if (const auto* rich=std::get_if<RenderedHistorySelection>(&selected))
                view.editor.set_selection(projected_selection_(forward ? rich->after : rich->before));
            else {
                const auto& source=std::get<SourceHistorySelection>(selected);
                view.editor.set_selection(view.index.restore(forward ? source.after : source.before));
            }
        } else {
            if (const auto* source=std::get_if<SourceHistorySelection>(&selected))
                restored=source_view_selection_in_document(document_,forward ? source->after : source->before);
            rendered_selection_=restored;
        }
        return true;
    }

    void rebuild_document_full_(
        std::string markdown,
        std::optional<std::uint64_t> requested_revision = std::nullopt,
        ParseProgressCallback progress = {}) {
        source_view_.reset();
        rendered_selection_.emplace();
        const auto revision = requested_revision.value_or(document_.revision);
        auto parsed = parse_text(revision, std::move(markdown), dialect_, std::move(progress));
        document_ = std::move(parsed.document);
        symbols_ = std::move(parsed.symbols);
        symbol_contributions_ = std::move(parsed.symbol_contributions);
        outline_ = std::move(parsed.outline);
        document_history_.clear();
        last_document_change_.reset();
        if (document_.cached_editable_order.empty()) {
            append_document_editable_destination(document_);
            rebuild_document_block_index(document_);
        }
        editable_fallback_ = document_editable_fallback(document_);
        if (auto position = first_document_text_position(document_)) {
            rendered_selection_.value() = TextSelection::caret(*position);
        }
    }

    void refresh_derived_from_document_(
        const EditorDocumentChange& change,
        const std::vector<DocumentOperation>& operations) {
        if (change.structural) {
            if (!update_document_block_index(document_, operations, change.forward)) {
                rebuild_document_block_index(document_);
            }
            // The index now describes the final tree. An intermediate payload
            // update may target a container removed later in the transaction;
            // an absent final locator is expected, not a reason to scan again.
            auto live_block = [&](NodeId id) -> const BlockNode* {
                const auto path = cached_document_block_path(document_, id);
                if (!path) return nullptr;
                const auto* block = block_at_path(document_.root, *path);
                return block && block->id == id ? block : nullptr;
            };
            bool heading_changed = change.structural_outline_may_change;
            bool symbol_contributions_changed = false;
            bool symbol_order_changed = false;
            auto inspect_moved_subtree = [&](auto& self, const BlockNode& block) -> void {
                symbol_order_changed = symbol_order_changed
                    || symbol_contributions_.by_block.contains(block.id.v);
                heading_changed = heading_changed || block.kind == BlockKind::Heading;
                if (symbol_order_changed && heading_changed) return;
                for (const auto& child : block.children) self(self, child);
            };
            for (auto moved : change.moved_roots) {
                if (const auto* block = live_block(moved)) {
                    inspect_moved_subtree(inspect_moved_subtree, *block);
                }
                if (symbol_order_changed && heading_changed) break;
            }

            for (const auto& operation : operations) {
                const auto* tree = std::get_if<DocumentTreeEdit>(&operation);
                if (!tree || tree->kind == DocumentTreeEditKind::Move) continue;
                const BlockNode* snapshot = nullptr;
                if (tree->kind == DocumentTreeEditKind::Insert) snapshot = &tree->after;
                else if (tree->kind == DocumentTreeEditKind::Remove) snapshot = &tree->before;
                else snapshot = tree->after.id.v != 0 ? &tree->after : &tree->before;
                if (!snapshot || snapshot->id.v == 0) continue;
                symbol_contributions_changed = erase_document_symbol_contributions(
                    *snapshot, symbol_contributions_) || symbol_contributions_changed;
                const bool live_expected = tree->kind == DocumentTreeEditKind::UpdatePayload
                    || (tree->kind == DocumentTreeEditKind::Insert && change.forward)
                    || (tree->kind == DocumentTreeEditKind::Remove && !change.forward);
                if (live_expected) {
                    const auto* live = live_block(snapshot->id);
                    if (!live) continue;
                    if (tree->kind == DocumentTreeEditKind::UpdatePayload) {
                        symbol_contributions_changed = update_document_symbol_contribution(
                            *live, symbol_contributions_) || symbol_contributions_changed;
                    } else {
                        symbol_contributions_changed = update_document_symbol_contributions(
                            *live, symbol_contributions_) || symbol_contributions_changed;
                    }
                }
            }
            std::unordered_set<std::uint64_t> refreshed;
            for (const auto& operation : change.text_operations) {
                const auto& edit = change.forward ? operation.forward : operation.inverse;
                if (!refreshed.insert(edit.container_id.v).second) continue;
                if (const auto* block = live_block(edit.container_id)) {
                    heading_changed = heading_changed || block->kind == BlockKind::Heading;
                    symbol_contributions_changed = update_document_symbol_contribution(
                        *block, symbol_contributions_) || symbol_contributions_changed;
                }
            }
            if (symbol_contributions_changed || symbol_order_changed) {
                symbols_ = project_document_symbol_index(document_, symbol_contributions_);
            }
            if (heading_changed) {
                outline_ = build_outline_from_headings(
                    document_.revision, symbols_.headings);
            }
            outline_.revision = document_.revision;
            return;
        }

        bool heading_changed = false;
        bool symbol_contributions_changed = false;
        std::unordered_set<std::uint64_t> refreshed;
        for (const auto& operation : change.text_operations) {
            const auto& edit = change.forward ? operation.forward : operation.inverse;
            if (!refreshed.insert(edit.container_id.v).second) continue;
            if (const auto* block = find_document_block(document_, edit.container_id)) {
                heading_changed = heading_changed || block->kind == BlockKind::Heading;
                symbol_contributions_changed = update_document_symbol_contribution(
                    *block, symbol_contributions_) || symbol_contributions_changed;
            }
        }
        if (symbol_contributions_changed) {
            symbols_ = project_document_symbol_index(document_, symbol_contributions_);
        }
        if (heading_changed) {
            outline_ = build_outline_from_headings(document_.revision, symbols_.headings);
        }
        outline_.revision = document_.revision;
    }

    void apply_document_transaction_(DocumentTransaction& transaction) {
        if (transaction.revision_before == transaction.revision_after) {
            rendered_selection_.value() = transaction.selection_after;
            return;
        }
        if (editable_fallback_) {
            materialize_document_editable_fallback(document_, *editable_fallback_, transaction);
        }
        // Newly inserted owners do not have their final locators until the
        // structural index update below. A normal command already supplies a
        // valid owner; do not turn that into a full-tree lookup on every edit.
        if (transaction.selection_after.active.container_id.v == 0) {
            if (const auto fallback = ensure_document_editable_destination(document_, &transaction.operations)) {
                transaction.selection_after = TextSelection::caret(*fallback);
            }
        }
        refresh_table_calculations(document_, transaction, table_calculations_);
        document_history_.push(transaction);
        rendered_selection_.value() = transaction.selection_after;
        last_document_change_ = summarize_document_change(
            transaction.operations,
            true,
            transaction.revision_before,
            transaction.revision_after);
        refresh_derived_from_document_(*last_document_change_, transaction.operations);
        editable_fallback_ = document_editable_fallback(document_);
    }

};

} // namespace folia
