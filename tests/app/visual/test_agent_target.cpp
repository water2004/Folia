#include "pch.h"
#include "support/folia_test.hpp"
#include "editor/session/EditorSession.h"

import folia.markdown.text_edit;
import folia.markdown.utf;

namespace
{
    using namespace boost::ut;
    using winrt::Folia::EditorSession;

    void ExpectTarget(EditorSession const& session, std::string const& prefix,
        std::string const& selected, std::string const& suffix)
    {
        const auto target = session.CaptureAgentTarget();
        expect(fatal(target.has_value()));
        expect(target->revision == session.ContentState());
        expect(target->source == prefix + selected + suffix);
        expect(target->firstByte == prefix.size());
        expect(target->lastByte == prefix.size() + selected.size());
    }

    suite agent_target = [] {
        "An agent target distinguishes identical occurrences and preserves reverse selection"_test = [] {
            EditorSession session;
            constexpr std::u32string_view prefix = U"\U0001f642 **same** e\u0301 \u7532 ";
            const auto before = folia::cps_to_utf8(prefix);
            session.SetText(winrt::to_hstring(before + "**same**."));
            auto first = session.Selection().active;
            first.source_offset = prefix.size();
            auto last = first;
            last.source_offset += 8;
            session.SetSelection(last, first);
            const auto revision = session.ContentState();
            ExpectTarget(session, before, "**same**", ".");
            expect(session.Selection().anchor == last && session.Selection().active == first);

            expect(session.ExecuteCommand(folia::Command::InsertText(U"changed")));
            expect(session.ContentState() != revision);
            ExpectTarget(session, before + "changed", "", ".");
            expect(session.ExecuteCommand(folia::Command{folia::CommandKind::Undo}));
            expect(session.ContentState() == revision);
            ExpectTarget(session, before, "**same**", ".");
        };

        "Agent targets preserve nested prefixes, block separators and math source"_test = [] {
            const auto check = [](std::string prefix, std::string selected, std::string suffix) {
                EditorSession session;
                session.SetText(winrt::to_hstring(prefix + selected + suffix));
                const auto revision = session.ContentState();
                expect(fatal(session.RevealAgentTarget(prefix.size(), prefix.size() + selected.size())));
                ExpectTarget(session, prefix, selected, suffix);
                expect(session.ContentState() == revision);
            };
            check("", "", "");
            check("start\r\n\r\n> - first\r\n> - ", "**second**", "\r\n");
            check("# T\n\n> - un", "o\n> - dos\n\npar", "agraph");
            check("start\n\n\\[\na^2 + ", "b^2", " = c^2\n\\]\n\nend");
            check("$$\n", "", "\n$$");
            check("before\n\n~~~cpp\n", "int x;", "\n~~~\n");
        };

        "A source editor exposes raw markers and can resolve a separate reading selection"_test = [] {
            EditorSession session;
            session.SetText(L"# name\r\n\r\nnext");
            const auto owner = session.Selection().active.container_id;
            expect(fatal(session.EnterSourceMode()));
            expect(fatal(session.RevealAgentTarget(0, 2)));
            ExpectTarget(session, "", "# ", "name\r\n\r\nnext");
            const auto sourceSelection = session.Selection();
            const auto rendered = session.RenderedAgentTarget(2, 6);
            expect(fatal(rendered.has_value()));
            expect(rendered->anchor.container_id == owner && rendered->active.container_id == owner);
            expect(rendered->anchor.source_offset == 0_u && rendered->active.source_offset == 4_u);
            expect(session.Selection() == sourceSelection);
            expect(fatal(session.RevealAgentTarget(2, 11)));
            ExpectTarget(session, "# ", "name\r\n\r\nn", "ext");
        };

        "Invalid agent byte ranges do not disturb the caret"_test = [] {
            EditorSession session;
            session.SetText(L"\u7532\r\nabc");
            for (bool sourceMode : {false, true})
            {
                if (sourceMode) expect(fatal(session.EnterSourceMode()));
                expect(fatal(session.RevealAgentTarget(0, 3)));
                const auto selection = session.Selection();
                expect(!session.RevealAgentTarget(1, 3));
                expect(!session.RevealAgentTarget(0, 2));
                expect(!session.RevealAgentTarget(0, 4));
                expect(!session.RevealAgentTarget(3, 0));
                expect(!session.RevealAgentTarget(0, 9));
                expect(session.Selection() == selection);
            }
        };

        "A table grid must never become a contiguous agent replacement"_test = [] {
            EditorSession session;
            session.SetText(L"|A|B|\n|---|---|\n|one|two|");
            expect(fatal(session.RevealAgentTarget(1, 2)));
            const auto a = session.Selection().active;
            ExpectTarget(session, "|", "A", "|B|\n|---|---|\n|one|two|");
            session.SetSelection(folia::TextSelection::cells(a, a));
            ExpectTarget(session, "|", "A", "|B|\n|---|---|\n|one|two|");
            expect(fatal(session.RevealAgentTarget(3, 4)));
            const auto b = session.Selection().active;
            expect(fatal(a.container_id != b.container_id));
            session.SetSelection(folia::TextSelection::cells(a, b));
            expect(!session.CaptureAgentTarget());
            session.SetSelection(a, b);
            expect(!session.CaptureAgentTarget());

            const std::string prefix = "|A|B|\n|---|---|\n|3|";
            session.SetText(winrt::to_hstring(prefix + "6|\n" + R"(<!-- gogoga-table: {"fx":["","{A}*2"]} -->)"));
            expect(fatal(session.RevealAgentTarget(prefix.size(), prefix.size() + 1)));
            const auto computed = session.TableCellDetails(session.Selection().active);
            expect(fatal(computed && computed->computed));
            expect(!session.CaptureAgentTarget());

            session.SetText(winrt::to_hstring(prefix + "6|\n" + R"(<!-- gogoga-table: {"merge":["A2:B2"]} -->)"));
            expect(fatal(session.RevealAgentTarget(prefix.size() - 2, prefix.size() - 1)));
            const auto merged = session.Selection().active;
            session.SetSelection(folia::TextSelection::cells(merged, merged));
            expect(!session.CaptureAgentTarget());
        };
    };
}
