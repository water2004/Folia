#include <array>
#include <string>
#include "support/folia_test.hpp"

import folia.core.command;
import folia.core.document_edit;
import folia.core.editor;
import folia.core.source_editor;
import folia.markdown.ast;
import folia.markdown.document;
import folia.markdown.instrumentation;
import folia.markdown.selection;
import folia.markdown.serializer;
import folia.markdown.text_edit;
import folia.markdown.utf;

using namespace folia;
using namespace boost::ut;

suite document_edit_tests = [] {
    "external Markdown edits keep the selected text and undo as one step across views"_test = [] {
        const std::u32string before = U"# 计划\r\n\r\n> - 甲🙂项目\r\n\r\nmiddle\r\n\r\nend";
        const std::u32string after = U"# 行程安排\r\n\r\n> - 甲🙂项目\r\n\r\nmiddle\r\n\r\n## 结语\r\n\r\n结束。\r\n";
        const auto initial = before.find(U"计划");
        const auto final = before.find(U"end");
        const std::array edits{
            SourceReplacement{{initial, initial + 2}, U"行程安排"},
            SourceReplacement{{final, before.size()}, U"## 结语\r\n\r\n结束。\r\n"}};
        for (const auto snapshot_source : {false, true}) {
            for (const auto apply_source : {false, true}) {
                Editor editor(cps_to_utf8(before));
                expect(fatal(editor.document().root.children.size() == 4u));
                const auto middle = editor.document().root.children[2].id;
                const TextSelection selected{{middle, 5, TextAffinity::Upstream}, {middle, 1}};
                editor.set_selection(selected);
                if (snapshot_source) expect(fatal(editor.enter_source_mode()));
                MarkdownEditSnapshot snapshot;
                expect(editor.markdown_snapshot_utf8(snapshot) == cps_to_utf8(before));
                if (!snapshot_source && apply_source) expect(fatal(editor.enter_source_mode()));
                if (snapshot_source && !apply_source) expect(fatal(editor.exit_source_mode()));
                const auto state = editor.content_state();
                reset_core_operation_counters();
                expect(fatal(editor.apply_document_edits(edits, snapshot)));
                const auto counters = read_core_operation_counters();
                expect(counters.full_document_parses == 0u && counters.full_document_serializations == 0u);
                expect((editor.source_editor() != nullptr) == apply_source);
                expect(editor.content_state() != state);
                expect(editor.selected_text_cps() == U"iddl");
                expect(serialize_markdown_cps(editor.document()) == after);
                expect(validate_document(editor.document()).empty());
                if (apply_source) expect(fatal(editor.exit_source_mode()));
                else expect(fatal(editor.enter_source_mode()));
                expect(fatal(editor.undo()));
                expect(editor.content_state() == state && !editor.has_undo());
                expect(editor.text_cps() == before);
                expect(fatal(editor.redo()));
                expect(editor.text_cps() == after);
                if (editor.source_editor()) expect(fatal(editor.exit_source_mode()));
                expect(editor.selection() == selected);
                expect(editor.document().root.children[2].id == middle);
            }
        }
    };

    "external Markdown edits reject a bad batch before changing the document or selection"_test = [] {
        for (const auto source : {false, true}) {
            Editor editor("abcd");
            editor.set_caret({editor.document().root.children.front().id, 2});
            if (source) expect(fatal(editor.enter_source_mode()));
            MarkdownEditSnapshot snapshot;
            editor.markdown_snapshot_utf8(snapshot);
            for (const auto& invalid : {
                std::array{SourceReplacement{{0, 2}, U"x"}, SourceReplacement{{1, 3}, U"y"}},
                std::array{SourceReplacement{{0, 0}, U"!"}, SourceReplacement{{0, 3}, U"y"}},
                std::array{SourceReplacement{{0, 1}, U"x"}, SourceReplacement{{3, 5}, U"y"}},
                std::array{SourceReplacement{{3, 4}, U"x"}, SourceReplacement{{1, 2}, U"y"}},
                std::array{SourceReplacement{{0, 1}, U"a"}, SourceReplacement{{1, 2}, U"b"}},
            }) {
                expect(!editor.apply_document_edits(invalid, snapshot));
                expect(editor.content_state() == snapshot.content_state && !editor.has_undo());
                expect(editor.text_utf8() == "abcd");
                expect((source ? editor.source_editor()->selection().active : editor.selection().active.source_offset) == 2u);
            }
        }
    };

    "external Markdown edits reject a new branch even with the same revision"_test = [] {
        Editor editor("base");
        expect(fatal(editor.execute_command(Command::InsertText(U"X"))));
        MarkdownEditSnapshot snapshot;
        expect(editor.markdown_snapshot_utf8(snapshot) == "Xbase");
        const auto revision = editor.revision();
        expect(fatal(editor.undo()));
        expect(fatal(editor.execute_command(Command::InsertText(U"Y"))));
        expect(editor.revision() == revision);
        const std::array edits{SourceReplacement{{0, 1}, U"Z"}};
        expect(!editor.apply_document_edits(edits, snapshot));
        expect(editor.markdown_utf8() == "Ybase");
        expect(fatal(editor.undo()));
        expect(editor.markdown_utf8() == "base");
    };

    "external Markdown edits create draft contents and edit a fresh document without a snapshot"_test = [] {
        Editor editor;
        const std::u32string text = U"# Draft\n\n> - A\n> - B\n\n🙂\n\nNext\n\nLast";
        const std::array create{SourceReplacement{{0, 0}, text}};
        expect(fatal(editor.apply_document_edits(create)));
        expect(editor.text_cps() == text);
        const auto first = editor.document().root.children.front().id;
        editor.set_caret({first, 2});
        const auto selected = editor.selection();
        const auto offset = text.find(U"Next");
        const std::array edits{SourceReplacement{{offset, offset + 4}, U"next line"}};
        reset_core_operation_counters();
        expect(fatal(editor.apply_document_edits(edits)));
        const auto counters = read_core_operation_counters();
        expect(counters.full_document_parses == 0u && counters.full_document_serializations == 0u);
        expect(editor.selection() == selected);
        expect(editor.markdown_utf8() == cps_to_utf8(U"# Draft\n\n> - A\n> - B\n\n🙂\n\nnext line\n\nLast"));
        expect(fatal(editor.undo()));
        expect(editor.text_cps() == text);
        expect(fatal(editor.undo()));
        expect(editor.text_cps().empty());
    };

    "external Markdown edits preserve a reverse selection over changed text"_test = [] {
        for (const auto source : {false, true}) {
            Editor editor("abc def ghi");
            const auto owner = editor.document().root.children.front().id;
            const TextSelection selection{{owner, 7, TextAffinity::Upstream}, {owner, 4}};
            editor.set_selection(selection);
            if (source) expect(fatal(editor.enter_source_mode()));
            const std::array edits{
                SourceReplacement{{0, 3}, U"abcde"}, SourceReplacement{{4, 7}, U"xyz!"}};
            expect(fatal(editor.apply_document_edits(edits)));
            expect(editor.selected_text_cps() == U"xyz!");
            if (source) expect(fatal(editor.exit_source_mode()));
            expect(editor.selection().anchor.source_offset == 10u && editor.selection().active.source_offset == 6u);
            expect(fatal(editor.undo()));
            expect(editor.selection() == selection);
        }
    };
};
