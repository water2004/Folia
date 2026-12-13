#include "support/folia_test.hpp"
import folia.markdown.ast;
import folia.core.command;
import folia.core.document_edit;
import folia.core.editor;
import folia.core.source_editor;
import folia.markdown.document;
import folia.markdown.instrumentation;
import folia.markdown.selection;
import folia.markdown.serializer;
import folia.markdown.utf;
import folia.core.source_patch;

using namespace folia;
using namespace boost::ut;

suite source_patch_boundary_tests = [] {

"source deletion of a final paragraph body transfers newline ownership"_test = [] {
    for (const auto ending : {std::u32string{U"\n"}, std::u32string{U"\r\n"}, std::u32string{U"\r"}}) {
        const auto before = U"a" + ending + ending + U"b" + ending + ending + U"c" + ending + ending + U"d";
        const auto expected = before.substr(0, before.size() - 1);
        for (const auto backward : {false, true}) {
            Editor editor(cps_to_utf8(before));
            expect(fatal(editor.enter_source_mode()));
            const auto selection = SourceSelection::caret(before.size() - (backward ? 0 : 1));
            editor.set_source_selection(selection);
            reset_core_operation_counters();
            expect(fatal(editor.execute_command({.kind = backward
                ? CommandKind::DeleteBackward : CommandKind::DeleteForward})));
            const auto counters = read_core_operation_counters();
            expect(counters.full_document_parses == 0u && counters.full_document_serializations == 0u);
            expect(editor.source_editor()->source() == expected);
            expect(validate_document(editor.document()).empty());
            expect(editor.undo());
            expect(editor.source_editor()->source() == before);
            expect(editor.source_editor()->selection() == selection);
            expect(editor.redo());
            expect(editor.exit_source_mode());
            expect(editor.markdown_utf8() == cps_to_utf8(expected));
        }
    }
};

"source_patch keeps whitespace-only separators between paragraphs"_test = [] {
    for (const auto ending : {std::u32string{U"\n"}, std::u32string{U"\r\n"}, std::u32string{U"\r"}}) {
        const auto space_run = ending + U"  " + ending + U"\t" + ending + U" \t" + ending + ending;
        const auto before = U"first" + space_run + U"second" + space_run + U"# tail";
        for (const auto offset : {std::size_t{0}, before.find(U"second")}) {
            Editor editor(cps_to_utf8(before));
            expect(fatal(editor.enter_source_mode()));
            auto expected = before;
            expected.insert(offset, U"x");
            const Editor reopened(cps_to_utf8(expected));

            reset_core_operation_counters();
            expect(fatal(editor.replace_source({offset,offset}, U"x")));
            const auto counters = read_core_operation_counters();
            expect(counters.full_document_parses == 0u && counters.full_document_serializations == 0u);
            const auto& blocks = editor.document().root.children;
            const auto& reopened_blocks = reopened.document().root.children;
            expect(fatal(blocks.size() == reopened_blocks.size()));
            for (std::size_t i = 0; i < blocks.size(); ++i) {
                expect(blocks[i].kind == reopened_blocks[i].kind);
                expect(blocks[i].separator_before == reopened_blocks[i].separator_before);
                expect(blocks[i].inline_content().source == reopened_blocks[i].inline_content().source);
            }
            expect(serialize_markdown_cps(editor.document()) == expected);
            expect(fatal(editor.undo()));
            expect(serialize_markdown_cps(editor.document()) == before);
            expect(fatal(editor.redo()));
            expect(serialize_markdown_cps(editor.document()) == expected);
        }
    }
};

"source_patch preserves a literal suffix on a display math line"_test = [] {
    for (const std::u32string math : {U"$$a$$# suffix", U"\\[a\\]- suffix"}) {
        const auto before = U"intro\r\n\r\n" + math + U"\r\n\r\nbody\r\n\r\ntail";
        auto expected = before;
        const auto offset = before.find(U"body");
        expected.insert(offset, U"x");
        for (const bool source_mode : {false, true}) {
            Editor editor(cps_to_utf8(before));
            const auto& initial = editor.document().root.children;
            expect(fatal(initial.size() == 5u));
            const auto suffix = initial[2].id;
            const auto literal = initial[2].inline_content().source;
            editor.set_caret({initial[3].id, 0});
            if (source_mode) expect(fatal(editor.enter_source_mode()));

            reset_core_operation_counters();
            const Command command = source_mode ? Command::InsertText(U"x")
                : Command{.kind = CommandKind::ReplaceMarkdownAtCaret, .text = U"x"};
            expect(fatal(editor.execute_command(command)));
            const auto counters = read_core_operation_counters();
            expect(counters.full_document_parses == 0u && counters.full_document_serializations == 0u);
            const auto& blocks = editor.document().root.children;
            expect(fatal(blocks.size() == 5u));
            expect(blocks[2].kind == BlockKind::Paragraph);
            expect(blocks[2].inline_content().source == literal);
            expect(blocks[2].id == suffix);
            expect(serialize_markdown_cps(editor.document()) == expected);
            expect(fatal(editor.undo()));
            expect(serialize_markdown_cps(editor.document()) == before);
            expect(fatal(editor.redo()));
            expect(serialize_markdown_cps(editor.document()) == expected);
        }
    }
};

"source_patch writes literal block syntax and line endings verbatim"_test = [] {
    struct EditCase {
        std::u32string_view before;
        std::u32string_view removed;
        std::u32string_view inserted;
    };
    for (const EditCase& test : {
        EditCase{U"intro\n\n[[toc]\n\ntail", U"[[toc]", U"[[toc]]"},
        EditCase{U"intro\r\n\r\n[^x]:\r\n    body\r\n\r\ntail", U"    body", U"\tbody"},
        EditCase{U"intro\n\n> - a\n>   b\n  lazy\n\ntail", U"- a", U"- "},
        EditCase{U"intro\r\n\r\n<!-- comment -->\r\n\r\n", U"-->", U""},
        EditCase{U"> <!-- comment -->\r\n> \r\n>\r\n\r\ntail", U"-->", U""},
        EditCase{U"- <!-- comment -->\n  \n  \n\ntail", U"-->", U""},
        EditCase{U"[^x]: author\n\t<!-- comment -->\n\t\n\ttext\n\ntail", U"-->", U""},
    }) {
        Editor editor(cps_to_utf8(test.before));
        expect(fatal(editor.enter_source_mode()));
        const auto offset = test.before.find(test.removed);
        auto expected = std::u32string(test.before);
        expected.replace(offset, test.removed.size(), test.inserted);

        reset_core_operation_counters();
        expect(fatal(editor.replace_source({offset, offset + test.removed.size()}, std::u32string(test.inserted))));
        const auto counters = read_core_operation_counters();
        expect(counters.full_document_parses == 0u && counters.full_document_serializations == 0u);
        expect(editor.source_editor()->source() == expected);
        expect(serialize_markdown_cps(editor.document()) == expected);
        expect(fatal(editor.undo()));
        expect(serialize_markdown_cps(editor.document()) == test.before);
        expect(fatal(editor.redo()));
        expect(serialize_markdown_cps(editor.document()) == expected);
        const Editor reopened(cps_to_utf8(expected));
        expect(serialize_markdown_cps(reopened.document()) == expected);
    }
};

"streamed source patches keep source and positions while syntax is incomplete"_test = [] {
    Editor editor("intro");
    auto stream = editor.begin_markdown_stream();
    const auto first = editor.document().root.children.front().id;
    const TextPosition cursor{first, 2, TextAffinity::Downstream};
    editor.set_caret(cursor);
    std::u32string expected = U"intro";
    for (const std::u32string_view chunk : {
        U"\r", U"\n\r\n> - ", U"\r\n>   body", U"\r\n  lazy", U"\r\n\r\n[[toc]", U"]",
        U"\r\n\r\n> [!NOTE", U"]", U"\r\n\r\n\\[\r\nx+1", U"\r\n\\]\r\n\r\n", U"<!-- incomplete\r\n", U"\r\n"
    }) {
        expected += chunk;
        reset_core_operation_counters();
        expect(editor.append_markdown(stream, chunk).has_value());
        const auto counters = read_core_operation_counters();
        expect(counters.full_document_parses == 0u && counters.full_document_serializations == 0u);
        expect(stream.accepted == expected.size());
        expect(stream.index.size() == expected.size());
        expect(editor.selection().active == cursor);
        expect(serialize_markdown_cps(editor.document()) == expected);
    }
};

"source_patch history replays body edits together with the document ending"_test = [] {
    const std::u32string original = U"first\n\nsecond\n\nthird\n\nlast";
    const std::u32string changed = U"xirst\n\nsecond\n\nthird\n\nlast\r\n";
    Editor editor(cps_to_utf8(original));
    expect(fatal(editor.enter_source_mode()));
    const std::array edits{SourceReplacement{{0, 1}, U"x"},
        SourceReplacement{{original.size(), original.size()}, U"\r\n"}};
    expect(fatal(editor.replace_all_source(edits)));
    expect(serialize_markdown_cps(editor.document()) == changed);
    expect(fatal(editor.undo()));
    expect(editor.source_editor()->source() == original);
    expect(fatal(editor.redo()));
    expect(editor.source_editor()->source() == changed);
};

"source_patch keeps nested leaf identities for ordinary text input"_test = [] {
    const std::u32string original = U"intro\n\n> - first\n> - second\n\ntail";
    Editor editor(cps_to_utf8(original));
    const auto& items = editor.document().root.children[1].children.front().children;
    expect(fatal(items.size() == 2u));
    const auto first = items[0].children.front().id;
    const auto second = items[1].children.front().id;
    expect(fatal(editor.enter_source_mode()));
    const auto offset = original.find(U"first") + 2;
    expect(fatal(editor.replace_source({offset, offset}, U"X")));

    const auto& edited = editor.document().root.children[1].children.front().children;
    expect(fatal(edited.size() == 2u));
    expect(edited[0].children.front().id == first);
    expect(edited[1].children.front().id == second);
    auto expected = original;
    expected.insert(offset, U"X");
    expect(serialize_markdown_cps(editor.document()) == expected);
    expect(fatal(editor.undo()));
    expect(serialize_markdown_cps(editor.document()) == original);
};

};
