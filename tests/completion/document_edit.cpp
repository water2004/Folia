#include "support/folia_test.hpp"

import folia.ai.agent.document_edit;

namespace {
    using namespace boost::ut;
    using namespace folia::ai::agent;

    DocumentEdit Plan(std::string_view source, std::initializer_list<DocumentReplacement> replacements) {
        return PlanDocumentEdit(source, std::span(replacements.begin(), replacements.size()));
    }

    suite document_edit_tests = [] {
        "agent document edits use source scalars and the same snapshot for every match"_test = [] {
            auto edit = Plan("🐈主题\r\néxyz", {{"xyz", "主题"}, {"主题", "xyz"}});
            expect(fatal(edit.changes.size() == 2_u));
            expect(edit.changes[0].start == 1_u && edit.changes[0].end == 3_u);
            expect(edit.firstByte == 4_u);
            expect(edit.changes[0].firstByte == 4_u && edit.changes[0].lastByte == 10_u);
            expect(edit.changes[1].firstByte == 15_u && edit.changes[1].lastByte == 18_u);
            expect(edit.changes[1].start == 7_u && edit.changes[1].end == 10_u);
            expect(edit.changes[0].replacement == "xyz" && edit.changes[1].replacement == "主题");
            expect(edit.preview.contains("-🐈主题\n-éxyz\n"));
            expect(edit.preview.contains("+🐈xyz\n+é主题\n"));
            expect(edit.addedLines == 2_u && edit.removedLines == 2_u);
        };

        "agent document edits preserve local line endings and untouched anchors"_test = [] {
            auto edit = Plan("top\r\none\ntwo\rthree\r\nend", {{"one\ntwo\nthree\n", "first\nsecond\nthird\n"}});
            expect(fatal(edit.changes.size() == 1_u));
            expect(edit.changes[0].start == 5_u && edit.changes[0].end == 20_u);
            expect(edit.changes[0].replacement == "first\nsecond\rthird\r\n");
            auto insertion = Plan("a\r\nb\nc", {{"a\nb\nc", "a\nx\nb\nc"}});
            expect(insertion.changes.front().replacement == "a\r\nx\r\nb\nc");
            expect(insertion.addedLines == 1_u && insertion.removedLines == 0_u);
            expect(insertion.preview.starts_with("@@ -1,3 +1,4 @@\n a\n+x\n b\n c\n"));
            expect(Plan("a\rb", {{"a", "one\ntwo"}}).changes.front().replacement == "one\rtwo");
            expect(Plan("a\r\nb", {{"b", "two\nthree"}}).changes.front().replacement == "two\r\nthree");
            auto joined = Plan("start\rX\nend\n", {{"X", ""}});
            expect(joined.preview == "@@ -1,3 +1,2 @@\n start\n-X\n end\n");
        };

        "agent document edits preview the complete result of nearby replacements and distant hunks"_test = [] {
            auto edit = Plan("a b c\n1\n2\n3\n4\n5\n6\nlast\n", {{"last", "end"}, {"a ", "A\n"}, {" c", " C"}});
            expect(edit.changes.size() == 3_u);
            expect(edit.addedLines == 3_u && edit.removedLines == 2_u);
            expect(edit.preview == "@@ -1,3 +1,4 @@\n-a b c\n+A\n+b C\n 1\n 2\n"
                "@@ -6,3 +7,3 @@\n 5\n 6\n-last\n+end\n");
            auto deletion = Plan("intro\nbody\nend\n", {{"body\n", ""}});
            expect(deletion.addedLines == 0_u && deletion.removedLines == 1_u);
            expect(deletion.preview == "@@ -1,3 +1,2 @@\n intro\n-body\n end\n");
        };

        "agent document edits show end of file and whitespace changes"_test = [] {
            auto create = Plan("", {{"", "# Title\r\n\r\nText"}});
            expect(create.changes.front().start == 0_u && create.changes.front().end == 0_u);
            expect(create.changes.front().replacement == "# Title\r\n\r\nText");
            expect(create.preview == "@@ -0,0 +1,3 @@\n+# Title\n+\n+Text\n\\ No newline at end of file\n");
            auto append = Plan("previous", {{"previous", "previous suffix"}});
            expect(append.preview.contains("-previous\n\\ No newline at end of file\n+previous suffix\n"));
            auto ending = Plan("line", {{"line", "line\n"}});
            expect(ending.preview == "@@ -1,1 +1,1 @@\n-line\n\\ No newline at end of file\n+line\n");
            auto whitespace = Plan("text\n", {{"text", "\ttext  "}});
            expect(whitespace.preview.contains("+\ttext  \n"));
            expect(whitespace.changes.front().replacement == "\ttext  ");
            expect(Plan("⇥code··\n", {{"⇥code··", "\tcode  "}}).preview.contains("-⇥code··\n+\tcode  \n"));
            expect(Plan("text\n", {{"text\n", ""}}).preview == "@@ -1,1 +0,0 @@\n-text\n");
        };

        "agent document edits preserve Markdown from distant locations without previewing intervening text"_test = [] {
            std::string source = "# Title\r\n";
            for (int line = 0; line < 10'000; ++line) source += "body\r\n";
            source += "\\[\r\n\\alpha\r\n\\]\r\n";
            auto edit = Plan(source, {{"# Title", "# Heading"}, {"\\alpha", "\\alpha + \\beta"}});
            expect(fatal(edit.changes.size() == 2_u));
            expect(edit.changes[1].start == 60'013_u);
            expect(edit.preview.contains("@@ -10001,4 +10001,4 @@\n body\n \\[\n-\\alpha\n+\\alpha + \\beta\n \\]\n"));
            expect(edit.preview.size() < 200_u);
        };

        "agent document edits reject an invalid or ambiguous batch before applying anything"_test = [] {
            expect(throws([] { Plan("a", {}); }));
            expect(throws([] { Plan("a", {{"", "x"}}); }));
            expect(throws([] { Plan("", {{"", "x"}, {"", "y"}}); }));
            expect(throws([] { Plan("aaa", {{"aa", "x"}}); }));
            expect(throws([] { Plan("a\r\nb\na\nb", {{"a\nb", "x"}}); }));
            expect(throws([] { Plan("abc", {{"ab", "x"}, {"bc", "y"}}); }));
            expect(throws([] { Plan("abc", {{"a", "x"}, {"missing", "y"}}); }));
            expect(throws([] { Plan("abc", {{"a", "a"}}); }));
            expect(throws([] { Plan("ab", {{"a", "ab"}, {"b", ""}}); }));
            expect(throws([] { Plan("one\r\ntwo", {{"one\ntwo", "one\r\ntwo"}}); }));
            expect(throws([] { Plan("a\xed\xa0\x80", {{"a", "b"}}); }));
            expect(throws([] { Plan("a", {{"a", "\xc0\x80"}}); }));
            expect(throws([] { Plan("a", {{"a", "\xf4\x90\x80\x80"}}); }));
            expect(throws([] { Plan("a", {{"a", "\xf0\x9f"}}); }));
            expect(throws([] { Plan("a", {{"a", std::string("b\0c", 3)}}); }));
        };

        "document ranges address repeated text and insert at scalar boundaries"_test = [] {
            const std::string source = "🌸花\r\n花\r\n";
            const auto select = PlanDocumentRange(source, 9, 12, "新\n花");
            expect(fatal(select.changes.size() == 1_u));
            const auto& change = select.changes[0];
            expect(change.firstByte == 9_u && change.lastByte == 12_u);
            expect(change.start == 4_u && change.end == 5_u);
            expect(change.replacement == "新\r\n花");
            expect(PreviewDocument(source, select.changes) == "🌸花\r\n新\r\n花\r\n");
            const auto insert = PlanDocumentRange(source, 4, 4, "开");
            expect(insert.changes[0].start == 1_u && insert.changes[0].end == 1_u);
            expect(PreviewDocument(source, insert.changes) == "🌸开花\r\n花\r\n");
            expect(PreviewDocument("", PlanDocumentRange("", 0, 0, "a\nb").changes) == "a\nb");
            expect(throws([&] { PlanDocumentRange(source, 2, 4, "x"); }));
            expect(throws([&] { PlanDocumentRange(source, 8, 9, "x"); }));
            expect(throws([&] { PlanDocumentRange(source, 9, 7, "x"); }));
            expect(throws([&] { PlanDocumentRange(source, 9, 15, "x"); }));
            expect(throws([&] { PlanDocumentRange(source, 9, 12, "花"); }));
            expect(throws([&] { PlanDocumentRange(source, 0, 0, "\xf0"); }));
        };

        "document revision selections retain exact bytes and only preview accepted changes"_test = [] {
            const std::string source = "原\r\nfirst\r\nsecond\r\nlast";
            auto all = Plan(source, {{"first", "x"}, {"second", "two"}, {"last", "tail"}});
            auto subset = std::span(all.changes).subspan(1);
            subset.front().start = 0;
            subset.front().replacement = "two\nrows";
            auto selected = PlanDocumentChanges(source, subset);
            expect(selected.firstByte == 12_u);
            expect(selected.changes.front().start == 10_u);
            expect(PreviewDocument(source, selected.changes) == "原\r\nfirst\r\ntwo\nrows\r\ntail");
            expect(!selected.preview.contains("-first") && selected.preview.contains("+two\n+rows\n"));
            expect(PlanDocumentChanges(source, {}).changes.empty());
            expect(PreviewDocument(source, {}) == source);
            subset.back().firstByte = subset.front().firstByte;
            expect(throws([&] { PlanDocumentChanges(source, subset); }));
            expect(throws([&] { PreviewDocument(source, subset); }));
            subset.front().firstByte = 1;
            expect(throws([&] { PlanDocumentChanges(source, subset); }));
        };

        "document revisions keep disjoint edits selectable across multiple drafts"_test = [] {
            const std::string source = "春 🌸 summer 冬";
            auto first = Plan(source, {{"春", "春天"}, {"冬", "winter"}});
            auto draft = PreviewDocument(source, first.changes);
            auto next = Plan(draft, {{"天", "季"}, {"summer", "夏"}});
            auto composed = ComposeDocumentEdit(source, first, next);
            expect(fatal(composed.changes.size() == 3_u));
            expect(PreviewDocument(source, composed.changes) == "春季 🌸 夏 winter");
            expect(composed.changes.front().firstByte == 0_u && composed.changes.front().lastByte == 3_u);
            expect(composed.changes.front().replacement == "春季");
            auto middle = PlanDocumentChanges(source, std::span(composed.changes).subspan(1, 1));
            expect(PreviewDocument(source, middle.changes) == "春 🌸 夏 冬");
            auto last = Plan(PreviewDocument(source, composed.changes), {{"春季", "春"}, {"winter", "冬"}});
            auto net = ComposeDocumentEdit(source, composed, last);
            expect(net.changes.size() == 1_u && net.preview == middle.preview);
        };

        "document revisions merge intersecting replacements and drop reversed insertions and deletions"_test = [] {
            const std::string source = "0123456789";
            auto pending = Plan(source, {{"12", "AAA"}, {"56", "BB"}, {"9", "Z"}});
            auto next = Plan(PreviewDocument(source, pending.changes), {{"AA34B", "q"}});
            auto composed = ComposeDocumentEdit(source, pending, next);
            expect(fatal(composed.changes.size() == 2_u));
            expect(composed.changes.front().firstByte == 1_u && composed.changes.front().lastByte == 7_u);
            expect(composed.changes.front().replacement == "AqB");
            expect(PreviewDocument(source, composed.changes) == "0AqB78Z");
            auto insert = PlanDocumentRange(source, 2, 2, "新增");
            auto undo = Plan(PreviewDocument(source, insert.changes), {{"新增", ""}});
            expect(ComposeDocumentEdit(source, insert, undo).changes.empty());
            auto remove = Plan(source, {{"123", ""}});
            auto restore = PlanDocumentRange("0456789", 1, 1, "123");
            expect(ComposeDocumentEdit(source, remove, restore).changes.empty());
            auto mixed = ComposeDocumentEdit(source, remove, Plan("0456789", {{"04", "!"}}));
            expect(PreviewDocument(source, mixed.changes) == "!56789");
            auto blank = PlanDocumentRange("", 0, 0, "a\r\nb");
            auto updated = ComposeDocumentEdit("", blank, PlanDocumentRange("a\r\nb", 3, 3, "1\n"));
            expect(updated.changes.size() == 1_u && PreviewDocument("", updated.changes) == "a\r\n1\r\nb");
        };

        "composing document ranges agrees with sequential editing at every boundary"_test = [] {
            auto enumerate = [](std::string const& text, auto visit) {
                for (std::size_t first = 0; first <= text.size(); ++first)
                    for (std::size_t last = first; last <= text.size(); ++last)
                        for (std::string_view replacement : {"", "a", "bc", "X"}) {
                            if (std::string_view(text).substr(first, last - first) == replacement) continue;
                            auto after = text;
                            after.replace(first, last - first, replacement);
                            visit(PlanDocumentRange(text, first, last, replacement), after);
                        }
            };
            const std::string original = "abc";
            enumerate(original, [&](DocumentEdit const& pending, std::string const& draft) {
                enumerate(draft, [&](DocumentEdit const& next, std::string const& expected) {
                    auto net = ComposeDocumentEdit(original, pending, next);
                    expect(PreviewDocument(original, net.changes) == expected);
                    expect(net.changes.empty() == (expected == original));
                });
            });
        };
    };
}
