#include "pch.h"
#include "support/CompletionPromptSettings.h"
#include "support/folia_test.hpp"
#include "completion/InlineCompletionController.h"
#include "completion/CompletionWorkspaceContext.h"
#include "workspace/WorkspaceDocuments.h"
#include "editor/rendering/layout/EditorContentPreparation.h"
import folia.markdown.instrumentation;
import folia.markdown.block_source;
import folia.markdown.utf;

namespace {
using namespace boost::ut;
using namespace winrt::Folia;
bool Pump(std::function<bool()> done, std::chrono::milliseconds timeout = std::chrono::seconds(3)) {
    auto end = std::chrono::steady_clock::now() + timeout;
    while (!done() && std::chrono::steady_clock::now() < end) {
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&message); DispatchMessageW(&message); }
        MsgWaitForMultipleObjectsEx(0, nullptr, 2, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    }
    return done();
}
struct Fixture {
    EditorSession session;
    std::shared_ptr<InlineCompletionController> controller;
    std::atomic<int> requests = 0;
    std::string error;
    std::vector<CompletionState> states;
    ~Fixture() { controller.reset(); }
    Fixture(std::u32string proposal = U" hello world", bool source = false, CompletionService::Transport transport = {},
        std::uint32_t suggestionCharacters = folia::completion::max_proposal_characters) {
        session.SetText(L"abc");
        if (source) session.EnterSourceMode();
        auto owner = session.RenderModel().blocks.front().source_span.container_id;
        session.SetSelection(folia::TextSelection::caret({owner, 3}));
        CompletionConfig config{true, "https://fixture.invalid/v1", "fixture"};
        config.suggestionCharacters = suggestionCharacters;
        controller = std::make_shared<InlineCompletionController>(session, std::move(config),
            winrt::Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread(),
            [this](auto const& command) { return Execute(command); }, [] {},
            [this](CompletionState state, auto const& value) { states.push_back(state); if (state == CompletionState::Failed) error = value; },
            [this, proposal = std::move(proposal), transport = std::move(transport)](auto const& config, auto const& prompt, auto stop, auto const& observe) {
                ++requests; return transport ? transport(config, prompt, stop, observe) : CompletionResult{proposal};
            });
        controller->SetFocused(true);
    }
    bool Execute(folia::Command const& command) {
        auto before = session.Selection();
        if (!session.ExecuteCommand(command)) return false;
        if (controller) controller->Edited(before, command);
        return true;
    }
    void Type(std::u32string text) {
        auto command = folia::Command::InsertText(std::move(text)); command.typed_input = true;
        expect(Execute(command));
    }
    bool Wait() { return Pump([&] { return controller->Active() || !error.empty(); }); }
};
suite inline_completion_tests = [] {
    "completion limits visible Unicode without consuming existing suffix or skipping to a later unit"_test = [] {
        using namespace folia::completion;
        const auto context = capture(U"abc)", 3);
        const auto suffix = prepare_completion(U"🙂界)\n\nlater paragraph", context, LineMode::Multiline, make_budget(7000, 1));
        expect(fatal(suffix.edit.has_value()));
        expect(suffix.edit->after == U"🙂" && suffix.edit->before.empty());
        expect(suffix.remaining.empty());

        for (bool stream : {false, true}) {
            const auto text = std::u32string(80, U'界') + U"\n\nnext unit\n";
            Fixture fixture({}, false, [=](auto const&, auto const&, auto, auto const& observe) {
                if (stream) observe(text);
                return CompletionResult{text};
            }, 64);
            fixture.Type(U"x");
            expect(fatal(fixture.Wait() && fixture.controller->Active()));
            expect(fatal(fixture.controller->Accept(false)));
            expect(!fixture.controller->Active());
            expect(fixture.session.TextUtf8() == folia::cps_to_utf8(U"abcx" + std::u32string(64, U'界')));
            fixture.controller->Cancel();
        }
    };
    "completion leaves an existing display formula closer in place in both views"_test = [] {
        for (bool sourceMode : {false, true}) {
            Fixture f(U"x^2+1\n\\]\n\nUnrequested prose.");
            f.session.SetText(L"Consider the expression.\n\n\\[\n\n\\]\n\nKeep this paragraph.");
            if (sourceMode) expect(fatal(f.session.EnterSourceMode()));
            const auto& blocks = f.session.RenderModel().blocks;
            const auto opening = std::ranges::find_if(blocks, [&](auto const& block) {
                auto text = f.session.EditableSource(block.source_span.container_id);
                return text && text->starts_with(U"\\[");
            });
            expect(fatal(opening != blocks.end()));
            const auto caret = sourceMode
                ? folia::TextPosition{std::next(opening)->source_span.container_id, 0}
                : folia::TextPosition{opening->source_span.container_id, 3};
            f.session.SetSelection(folia::TextSelection::caret(caret));
            f.controller->Cancel();

            f.Type(U" ");
            const auto before = f.session.TextUtf8();
            const auto context = f.session.CaptureCompletionContext();
            expect(fatal(context.has_value()));
            expect(context->structure.block == folia::completion::Block::Math);
            expect(context->prefix.ends_with("\\[\n ") && context->suffix.starts_with("\n\\]"));
            expect(fatal(f.Wait() && f.controller->Active()));
            auto frame = f.session.RenderFrame();
            f.controller->Decorate(frame);
            expect(fatal(frame.completion.has_value()));
            expect(frame.completion->text == U"x^2+1");
            expect(fatal(f.controller->Accept(false)));
            expect(!f.controller->Active()) << "continuation after the copied closer was discarded";
            expect(f.session.TextUtf8().find("\\[\n x^2+1\n\\]\n\nKeep this paragraph.") != std::string::npos);
            f.controller->Cancel();
            expect(f.Execute({.kind = folia::CommandKind::Undo}));
            expect(f.session.TextUtf8() == before);
        }
    };
    "completion acceptance continues a typed display fence and keeps following prose outside math"_test = [] {
        struct Container { std::u32string_view prefix, continuation; };
        for (auto const& [prefix, continuation] : {Container{}, Container{U"> ", U"> "}, Container{U"- ", U"  "}}) {
            const auto body = U"\n" + std::u32string{continuation} + U"q_{00}=1\n" + std::u32string{continuation} + U"$$";
            const auto reply = body + U"\n\nFollowing paragraph.";
            Fixture fixture(reply);
            fixture.session.SetText(winrt::to_hstring(folia::cps_to_utf8(std::u32string{prefix} + U"seed")));
            const auto owner = fixture.session.Selection().active.container_id;
            fixture.session.SetSelection({{owner, 0}, {owner, 4}});
            fixture.Type(U"$$");
            expect(fatal(fixture.Wait() && fixture.controller->Active()));
            const auto before = fixture.session.TextUtf8();
            const auto selection = fixture.session.Selection();
            folia::reset_core_operation_counters();
            expect(fatal(fixture.controller->Accept(false)));
            expect(fatal(fixture.controller->Active()));
            expect(fatal(fixture.controller->Accept(false)));
            fixture.controller->Cancel();

            const auto counts = folia::read_core_operation_counters();
            expect(counts.full_document_parses == 0_u && counts.full_document_serializations == 0_u);
            const auto saved = fixture.session.TextUtf8();
            expect(saved == before + folia::cps_to_utf8(reply)) << saved;
            const auto selected = fixture.session.Selection();
            const auto text = fixture.session.EditableSource(selected.active.container_id);
            expect(text && *text == U"Following paragraph.");
            EditorSession reloaded;
            reloaded.SetText(winrt::to_hstring(saved));
            auto const& blocks = fixture.session.RenderModel().blocks;
            auto const& savedBlocks = reloaded.RenderModel().blocks;
            expect(fatal(savedBlocks.size() == blocks.size()));
            for (std::size_t i = 0; i < blocks.size(); ++i) expect(savedBlocks[i].kind == blocks[i].kind);
            expect(fixture.Execute({.kind = folia::CommandKind::Undo}));
            expect(fixture.Execute({.kind = folia::CommandKind::Undo}));
            expect(fixture.session.TextUtf8() == before && fixture.session.Selection() == selection);
            expect(fixture.Execute({.kind = folia::CommandKind::Redo}));
            expect(fixture.Execute({.kind = folia::CommandKind::Redo}));
            expect(fixture.session.TextUtf8() == saved && fixture.session.Selection() == selected);
        }
    };
    "completion uses the inline formula slot inside a heading"_test = [] {
        for (bool sourceMode : {false, true}) {
            EditorSession session;
            session.SetText(L"# The value of $x$");
            if (sourceMode) expect(fatal(session.EnterSourceMode()));
            auto owner = session.Selection().active.container_id;
            auto source = session.EditableSource(owner);
            expect(fatal(source.has_value() && source->ends_with(U"$x$")));
            session.SetSelection(folia::TextSelection::caret({owner, source->size() - 1}));
            auto context = session.CaptureCompletionContext();
            expect(fatal(context.has_value()));
            expect(context->structure.block == folia::completion::Block::Math);
            expect(context->prefix == "# The value of $x" && context->suffix == "$");
            expect(context->line_tail == U"$");
        }
    };
    "completion context preserves nearby source beyond three neighbors and exact source-mode line breaks"_test = [] {
        for (bool sourceMode : {false, true}) {
            Fixture f;
            f.session.SetText(sourceMode ? L"nearby intent\none\ntwo\nthree\nfour\nx_\nafter"
                : L"nearby intent\n\none\n\ntwo\n\nthree\n\nfour\n\nx_\n\nafter");
            if (sourceMode) f.session.EnterSourceMode();
            auto model = f.session.RenderModel();
            auto owner = model.blocks[model.blocks.size() - 2].source_span.container_id;
            f.session.SetSelection(folia::TextSelection::caret({owner, 2}));
            folia::reset_core_operation_counters();
            auto c = f.session.CaptureCompletionContext(); expect(fatal(c.has_value()));
            expect(c->prefix.find("nearby intent") != std::string::npos);
            expect(c->prefix.ends_with("x_"));
            if (sourceMode) expect(c->prefix == "nearby intent\none\ntwo\nthree\nfour\nx_");
            auto counts = folia::read_core_operation_counters();
            expect(counts.full_document_parses == 0_u && counts.full_document_serializations == 0_u);
        }
    };
    "completion references rank loaded Markdown within the selected workspace"_test = [] {
        WorkspaceDocuments workspace;
        workspace.Keep(workspace.Active()->id);
        const auto root = std::filesystem::current_path() / L"completion-workspace-fixture";
        auto add = [&](std::filesystem::path path, wchar_t const* text, bool loaded = true) {
            auto item = workspace.Open(std::move(path), WorkspaceOpenMode::Keep).document;
            item->editor->session.SetText(text);
            item->editor->loaded = loaded;
            return item;
        };
        auto matching = add(root / L"notes" / L"matrix.md", L"矩阵 线性变换 特征值");
        add(root / L"notes.txt", L"矩阵");
        add(root / L"unloaded.md", L"矩阵", false);
        add(root.parent_path() / L"outside.md", L"矩阵");
        CompletionWorkspaceContext index;
        auto references = [&](CompletionWorkspaceContext& search, std::string_view prefix) {
            folia::completion::Context context{std::string(prefix)};
            if (auto lookup = search.Capture(workspace, root)) lookup(context, {});
            return context.references;
        };
        auto matches = references(index, "矩阵");
        expect(fatal(matches.size() == 1_u));
        expect(matches.front().label == "From notes/matrix.md");
        expect(matches.front().kind == folia::completion::ReferenceKind::Similar);
        matching->editor->session.SetText(L"Updated terminology");
        expect(references(index, "矩阵").empty());
        auto linked = references(index, "[example](notes/matrix.md)");
        expect(fatal(linked.size() == 1_u));
        expect(linked.front().kind == folia::completion::ReferenceKind::Related);
        expect(linked.front().source == "Updated terminology");

        std::wstring lines;
        for (int i = 0; i < 160; ++i) lines += L"unrelated background\r\n";
        lines += L"spectral\r\neigenvectors";
        add(root / L"deep.md", lines.c_str())->editor->session.EnterSourceMode();
        auto huge = L"spectral eigenvectors " + std::wstring(10'000, L'x');
        add(root / L"large.md", huge.c_str());
        add(root / L"large-source.md", huge.c_str())->editor->session.EnterSourceMode();
        folia::reset_core_operation_counters();
        auto deep = references(index, "spectral eigenvectors");
        expect(fatal(deep.size() == 1_u));
        expect(deep.front().label == "From deep.md");
        expect(deep.front().source.ends_with("eigenvectors") && deep.front().source.contains("spectral"));
        expect(std::ranges::count(deep.front().source, '\n') == 59_u);
        auto counts = folia::read_core_operation_counters();
        expect(counts.full_document_parses == 0_u && counts.full_document_serializations == 0_u);

        std::string unrelated = "spectral eigenvectors";
        for (int i = 0; i < 60; ++i) unrelated += "\r\nthe pencil";
        expect(references(index, unrelated).empty());
        expect(references(index, "the and if we").empty());

        CompletionWorkspaceContext smaller(1'000), larger(25'000);
        expect(references(smaller, "spectral eigenvectors").empty());
        auto expanded = references(larger, "spectral eigenvectors");
        expect(expanded.size() == 3_u);
        expect(std::ranges::any_of(expanded, [](auto const& match) { return match.label == "From large.md"; }));
        expect(std::ranges::any_of(expanded, [](auto const& match) { return match.label == "From large-source.md"; }));
    };
    "literal completion replies preserve leading newlines and source suffixes through undo"_test = [] {
        for (bool sourceMode : {false, true}) {
            Fixture f(U"\nnext paragraph", sourceMode);
            f.Type(U"x"); expect(f.Wait());
            auto before = f.session.TextUtf8(); auto selection = f.session.Selection();
            expect(f.controller->Accept(false)); f.controller->Cancel();
            expect(f.session.TextUtf8().find("abcx\n") != std::string::npos);
            expect(f.Execute({.kind = folia::CommandKind::Undo}));
            expect(f.session.TextUtf8() == before && f.session.Selection() == selection);
        }
    };
    "literal TeX completion inserts its whole argument and keeps existing closing source"_test = [] {
        struct Case { wchar_t const* text; bool source; };
        for (auto example : {Case{L"$a$", false}, Case{L"$$\na\n$$", false}, Case{L"> $a$", false}, Case{L"$a$", true}}) {
            Fixture f(U"{n}"); f.session.SetText(example.text);
            if (example.source) f.session.EnterSourceMode();
            auto owner = f.session.Selection().active.container_id;
            auto source = *f.session.EditableSource(owner);
            auto at = source.find(U'a'); expect(fatal(at != source.npos));
            f.session.SetSelection(folia::TextSelection::caret({owner, at + 1})); f.controller->Cancel();
            f.Type(U"_"); expect(f.Wait());
            auto before = f.session.TextUtf8(); auto selection = f.session.Selection();
            folia::reset_core_operation_counters();
            expect(f.controller->Accept(false)); f.controller->Cancel();
            auto counts = folia::read_core_operation_counters();
            expect(counts.full_document_parses == 0_u && counts.full_document_serializations == 0_u);
            expect(f.session.TextUtf8().find("a_{n}") != std::string::npos);
            folia::reset_core_operation_counters();
            expect(f.Execute({.kind = folia::CommandKind::Undo}));
            counts = folia::read_core_operation_counters();
            expect(counts.full_document_parses == 0_u && counts.full_document_serializations == 0_u);
            expect(f.session.TextUtf8() == before && f.session.Selection() == selection);
        }
    };
    "typing over a selection schedules AI and collapsed affinities remain a caret"_test = [] {
        for (bool selected : {false, true}) {
            Fixture f;
            auto owner = f.session.Selection().active.container_id;
            f.session.SetSelection({{owner, selected ? 1u : 3u, folia::TextAffinity::Downstream},
                {owner, 3, folia::TextAffinity::Upstream}});
            f.controller->Cancel();
            if (!selected) expect(f.session.CaptureCompletionContext().has_value());
            f.Type(U"x"); expect(f.Wait()); expect(f.requests.load() == 1);
            expect(f.controller->Accept(false));
        }
    };
    "AI edits reuse existing delimiters and preserve exact source and caret through undo"_test = [] {
        for (auto markdown : {L"abc);", L"$abc);$", L"$$\nabc);\n$$", L"```rust\nabc);\n```"}) {
            Fixture f(U"new)");
            f.session.SetText(markdown);
            auto owner = f.session.Selection().active.container_id;
            auto text = *f.session.EditableSource(owner);
            const auto at = text.find(U");"); expect(fatal(at != text.npos));
            f.session.SetSelection(folia::TextSelection::caret({owner, at})); f.controller->Cancel();
            f.Type(U"x"); expect(f.Wait());
            const auto original = f.session.TextUtf8(); const auto before = f.session.Selection();
            folia::reset_core_operation_counters();
            expect(f.controller->Accept(false)); f.controller->Cancel();
            auto after = f.session.Selection();
            expect(after.active.source_offset == before.active.source_offset + 3);
            expect(f.Execute({.kind = folia::CommandKind::Undo}));
            expect(f.session.Selection() == before);
            expect(f.Execute({.kind = folia::CommandKind::Redo}));
            expect(f.session.Selection() == after);
            auto counts = folia::read_core_operation_counters();
            expect(counts.full_document_parses == 0_u && counts.full_document_serializations == 0_u);
            expect(f.session.TextUtf8().find("new);") != std::string::npos);
            expect(f.Execute({.kind = folia::CommandKind::Undo}));
            expect(f.session.TextUtf8() == original);
        }
        Fixture f(U"<replace>a}{b}$</replace>"); f.session.SetText(L"$\\frac{}{}$");
        auto owner = f.session.Selection().active.container_id;
        f.session.SetSelection(folia::TextSelection::caret({owner, 7})); f.controller->Cancel();
        f.Type(U"x"); expect(f.Wait());
        expect(f.controller->Accept(true)); expect(f.controller->Active());
        expect(f.controller->Accept(false)); f.controller->Cancel();
        expect(f.session.TextUtf8() == "$\\frac{xa}{b}$");
    };
    "source mode completion coverage keeps the original caret in history"_test = [] {
        struct Case { const char32_t* reply; const char* accepted; };
        for (const auto& entry : {Case{U"new", "abc xnew);\r\nrest"}, Case{U"new);", "abc xnew);\r\nrest"},
             Case{U"<replace>new) amended;</replace>", "abc xnew) amended;\r\nrest"},
             Case{U"<replace></replace>", "abc x\r\nrest"}}) {
            Fixture f(entry.reply, true);
            f.session.SetText(L"abc );\r\nrest"); f.session.EnterSourceMode();
            auto owner = f.session.Selection().active.container_id;
            f.session.SetSelection(folia::TextSelection::caret({owner, 4})); f.controller->Cancel();
            f.Type(U"x"); expect(f.Wait());
            auto original = f.session.TextUtf8(); auto before = f.session.Selection();
            expect(f.controller->Accept(false)); f.controller->Cancel();
            auto accepted = f.session.TextUtf8(); expect(accepted == entry.accepted);
            expect(f.Execute({.kind = folia::CommandKind::Undo}));
            expect(f.session.TextUtf8() == original); expect(f.session.Selection() == before);
            expect(f.Execute({.kind = folia::CommandKind::Redo})); expect(f.session.TextUtf8() == accepted);
        }
    };
    "diff preview inserts only new text and marks replaced source without modifying it"_test = [] {
        folia::NodeId owner{7}; DisplayInlineText display;
        AppendSourceText(display, U"abc}{}", {owner, {0, 6}}, folia::InlineStyle::plain(), false);
        display.displayToSource.push_back({owner, 6, folia::TextAffinity::Downstream});
        InsertCompletionPreview(display, {owner, 3}, U"a}{b}", U"}{}");
        expect(bool(display.text == U"abca}{b}"));
        expect(std::ranges::count_if(display.ranges, [](auto const& r) { return r.completion; }) == 2);
        DisplayInlineText changed;
        AppendSourceText(changed, U"OLD", {owner, {0, 3}}, folia::InlineStyle::plain(), false);
        changed.displayToSource.push_back({owner, 3, folia::TextAffinity::Downstream});
        InsertCompletionPreview(changed, {owner, 0}, U"new", U"OLD");
        expect(bool(changed.text == U"newOLD"));
        expect(std::ranges::any_of(changed.ranges, [](auto const& r) { return r.completion && r.style.strikethrough; }));
    };
    "completion activity distinguishes suggestions empty output failures and token limits"_test = [] {
        for (auto terminal : {CompletionState::Ready, CompletionState::Empty, CompletionState::Failed, CompletionState::BudgetExhausted}) {
            Fixture f({}, false, [terminal](auto const&, auto const&, auto, auto const&) {
                CompletionResult result;
                if (terminal == CompletionState::Ready) result.text = U"next";
                if (terminal == CompletionState::Failed) result.error = "fixture failure";
                result.truncated = terminal == CompletionState::BudgetExhausted;
                return result;
            });
            f.Type(U"x");
            expect(Pump([&] { return !f.states.empty() && f.states.back() == terminal; }));
            expect(std::ranges::find(f.states, CompletionState::Requesting) != f.states.end());
            expect(f.controller->Active() == (terminal == CompletionState::Ready));
            expect(f.requests.load() == 1_i);
            f.controller->SetFocused(false); expect(f.states.back() == CompletionState::Idle);
        }
    };
    "completion cancellation stops activity and late responses cannot restore it"_test = [] {
        std::atomic<bool> cancelled = false;
        Fixture f({}, false, [&](auto const&, auto const&, std::stop_token stop, auto const&) {
            std::mutex mutex; std::unique_lock lock(mutex); std::condition_variable_any wake;
            wake.wait(lock, stop, [] { return false; }); cancelled = true;
            return CompletionResult{U"obsolete"};
        });
        f.Type(U"x"); expect(Pump([&] { return f.requests.load() == 1; }));
        expect(!f.states.empty() && f.states.back() == CompletionState::Requesting);
        f.controller->SetFocused(false); expect(f.states.back() == CompletionState::Idle);
        expect(Pump([&] { return cancelled.load(); }));
        expect(!f.controller->Active()); expect(f.states.back() == CompletionState::Idle);
    };
    "completion publishes a stable line before the stream finishes"_test = [] {
        std::atomic<bool> finished = false;
        Fixture f({}, false, [&](auto const&, auto const&, std::stop_token stop, auto const& observe) {
            observe(U" the next step.\n");
            std::mutex mutex;
            std::unique_lock lock(mutex);
            std::condition_variable_any wake;
            wake.wait(lock, stop, [] { return false; });
            finished = true;
            return CompletionResult{U" the next step.\n"};
        });
        f.Type(U"x");
        expect(f.Wait());
        expect(!finished.load());
        expect(f.controller->Accept(false));
        expect(f.session.TextUtf8() == "abcx the next step.");
        expect(f.requests.load() == 1_i);
        f.controller->Cancel();
        expect(Pump([&] { return finished.load(); }));
    };
    "completion reuses a pending request when committed typing matches"_test = [] {
        std::atomic<bool> release = false;
        std::mutex mutex;
        std::condition_variable_any wake;
        Fixture f({}, false, [&](auto const&, auto const&, std::stop_token stop, auto const&) {
            std::unique_lock lock(mutex);
            wake.wait(lock, stop, [&] { return release.load(); });
            return CompletionResult{U" ready now"};
        });
        f.Type(U"x");
        expect(Pump([&] { return f.requests.load() == 1; }));
        f.Type(U" ready");
        release = true;
        wake.notify_all();
        expect(f.Wait());
        expect(f.requests.load() == 1_i);
        expect(f.controller->Accept(false));
        f.controller->Cancel();
        expect(f.session.TextUtf8() == "abcx ready now");
    };
    "completion worker replaces obsolete requests without delivering cancelled results"_test = [] {
        struct Shared {
            std::atomic<int> started = 0, active = 0, maximum = 0;
            std::atomic<int> oldDeliveries = 0, newDeliveries = 0, oldTransports = 0;
            std::mutex mutex; std::condition_variable_any wake;
        };
        for (bool cancelInPreparation : {false, true}) {
            auto shared = std::make_shared<Shared>();
            auto waitForCancellation = [shared](std::stop_token stop) {
                ++shared->started;
                std::unique_lock lock(shared->mutex);
                shared->wake.wait(lock, stop, [] { return false; });
            };
            CompletionService service([shared, waitForCancellation](auto const& config, auto const&, std::stop_token stop, auto const&) {
                auto active = ++shared->active;
                shared->maximum.store((std::max)(shared->maximum.load(), active));
                if (config.model == "old") {
                    ++shared->oldTransports;
                    waitForCancellation(stop);
                }
                --shared->active;
                return CompletionResult{config.model == "old" ? U"obsolete" : U"current"};
            });
            auto prepare = [cancelInPreparation, waitForCancellation, prompt = completion_tests::MakePrompt({})]
                (CompletionConfig const& config, std::stop_token stop) {
                    if (config.model == "old" && cancelInPreparation) waitForCancellation(stop);
                    return prompt;
                };
            service.Submit({true, {}, "old"}, prepare, [shared](auto) { ++shared->oldDeliveries; });
            expect(Pump([&] { return shared->started.load() == 1; }));
            service.Submit({true, {}, "new"}, prepare, [shared](auto result) {
                if (result.text == U"current") ++shared->newDeliveries;
            });
            expect(Pump([&] { return shared->newDeliveries.load() == 1; }));
            expect(shared->oldDeliveries.load() == 0_i);
            expect(shared->maximum.load() == 1_i);
            expect(shared->oldTransports.load() == (cancelInPreparation ? 0 : 1));
        }
    };
    "inline completion debounces typing and partially accepts through ordinary undo transactions"_test = [] {
        Fixture f;
        f.Type(U"x"); f.Type(U"y"); f.Type(U"z");
        expect(f.requests.load() == 0_i);
        expect(f.Wait()); expect(f.error.empty()); expect(f.requests.load() == 1_i);
        auto original = f.session.TextUtf8(); auto selection = f.session.Selection();
        folia::reset_core_operation_counters();
        expect(f.controller->Accept(true));
        expect(f.session.SelectedSource().empty());
        expect(f.session.TextUtf8().starts_with("abcxyz hello"));
        expect(f.controller->Active()); expect(f.requests.load() == 1_i);
        expect(f.controller->Accept(false));
        expect(f.session.TextUtf8().starts_with("abcxyz hello world"));
        f.controller->Cancel();
        expect(f.Execute({.kind = folia::CommandKind::Undo}));
        expect(f.Execute({.kind = folia::CommandKind::Undo}));
        expect(f.session.TextUtf8() == original); expect(f.session.Selection() == selection);
        // Serialization above is an explicit test observation, not an edit path.
        folia::reset_core_operation_counters();
        expect(f.Execute({.kind = folia::CommandKind::Redo}));
        auto counts = folia::read_core_operation_counters();
        expect(counts.full_document_parses == 0_u && counts.full_document_serializations == 0_u);
    };
    "inline completion can revise the rest of an edited line in both views"_test = [] {
        for (bool sourceMode : {false, true}) {
            std::atomic<bool> framed = false;
            Fixture f({}, false, [&](auto const&, auto const& prompt, auto, auto const&) {
                if (prompt.cursor_context.contains("<editable>LIGHT JACKET.</editable>\n\nKeep this paragraph."))
                    framed = true;
                return CompletionResult{U"<replace>winter coat.</replace>"};
            });
            f.session.SetText(L"Pack a LIGHT JACKET.\n\nKeep this paragraph.");
            if (sourceMode) expect(fatal(f.session.EnterSourceMode()));
            auto owner = f.session.RenderModel().blocks.front().source_span.container_id;
            f.session.SetSelection(folia::TextSelection::caret({owner, 7}));
            f.controller->Cancel();

            f.Type(U"heavier ");
            expect(!Pump([&] { return f.requests.load() > 0; }, std::chrono::milliseconds(350)));
            expect(fatal(f.Wait() && f.controller->Active()));
            expect(framed.load() && f.requests.load() == 1_i);
            auto frame = f.session.RenderFrame();
            f.controller->Decorate(frame);
            expect(fatal(frame.completion.has_value()));
            expect(frame.completion->before == U"LIGHT JACKET" && frame.completion->text == U"winter coat");
            const auto before = f.session.TextUtf8();
            const auto selection = f.session.Selection();
            expect(fatal(f.controller->Accept(false)));
            expect(f.session.TextUtf8() == "Pack a heavier winter coat.\n\nKeep this paragraph.");
            if (!sourceMode) {
                expect(!Pump([&] { return f.requests.load() > 1; }, std::chrono::milliseconds(700)));
                expect(Pump([&] { return f.requests.load() == 2; }));
            }
            f.controller->Cancel();
            expect(f.Execute({.kind = folia::CommandKind::Undo}));
            expect(f.session.TextUtf8() == before && f.session.Selection() == selection);
        }
    };
    "inline completion typed prefix reuses proposal and focus loss retires it"_test = [] {
        Fixture f; f.Type(U"x"); expect(f.Wait());
        f.Type(U" hello");
        expect(f.controller->Active()); expect(f.requests.load() == 1_i);
        f.controller->SetFocused(false);
        expect(!f.controller->Active());
        f.controller->SetFocused(true); f.Type(U"q");
        f.controller->CompositionChanged(true);
        expect(!Pump([&] { return f.requests.load() > 1; }, std::chrono::milliseconds(550)));
        f.controller->CompositionChanged(false); expect(f.Wait()); expect(f.requests.load() == 2_i);
    };
    "inline completion ignores late results after selection change"_test = [] {
        Fixture f; f.Type(U"x");
        expect(Pump([&] { return f.requests.load() == 1; }));
        f.session.SetSelection(folia::TextSelection::caret({f.session.Selection().active.container_id, 0}));
        f.controller->Validate();
        expect(!Pump([&] { return f.controller->Active(); }, std::chrono::milliseconds(100)));
    };
    "inline completion reuses cached context after an edit is removed"_test = [] {
        Fixture f; f.Type(U"x"); expect(f.Wait());
        f.Type(U"q"); expect(!f.controller->Active());
        expect(f.Execute({.kind = folia::CommandKind::DeleteBackward}));
        expect(f.Wait()); expect(f.requests.load() == 1_i); f.controller->Cancel();
    };
    "inline completion retires typed proposals when semantic pairing changes following source"_test = [] {
        Fixture f(U"(x)"); f.session.SetText(L"$a$"); f.controller->Cancel();
        auto owner = f.session.RenderModel().blocks.front().source_span.container_id;
        f.session.SetSelection(folia::TextSelection::caret({owner, 2}));
        f.Type(U"x"); expect(f.Wait());
        f.Type(U"("); expect(!f.controller->Active());
        expect(f.session.TextUtf8().find("()") != std::string::npos); f.controller->Cancel();
    };
    "inline completion accepts multiline Markdown in source view with exact undo"_test = [] {
        Fixture f(U"\none\nsecond", true);
        f.session.SetText(L"``"); f.session.EnterSourceMode();
        auto owner = f.session.RenderModel().blocks.front().source_span.container_id;
        f.session.SetSelection(folia::TextSelection::caret({owner, 2})); f.controller->Cancel();
        f.Type(U"`"); expect(f.Wait());
        const auto context = f.session.CaptureCompletionContext();
        expect(context && folia::completion::select_line_mode(*context) == folia::completion::LineMode::Multiline)
            << "the fenced body requests multiline";
        auto original = f.session.TextUtf8(); auto selection = f.session.Selection();
        expect(f.controller->Accept(false)); f.controller->Cancel();
        expect(f.session.TextUtf8().find("one\nsecond") != std::string::npos) << f.session.TextUtf8();
        expect(f.Execute({.kind = folia::CommandKind::Undo}));
        expect(f.session.TextUtf8() == original); expect(f.session.Selection() == selection);
    };
    "inline completion leaves an editable code body after accepting an opening fence"_test = [] {
        Fixture f(U"\n\n```markdown\n"); f.Type(U"s"); expect(f.Wait());
        auto original = f.session.TextUtf8(); auto before = f.session.Selection();
        expect(f.controller->Accept(false)); f.controller->Cancel();
        auto accepted = f.session.TextUtf8(); auto after = f.session.Selection();
        auto frame = f.session.RenderFrame();
        if (frame.materializeBlocks) frame.materializeBlocks(0, frame.renderModel.blocks.size());
        auto const& block = frame.renderModel.blocks.back();
        expect(block.kind == folia::RenderBlockKind::Code);
        expect(after.active.container_id == block.source_span.container_id);
        expect(block.special().language == std::optional<std::string>{"markdown"});
        expect(block.special().code_text.empty());
        expect(after.active.source_offset == block.content_span.source_range.end);
        f.Type(U"x"); f.controller->Cancel();
        auto typed = f.session.RenderFrame();
        if (typed.materializeBlocks) typed.materializeBlocks(0, typed.renderModel.blocks.size());
        expect(typed.renderModel.blocks.back().special().language == std::optional<std::string>{"markdown"});
        expect(typed.renderModel.blocks.back().special().code_text == U"x");
        expect(f.session.TextUtf8().find("```markdown\nx") != std::string::npos);
        expect(f.Execute({.kind = folia::CommandKind::Undo}));
        expect(f.session.TextUtf8() == accepted); expect(f.session.Selection() == after);
        expect(f.Execute({.kind = folia::CommandKind::Undo}));
        expect(f.session.TextUtf8() == original); expect(f.session.Selection() == before);
    };
    "inline completion accepts Unicode words without splitting emoji or combining sequences"_test = [] {
        Fixture f(U" 世界 👩‍💻 e\u0301"); f.Type(U"x"); expect(f.Wait());
        expect(f.controller->Accept(true)); expect(f.session.TextUtf8().find(" 世界") != std::string::npos);
        expect(f.controller->Accept(true)); expect(f.session.TextUtf8().find(" 👩‍💻") != std::string::npos);
        expect(f.controller->Accept(true)); expect(f.session.TextUtf8().find(" e\xcc\x81") != std::string::npos);
        expect(f.requests.load() == 1_i); f.controller->Cancel();
    };
    "completion display insertion wraps in flow without editing source mappings"_test = [] {
        DisplayInlineText display; folia::NodeId owner{7};
        auto style = folia::InlineStyle::plain(); style.bold = true;
        AppendSourceText(display, U"a\U0001f642b", {owner, {0, 3}}, style, false);
        display.displayToSource.push_back({owner, 3, folia::TextAffinity::Downstream});
        auto caret = folia::TextPosition{owner, 2};
        InsertCompletionPreview(display, caret, U" next\nline");
        expect(display.text == U"a\U0001f642 next\nlineb");
        expect(display.displayToSource.size() == 15_u);
        expect(folia::platform::editor::DisplayPositionForSource(display.displayToSource, caret) == 3_u);
        expect(display.displayToSource.back().source_offset == 3_u);
        auto ghost = std::ranges::find_if(display.ranges, [](auto const& r) { return r.completion; });
        expect(ghost != display.ranges.end());
        if (ghost != display.ranges.end()) expect(!ghost->style.bold);
    };
    "completion projects real Markdown through nested quotes lists tasks tables and fences"_test = [] {
        struct Case {
            wchar_t const* markdown;
            std::u32string_view active;
            std::string_view prefix;
            std::string_view following;
        };
        for (auto const& example : {
            Case{L"# 测试结果", U"测试结果", "# 测试结果", ""},
            Case{L"> 7) first\r\n> 8) next\r\n>    + [x] **leaf**\r\n> 9) tail",
                U"**leaf**", "> 7) first\r\n> 8) next\r\n>    + [x] **leaf**", "\r\n> 9) tail"},
            Case{L"> [!NOTE]\n> > 4. item\n> > 5. other",
                U"item", "> [!NOTE]\n> > 4. item", "\n> > 5. other"},
            Case{L"> | Key | Notes |\n> | --- | --- |\n> | Name | value |\n> | Next | other |",
                U"value", "> | Key | Notes |\n> | --- | --- |\n> | Name | value", " |\n> | Next | other |"},
            Case{L"> - ~~~python\n>   pass\n>   ~~~\n> - Tail",
                U"~~~python", "> - ~~~python\n>   pass", "\n>   ~~~\n> - Tail"},
        }) {
            EditorSession session; session.SetText(example.markdown);
            auto const& owners = session.RenderModel().editable_order;
            const auto owner = std::ranges::find_if(owners, [&](auto id) {
                auto source = session.EditableSource(id);
                return source && source->starts_with(example.active);
            });
            expect(fatal(owner != owners.end())) << example.prefix;
            const auto source = *session.EditableSource(*owner);
            const auto offset = source.starts_with(U"~~~python") ? source.find(U"pass") + 4 : example.active.size();
            session.SetSelection(folia::TextSelection::caret({*owner, offset}));
            folia::reset_core_operation_counters();
            const auto context = session.CaptureCompletionContext();
            expect(fatal(context.has_value())) << example.prefix;
            const auto counts = folia::read_core_operation_counters();
            expect(counts.full_document_parses == 0_u && counts.full_document_serializations == 0_u);
            expect(context->prefix == example.prefix) << context->prefix;
            expect(context->suffix == example.following) << context->suffix;
            const auto prompt = completion_tests::MakePrompt(*context);
            const auto settings = LoadCompletionPromptSettings();
            const auto line = example.following.substr(0, example.following.find_first_of("\r\n"));
            const auto suffix = line.empty() ? std::string(example.following)
                : "<editable>" + std::string(line) + "</editable>" + std::string(example.following.substr(line.size()));
            expect((prompt.stable_context + prompt.cursor_context).starts_with(
                settings.document_prefix + std::string(example.prefix) + settings.suffix_label
                    + suffix + "\n\nLine mode: "));
            expect(fatal(session.EnterSourceMode()));
            const auto sameCaret = session.CaptureCompletionContext();
            expect(fatal(sameCaret.has_value()));
            const auto sourcePrompt = completion_tests::MakePrompt(*sameCaret);
            expect(sourcePrompt.stable_context == prompt.stable_context && sourcePrompt.cursor_context == prompt.cursor_context);
        }
    };
    "completion previews and commits physical nested source including CRLF in either view"_test = [] {
        for (bool sourceMode : {false, true}) {
            std::atomic<bool> sameRequest = false;
            Fixture f({}, false, [&](auto const&, auto const& prompt, auto, auto const&) {
                const auto request = prompt.stable_context + prompt.cursor_context;
                sameRequest.store(request.contains("> > 7) ~~~python\r\n> >     ")
                    && request.ends_with("\r\n> >    ~~~\r\n> > 8) next\n\nLine mode: multiline"));
                return CompletionResult{U"value = 1\r\n> >    print(value)"};
            });
            f.session.SetText(L"> > 7) ~~~python\r\n> >    \r\n> >    ~~~\r\n> > 8) next");
            auto const& owners = f.session.RenderModel().editable_order;
            auto code = std::ranges::find_if(owners, [&](auto id) {
                auto source = f.session.EditableSource(id);
                return source && source->starts_with(U"~~~python");
            });
            expect(fatal(code != owners.end()));
            const auto offset = f.session.EditableSource(*code)->find(U'\n') + 1;
            f.session.SetSelection(folia::TextSelection::caret({*code, offset}));
            if (sourceMode) expect(fatal(f.session.EnterSourceMode()));
            f.controller->Cancel();
            f.Type(U" ");
            expect(fatal(f.Wait() && f.controller->Active()));
            expect(sameRequest.load());
            auto frame = f.session.RenderFrame();
            f.controller->Decorate(frame);
            expect(fatal(frame.completion.has_value()));
            expect(frame.completion->text == U"value = 1\r\n> >    print(value)");
            const auto before = f.session.TextUtf8();
            const auto selection = f.session.Selection();
            folia::reset_core_operation_counters();
            expect(fatal(f.controller->Accept(false)));
            auto newFrame = f.session.RenderFrame();
            f.controller->Decorate(newFrame);
            expect(!newFrame.completion);
            auto counts = folia::read_core_operation_counters();
            expect(counts.full_document_parses == 0_u && counts.full_document_serializations == 0_u);
            const auto saved = f.session.TextUtf8();
            expect(saved == "> > 7) ~~~python\r\n> >     value = 1\r\n> >    print(value)\r\n> >    ~~~\r\n> > 8) next") << saved;
            f.controller->Cancel();
            expect(f.Execute({.kind = folia::CommandKind::Undo}));
            expect(f.session.TextUtf8() == before && f.session.Selection() == selection);
            expect(f.Execute({.kind = folia::CommandKind::Redo}));
            expect(f.session.TextUtf8() == saved);
        }
    };
    "completion clips a table reply before the next cell and preserves literal escaped pipes"_test = [] {
        Fixture f(U" extra\\|literal| outside");
        f.session.SetText(L"> | First | Second |\n> | --- | --- |\n> | cell | keep |");
        const auto& owners = f.session.RenderModel().editable_order;
        auto cell = std::ranges::find_if(owners, [&](auto id) { return f.session.EditableSource(id) == U"cell"; });
        expect(fatal(cell != owners.end()));
        f.session.SetSelection(folia::TextSelection::caret({*cell, 4}));
        f.controller->Cancel();
        f.Type(U"s");
        const auto context = f.session.CaptureCompletionContext();
        expect(fatal(context.has_value()));
        expect(context->suffix == " | keep |");
        expect(fatal(f.Wait() && f.controller->Active()));
        auto frame = f.session.RenderFrame();
        f.controller->Decorate(frame);
        expect(fatal(frame.completion.has_value()));
        expect(frame.completion->text == U" extra\\|literal");
        const auto before = f.session.TextUtf8();
        expect(fatal(f.controller->Accept(false)));
        f.controller->Cancel();
        auto saved = f.session.TextUtf8();
        expect(saved.ends_with("> | cells extra\\|literal | keep |")) << saved;
        EditorSession reloaded;
        reloaded.SetText(winrt::to_hstring(saved));
        expect(reloaded.RenderModel().editable_order.size() == f.session.RenderModel().editable_order.size());
        expect(f.Execute({.kind = folia::CommandKind::Undo}));
        expect(f.session.TextUtf8() == before);
    };
    "completion ignores a copied downstream fence and keeps an inline splice at its displayed position"_test = [] {
        Fixture repeated(U"```python\nimport matplotlib");
        repeated.session.SetText(L"Script\n\n```python\nimport matplotlib\n```");
        auto owner = repeated.session.Selection().active.container_id;
        repeated.session.SetSelection(folia::TextSelection::caret({owner, 6}));
        repeated.controller->Cancel();
        repeated.Type(U":");
        expect(Pump([&] { return !repeated.states.empty() && repeated.states.back() == CompletionState::Empty; }));
        expect(!repeated.controller->Accept(false));
        expect(repeated.session.TextUtf8() == "Script:\n\n```python\nimport matplotlib\n```");

        Fixture inlineFence(U"```python");
        inlineFence.Type(U"x");
        expect(fatal(inlineFence.Wait()));
        auto frame = inlineFence.session.RenderFrame();
        inlineFence.controller->Decorate(frame);
        expect(fatal(frame.completion.has_value()));
        auto original = inlineFence.session.TextUtf8();
        auto preview = folia::cps_to_utf8(frame.completion->text);
        expect(inlineFence.controller->Accept(false));
        auto accepted = inlineFence.session.RenderFrame();
        inlineFence.controller->Decorate(accepted);
        expect(!accepted.completion);
        expect(inlineFence.session.TextUtf8() == original + preview);
        expect(inlineFence.session.RenderModel().blocks.size() == 1_u);
        expect(inlineFence.Execute({.kind = folia::CommandKind::Undo}));
        expect(inlineFence.session.TextUtf8() == original);
    };
    "completion captures bounded Markdown without a full document serialization"_test = [] {
        EditorSession session; session.SetText(L"first\n\n> nested **value**\n");
        folia::reset_core_operation_counters();
        auto context = session.CaptureCompletionContext();
        auto counts = folia::read_core_operation_counters();
        expect(context.has_value());
        if (context) expect(context->suffix == "first\n\n> nested **value**\n") << context->suffix;
        expect(counts.full_document_parses == 0_u && counts.full_document_serializations == 0_u);
        auto position = session.Selection().active, anchor = position;
        anchor.source_offset = 3; session.SetSelection(anchor, position);
        expect(!session.CaptureCompletionContext());
        EditorSession source; source.SetText(L"first\nsecond\nthird"); source.EnterSourceMode();
        auto owner = source.RenderModel().blocks.back().source_span.container_id;
        source.SetSelection(folia::TextSelection::caret({owner, 2}));
        auto sourceContext = source.CaptureCompletionContext(); expect(sourceContext.has_value());
        if (sourceContext) {
            expect(sourceContext->prefix == "first\nsecond\nth");
            expect(sourceContext->line_tail == U"ird");
        }
        auto firstOwner = source.RenderModel().blocks.front().source_span.container_id;
        source.SetSelection(folia::TextSelection::caret({firstOwner, 2}));
        auto following = source.CaptureCompletionContext(); expect(following.has_value());
        if (following) expect(following->suffix == "rst\nsecond\nthird");
    };
};
}
