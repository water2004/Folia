// folia.platform.editor_shortcuts — deterministic configurable shortcut model.
export module folia.platform.editor_shortcuts;
import std;
export import folia.platform.editor_input_command;

export namespace folia::platform::editor {

enum class EditorShortcutScope {
    Global,
    Code,
    Math,
    Table,
};

enum class EditorShortcutActionKind {
    BuiltIn,
    InsertSnippet,
};

struct EditorShortcutBinding {
    std::string id;
    std::string action_id;
    std::string custom_name;
    EditorShortcutActionKind action_kind = EditorShortcutActionKind::BuiltIn;
    EditorShortcutScope scope = EditorShortcutScope::Global;
    std::optional<EditorKeyGesture> gesture;
    std::u32string snippet;

    bool operator==(EditorShortcutBinding const&) const = default;
};

inline std::optional<std::size_t> resolve_editor_shortcut(
    std::span<EditorShortcutBinding const> bindings,
    EditorKeyGesture gesture,
    EditorShortcutScope active_scope) {
    auto find = [&](EditorShortcutScope scope) -> std::optional<std::size_t> {
        for (std::size_t index = 0; index < bindings.size(); ++index) {
            auto const& binding = bindings[index];
            if (binding.scope == scope && binding.gesture && *binding.gesture == gesture)
                return index;
        }
        return std::nullopt;
    };
    if (active_scope != EditorShortcutScope::Global) {
        if (auto exact = find(active_scope)) return exact;
    }
    return find(EditorShortcutScope::Global);
}

inline std::optional<std::size_t> find_editor_shortcut_conflict(
    std::span<EditorShortcutBinding const> bindings,
    EditorKeyGesture gesture,
    EditorShortcutScope scope,
    std::optional<std::size_t> excluded = std::nullopt) {
    for (std::size_t index = 0; index < bindings.size(); ++index) {
        if (excluded && *excluded == index) continue;
        auto const& binding = bindings[index];
        if (binding.scope == scope && binding.gesture && *binding.gesture == gesture)
            return index;
    }
    return std::nullopt;
}

inline EditorShortcutBinding built_in_shortcut(
    std::string id,
    std::string action_id,
    EditorKeyGesture gesture,
    EditorShortcutScope scope = EditorShortcutScope::Global) {
    return {
        .id = std::move(id),
        .action_id = std::move(action_id),
        .scope = scope,
        .gesture = gesture,
    };
}

inline EditorShortcutBinding unassigned_shortcut(
    std::string id,
    std::string action_id,
    EditorShortcutScope scope = EditorShortcutScope::Global) {
    return {
        .id = std::move(id),
        .action_id = std::move(action_id),
        .scope = scope,
        .gesture = std::nullopt,
    };
}

inline std::vector<EditorShortcutBinding> default_editor_shortcuts() {
    using K = EditorKey;
    using S = EditorShortcutScope;
    auto ctrl = [](K key, bool shift = false, bool alt = false) {
        return EditorKeyGesture{key, true, shift, alt};
    };
    return {
        built_in_shortcut("agent.inline", "agent.inline", EditorKeyGesture{K::I, false, false, true}),
        built_in_shortcut("agent.beside", "agent.beside", ctrl(K::I, false, true)),
        built_in_shortcut("agent.next_edit", "agent.next_edit", EditorKeyGesture{K::F7}),
        built_in_shortcut("agent.previous_edit", "agent.previous_edit", EditorKeyGesture{K::F7, false, true}),
        built_in_shortcut("file.new", "file.new", ctrl(K::N)),
        built_in_shortcut("file.open", "file.open", ctrl(K::O)),
        built_in_shortcut("file.open_folder", "file.open_folder", ctrl(K::O, true)),
        built_in_shortcut("file.close", "file.close", ctrl(K::W)),
        built_in_shortcut("view.next_tab", "view.next_tab", ctrl(K::Tab)),
        built_in_shortcut("view.previous_tab", "view.previous_tab", ctrl(K::Tab, true)),
        built_in_shortcut("file.save", "file.save", ctrl(K::S)),
        unassigned_shortcut("file.save_as", "file.save_as"),
        unassigned_shortcut("file.export_pdf", "file.export_pdf"),
        built_in_shortcut("file.reload", "file.reload", EditorKeyGesture{K::F5}),
        built_in_shortcut("search.find", "search.find", ctrl(K::F)),
        built_in_shortcut("search.replace", "search.replace", ctrl(K::H)),
        built_in_shortcut("edit.copy", "edit.copy", ctrl(K::C)),
        built_in_shortcut("edit.cut", "edit.cut", ctrl(K::X)),
        built_in_shortcut("edit.paste", "edit.paste", ctrl(K::V)),
        built_in_shortcut("edit.select_all", "edit.select_all", ctrl(K::A)),
        built_in_shortcut("history.undo", "history.undo", ctrl(K::Z)),
        built_in_shortcut("history.redo_shift", "history.redo", ctrl(K::Z, true)),
        built_in_shortcut("history.redo_y", "history.redo", ctrl(K::Y)),
        built_in_shortcut("format.strong", "format.strong", ctrl(K::B)),
        built_in_shortcut("format.emphasis", "format.emphasis", ctrl(K::I)),
        unassigned_shortcut("format.strikethrough", "format.strikethrough"),
        unassigned_shortcut("format.inline_code", "format.inline_code"),
        built_in_shortcut(
            "format.document",
            "format.document",
            EditorKeyGesture{K::F, false, true, true}),
        built_in_shortcut("block.quote", "block.quote", ctrl(K::Q)),
        built_in_shortcut("block.table", "block.table", ctrl(K::T)),
        unassigned_shortcut("block.code", "block.code"),
        unassigned_shortcut("math.inline", "math.inline"),
        unassigned_shortcut("math.block", "math.block"),
        unassigned_shortcut("insert.link", "insert.link"),
        unassigned_shortcut("insert.image", "insert.image"),
        unassigned_shortcut("insert.footnote", "insert.footnote"),
        unassigned_shortcut("insert.toc", "insert.toc"),
        unassigned_shortcut("callout.note", "callout.note"),
        unassigned_shortcut("callout.tip", "callout.tip"),
        unassigned_shortcut("callout.warning", "callout.warning"),
        unassigned_shortcut("view.source_mode", "view.source_mode"),
        built_in_shortcut("block.heading1", "block.heading1", ctrl(K::Number1)),
        built_in_shortcut("block.heading2", "block.heading2", ctrl(K::Number2)),
        built_in_shortcut("block.ordered_list", "block.ordered_list", ctrl(K::Number7)),
        built_in_shortcut("block.unordered_list", "block.unordered_list", ctrl(K::Number8)),
        built_in_shortcut("block.task_list", "block.task_list", ctrl(K::Number9)),
        built_in_shortcut("nav.document_start", "nav.document_start", ctrl(K::Home)),
        built_in_shortcut("nav.document_start_select", "nav.document_start_select", ctrl(K::Home, true)),
        built_in_shortcut("nav.document_end", "nav.document_end", ctrl(K::End)),
        built_in_shortcut("nav.document_end_select", "nav.document_end_select", ctrl(K::End, true)),
        built_in_shortcut("nav.word_left", "nav.word_left", ctrl(K::Left)),
        built_in_shortcut("nav.word_left_select", "nav.word_left_select", ctrl(K::Left, true)),
        built_in_shortcut("nav.word_right", "nav.word_right", ctrl(K::Right)),
        built_in_shortcut("nav.word_right_select", "nav.word_right_select", ctrl(K::Right, true)),
        built_in_shortcut("nav.paragraph_start", "nav.paragraph_start", ctrl(K::Up)),
        built_in_shortcut("nav.paragraph_start_select", "nav.paragraph_start_select", ctrl(K::Up, true)),
        built_in_shortcut("nav.paragraph_end", "nav.paragraph_end", ctrl(K::Down)),
        built_in_shortcut("nav.paragraph_end_select", "nav.paragraph_end_select", ctrl(K::Down, true)),
        built_in_shortcut("edit.delete_word_backward", "edit.delete_word_backward", ctrl(K::Back)),
        built_in_shortcut("edit.delete_word_forward", "edit.delete_word_forward", ctrl(K::DeleteKey)),
        built_in_shortcut("table.row_above", "table.row_above", ctrl(K::Up), S::Table),
        built_in_shortcut("table.row_below", "table.row_below", ctrl(K::Down), S::Table),
        built_in_shortcut("table.column_left", "table.column_left", ctrl(K::Left), S::Table),
        built_in_shortcut("table.column_right", "table.column_right", ctrl(K::Right), S::Table),
        built_in_shortcut("table.row_move_up", "table.row_move_up", ctrl(K::Up, false, true), S::Table),
        built_in_shortcut("table.row_move_down", "table.row_move_down", ctrl(K::Down, false, true), S::Table),
        built_in_shortcut("table.column_move_left", "table.column_move_left", ctrl(K::Left, false, true), S::Table),
        built_in_shortcut("table.column_move_right", "table.column_move_right", ctrl(K::Right, false, true), S::Table),
        built_in_shortcut("table.row_delete", "table.row_delete", ctrl(K::Back), S::Table),
        built_in_shortcut("table.column_delete", "table.column_delete", ctrl(K::DeleteKey), S::Table),
    };
}

// Merge persisted customizations with newly added defaults without turning
// an existing customization into a settings-load error. Only byte-for-byte
// stock global table bindings migrate to the table scope.
inline std::vector<EditorShortcutBinding> merge_editor_shortcut_settings(
    std::span<const EditorShortcutBinding> saved) {
    auto result = default_editor_shortcuts();
    std::unordered_set<std::string> seen;
    for (auto binding : saved) {
        if (!seen.insert(binding.id).second) throw std::runtime_error("duplicate shortcut id");
        auto existing = std::ranges::find(result, binding.id, &EditorShortcutBinding::id);
        if (existing != result.end()) {
            if (existing->scope == EditorShortcutScope::Table) {
                auto previous_default = *existing;
                previous_default.scope = EditorShortcutScope::Global;
                if (binding == previous_default) binding = *existing;
            }
            *existing = std::move(binding);
        } else result.push_back(std::move(binding));
    }
    for (std::size_t index = 0; index < result.size(); ++index) {
        auto& binding = result[index];
        if (!binding.gesture) continue;
        auto other = find_editor_shortcut_conflict(result, *binding.gesture, binding.scope, index);
        if (!other) continue;
        if (!seen.contains(binding.id)) binding.gesture.reset();
        else if (!seen.contains(result[*other].id)) result[*other].gesture.reset();
        else throw std::runtime_error("conflicting shortcut gestures");
    }
    return result;
}

inline EditorInputAction editor_shortcut_input_action(std::string_view action_id) {
    auto execute = [](folia::CommandKind kind) {
        auto command = folia::Command{};
        command.kind = kind;
        return EditorInputAction{EditorInputActionKind::ExecuteCommand, std::move(command)};
    };
    if (action_id == "edit.copy") return {.kind = EditorInputActionKind::Copy};
    if (action_id == "edit.cut") return {.kind = EditorInputActionKind::Cut};
    if (action_id == "edit.paste") return {.kind = EditorInputActionKind::Paste};
    if (action_id == "edit.select_all") return execute(folia::CommandKind::SelectAll);
    if (action_id == "edit.delete_word_backward") return execute(folia::CommandKind::DeleteWordBackward);
    if (action_id == "edit.delete_word_forward") return execute(folia::CommandKind::DeleteWordForward);
    if (action_id == "history.undo") return execute(folia::CommandKind::Undo);
    if (action_id == "history.redo") return execute(folia::CommandKind::Redo);
    if (action_id == "format.strong") return execute(folia::CommandKind::ToggleStrong);
    if (action_id == "format.emphasis") return execute(folia::CommandKind::ToggleEmphasis);
    if (action_id == "format.strikethrough") return execute(folia::CommandKind::ToggleStrikethrough);
    if (action_id == "format.inline_code") return execute(folia::CommandKind::ToggleInlineCode);
    if (action_id == "format.document") return execute(folia::CommandKind::FormatDocument);
    if (action_id == "block.quote") return execute(folia::CommandKind::ToggleBlockQuote);
    if (action_id == "block.code") return execute(folia::CommandKind::InsertCodeBlock);
    if (action_id == "block.ordered_list") return execute(folia::CommandKind::ToggleOrderedList);
    if (action_id == "block.unordered_list") return execute(folia::CommandKind::ToggleUnorderedList);
    if (action_id == "block.task_list") return execute(folia::CommandKind::ToggleTaskList);
    if (action_id == "math.inline") return execute(folia::CommandKind::InsertMathInline);
    if (action_id == "math.block") return execute(folia::CommandKind::InsertMathBlock);
    if (action_id == "insert.footnote") return execute(folia::CommandKind::InsertFootnote);
    if (action_id == "insert.toc") return execute(folia::CommandKind::InsertToc);
    if (action_id == "table.row_above") return execute(folia::CommandKind::InsertTableRowAbove);
    if (action_id == "table.row_below") return execute(folia::CommandKind::InsertTableRowBelow);
    if (action_id == "table.column_left") return execute(folia::CommandKind::InsertTableColumnLeft);
    if (action_id == "table.column_right") return execute(folia::CommandKind::InsertTableColumnRight);
    if (action_id == "table.row_move_up") return execute(folia::CommandKind::MoveTableRowUp);
    if (action_id == "table.row_move_down") return execute(folia::CommandKind::MoveTableRowDown);
    if (action_id == "table.column_move_left") return execute(folia::CommandKind::MoveTableColumnLeft);
    if (action_id == "table.column_move_right") return execute(folia::CommandKind::MoveTableColumnRight);
    if (action_id == "table.row_delete") return execute(folia::CommandKind::DeleteTableRow);
    if (action_id == "table.column_delete") return execute(folia::CommandKind::DeleteTableColumn);

    auto action = EditorInputAction{};
    if (action_id == "insert.link") {
        action = execute(folia::CommandKind::InsertLink);
        action.command.href = U"https://";
    } else if (action_id == "callout.note" || action_id == "callout.tip"
        || action_id == "callout.warning") {
        action = execute(folia::CommandKind::ToggleCallout);
        action.command.callout_kind = action_id == "callout.note" ? U"NOTE"
            : action_id == "callout.tip" ? U"TIP" : U"WARNING";
    } else if (action_id == "block.table") {
        action = execute(folia::CommandKind::InsertTable);
        action.command.rows = 2;
        action.command.cols = 3;
    } else if (action_id == "block.heading1" || action_id == "block.heading2") {
        action = execute(folia::CommandKind::SetHeading);
        action.command.level = action_id.back() == '1' ? 1 : 2;
    } else if (action_id.starts_with("nav.word_")) {
        action = execute(action_id.starts_with("nav.word_left")
            ? folia::CommandKind::MoveWordLeft : folia::CommandKind::MoveWordRight);
        action.command.extend_selection = action_id.ends_with("_select");
    } else if (action_id.starts_with("nav.paragraph_")) {
        action = execute(action_id.starts_with("nav.paragraph_start")
            ? folia::CommandKind::MoveParagraphStart : folia::CommandKind::MoveParagraphEnd);
        action.command.extend_selection = action_id.ends_with("_select");
    } else if (action_id.starts_with("nav.document_")) {
        action = execute(action_id.contains("start")
            ? folia::CommandKind::MoveDocumentStart
            : folia::CommandKind::MoveDocumentEnd);
        action.command.extend_selection = action_id.ends_with("_select");
    }
    return action;
}

} // namespace folia::platform::editor
