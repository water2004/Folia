#include "support/completion_prompt.hpp"
#include "support/folia_test.hpp"
import folia.ai.completion;

using namespace boost::ut;
namespace {
using namespace folia::completion;

suite completion_edit_tests = [] {
    "completion sends the actual right-hand source and covers only the current line"_test = [] {
        auto context = capture(U"First\ncall();\nNext\nlast", 11);
        expect(context.prefix == "First\ncall(");
        expect(context.line_tail == U");");
        expect(context.suffix == ");\nNext\nlast");
        auto settings = completion_tests::PromptSettings();
        settings.instructions = "Policy: ${policy}; limit ${max_characters}.";
        settings.policies[1] = "stay local";
        settings.examples = {{"call(", "Next", "value);"}};
        const auto prompt = make_prompt(context, settings, LineMode::SingleLine);
        expect(prompt.instructions.starts_with("Policy: stay local; limit 512."));
        expect(prompt.stable_context + prompt.cursor_context == settings.document_prefix + context.prefix
            + settings.suffix_label + "<editable>);</editable>\nNext\nlast\n\nLine mode: single line");
        expect(prompt.examples.front().second == "value);");
    };

    "runtime prompt settings expand only instruction parameters and frame configured exchanges"_test = [] {
        auto settings = completion_tests::PromptSettings();
        settings.instructions = "Return source. ${policy} Limit ${max_characters}.";
        settings.policies[1] = "Keep ${max_characters} literal here.";
        settings.examples = {{"he", "lo\nworld", "l"}, {"call(", ");\nnext", "value"}};
        const auto context = capture(U"Fixed\n\n$x_}$", 10);
        const auto prompt = make_prompt(context, settings, LineMode::SingleLine);
        expect(prompt.instructions == "Return source. Keep ${max_characters} literal here. Limit 512.");
        expect(prompt.cursor_context.starts_with(context.prefix.substr(context.stable_prefix_bytes)));
        expect(fatal(prompt.examples.size() == 2_u));
        expect(prompt.examples[1].first == settings.document_prefix + "call(" + settings.suffix_label
            + "<editable>);</editable>\nnext");
        expect(prompt.examples[1].second == "value");
        settings.instructions += " ${unknown}";
        expect(validate_prompt_settings(settings).has_value());
        expect(throws([&] { (void)make_prompt(context, settings, LineMode::SingleLine); }));
        expect(validate_prompt_settings({}).has_value());
    };

    "completion calculates none partial and full coverage from the live line"_test = [] {
        auto context = capture(U"call();\nnext", 5);
        for (auto generated : {U"value", U"value)", U"value);"}) {
            const auto edit = prepare_completion(generated, context, LineMode::SingleLine, {}).edit;
            expect(fatal(edit.has_value()));
            expect(edit->before.empty() && edit->after == U"value");
        }
        auto covered = prepare_completion(U"<replace>left) right;</replace>", context, LineMode::SingleLine, {}).edit;
        expect(covered && covered->before == U")" && covered->after == U"left) right");
        auto tex = capture(U"$\\frac{}{}$", 7, {},
            {.block = Block::Math, .has_fence = true});
        auto edit = prepare_completion(U"<replace>a}{b}$</replace>", tex, LineMode::SingleLine, {}).edit;
        expect(edit && edit->before == U"}{" && edit->after == U"a}{b");
        expect(prepare_completion(U"", context, LineMode::SingleLine, {}).edit->empty());
    };

    "completion inserts or explicitly replaces ordinary right-hand text"_test = [] {
        const auto context = capture(U"Pack a light jacket.\r\n\r\nKeep this paragraph.", 7);
        const auto insertion = prepare_completion(U"spare ", context, LineMode::SingleLine, {}).edit;
        expect(insertion && insertion->before.empty() && insertion->after == U"spare ");
        const auto replacement = prepare_completion(U" <replace>warm scarf.</replace>\n", context, LineMode::SingleLine, {});
        expect(replacement.edit && replacement.edit->before == U"light jacket" && replacement.edit->after == U"warm scarf");
        expect(replacement.remaining.empty());
        const auto deletion = prepare_completion(U"<replace></replace>", context, LineMode::SingleLine, {}).edit;
        expect(deletion && deletion->before == U"light jacket." && deletion->after.empty());
        expect(!prepare_completion(U"<replace>warm coat.", context, LineMode::SingleLine, {}).edit);
        expect(!prepare_completion(U"<replace>warm coat.</replace>", context, LineMode::SingleLine, {}, false).edit);
        expect(!prepare_completion(U"<replace>warm coat.</replace>", context, LineMode::SingleLine, make_budget(7000, 4)).edit);
        const auto empty = capture(U"", 0);
        expect(prepare_completion(U"# Introduction", empty, LineMode::SingleLine, {}).edit == Edit{{}, U"# Introduction"});
    };

    "completion preserves literal Unicode TeX and leading line breaks"_test = [] {
        const Context context{"left"};
        for (std::u32string_view source : {U"\n\nnew", U"a\r\nb\rc", UR"({n}+\frac{1}{\sqrt{2}})", U"🙂é",
            U"<insert>possible markup</insert>", UR"({"oldText":"one","newText":"two"})"}) {
            const auto edit = prepare_completion(source, context, LineMode::Multiline, {}).edit;
            expect(edit && edit->before.empty() && edit->after == source);
        }
        const auto indented = capture(U"first\n    ", 10);
        expect(prepare_completion(U"    second", indented, LineMode::Multiline, {}).edit->after == U"second");
        expect(completion_tests::MakePrompt(indented).cursor_context.starts_with("    " + completion_tests::PromptSettings().suffix_label));
        expect(!prepare_completion(U"\x01", context, LineMode::Multiline, {}).edit);
    };

    "completion uses the same line boundaries for LF CRLF and CR replies"_test = [] {
        auto context = capture(U"left\r\nnext", 4);
        expect(first_boundary(U"\nfirst\nsecond", LineMode::SingleLine).value_or(0) == 6_u);
        expect(!first_boundary(U"\nfirst", LineMode::Multiline));
        for (auto reply : {U"first\n\nsecond", U"first\r\n\r\nsecond", U"first\r\rsecond"})
            expect(first_boundary(reply, LineMode::Multiline).value_or(0) == 5_u);
        expect(prepare_completion(U"next", context, LineMode::Multiline, {}).edit->empty());
        expect(prepare_completion(U"next\r\nmore", context, LineMode::Multiline, {}).edit->empty());
        expect(prepare_completion(U" more\r\nnext", context, LineMode::Multiline, {}).edit->after == U" more");
    };

    "completion sends Markdown and whitespace without rephrasing formula boundaries"_test = [] {
        constexpr std::u32string_view source = U"> - The result is\r\n>   \\[\r\n>      \r\n>   \\]\r\n";
        const auto caret = source.find(U"\r\n>   \\]");
        const auto context = capture(source, caret, {}, {.block = Block::Math, .depth = 3, .has_fence = true});
        const auto prompt = make_prompt(context, completion_tests::PromptSettings(), LineMode::Multiline);
        expect(context.prefix.ends_with(">      "));
        expect(context.suffix == "\r\n>   \\]\r\n");
        expect(prompt.stable_context + prompt.cursor_context == completion_tests::PromptSettings().document_prefix
            + context.prefix + completion_tests::PromptSettings().suffix_label + context.suffix + "\n\nLine mode: multiline");
        expect(prepare_completion(U"x^2", context, LineMode::Multiline, {}).edit->after == U"x^2");
        expect(prepare_completion(U"\r\n>   x^2", context, LineMode::Multiline, {}).edit->after == U"\r\n>   x^2");
    };

    "completion preserves recent and related chunks within the input budget"_test = [] {
        const auto budget = make_budget(1000);
        auto context = capture(U"A first line.\ncurrent", 21, budget);
        context.references = {
            {ReferenceKind::Similar, "similar", std::string(750, 's')},
            {ReferenceKind::RecentEdit, "recent", std::string(400, 'r')},
            {ReferenceKind::Related, "related", std::string(320, 'b')},
        };
        auto prompt = completion_tests::MakePrompt(context, budget);
        expect(prompt.stable_context.contains("recent") && prompt.stable_context.contains("related"));
        expect(!prompt.stable_context.contains("similar"));
        expect(prompt.cursor_context.starts_with("current"));
    };

    "fixed following blocks share the existing context budget and remain ahead of local edits"_test = [] {
        std::u32string source(3000, U'\U0001f642');
        source += U"\n\nstable upper\n\nabc\n\nstable lower\n\n";
        source.append(3000, U'\U0001f642');
        const auto caret = source.find(U"abc") + 1;
        const auto budget = make_budget(7000, 128);
        const auto context = capture(source, caret, budget);
        expect(context.prefix.ends_with("\n\nstable upper\n\na"));
        expect(context.suffix.starts_with("bc\n\nstable lower\n\n"));
        expect(context.prefix.size() + context.suffix.size() <= 7000_u);
        const auto first = completion_tests::MakePrompt(context, budget);
        source.replace(source.find(U"stable lower"), 12, U"edited lower");
        const auto changed = completion_tests::MakePrompt(capture(source, caret, budget), budget);
        expect(first.stable_context == changed.stable_context);
        expect(first.cursor_context != changed.cursor_context);
    };

    "stable surrounding context precedes the changing editing region"_test = [] {
        std::u32string source = U"unchanged upper line\nedit here\nunchanged lower line\nmore context";
        auto caret = source.find(U"here");
        const auto first = completion_tests::MakePrompt(capture(source, caret));
        for (std::size_t count = 0; count < 25; ++count) {
            source.insert(caret++, 1, U'x');
            const auto prompt = completion_tests::MakePrompt(capture(source, caret));
            expect(prompt.instructions == first.instructions);
            expect(prompt.stable_context == first.stable_context);
            expect(prompt.cursor_context != first.cursor_context);
        }
        for (auto at = source.find(U"edit"); at < source.find(U"\nunchanged lower"); ++at)
            expect(completion_tests::MakePrompt(capture(source, at)).stable_context == first.stable_context);
    };

    "literal replies preserve arbitrary Unicode right context without advancing over copied text"_test = [] {
        std::mt19937 random(20261105);
        constexpr std::u32string_view alphabet = U"ab{}\\_ 🙂é";
        for (int round = 0; round < 300; ++round) {
            std::u32string tail = U")", inserted = U"completion";
            for (unsigned count = random() % 90; count; --count) tail += alphabet[random() % alphabet.size()];
            for (unsigned count = random() % 24; count; --count) inserted += alphabet[random() % alphabet.size()];
            const auto context = capture(U"left " + tail + U"\nnext line", 5);
            for (auto const& reply : {inserted, inserted + tail}) {
                const auto edit = prepare_completion(reply, context, LineMode::SingleLine, {}).edit;
                expect(edit && edit->before.empty() && edit->after == inserted);
            }
        }
    };

    "the editable window is local Unicode source and copied right context stays outside the edit"_test = [] {
        const auto context = capture(U"x_} outside the edit\nnext line", 2);
        const auto edit = prepare_completion(U"{n} outside the edit\nnext line", context, LineMode::Multiline, {}).edit;
        expect(edit && edit->before.empty() && edit->after == U"{n");
        const auto long_line = capture(U"x_}" + std::u32string(1024, U'\U0001f642'), 2);
        expect(long_line.line_tail.size() == max_proposal_characters && long_line.line_tail.back() == U'\U0001f642');
    };

    "completion cache reuses a matching typed prefix with the same suffix"_test = [] {
        Cache cache;
        cache.put(capture(U"To )\nNext", 3), {{}, U"build once"});
        auto next = cache.get(capture(U"To build)\nNext", 8));
        expect(next && next->after == U" once");
        expect(!cache.get(capture(U"To write)\nNext", 8)));
        expect(!cache.get(capture(U"To build)\nChanged", 8)));
    };

    "diff keeps reused brackets as source and separates inserted arguments"_test = [] {
        Edit edit{U"}{}", U"a}{b}"};
        auto changes = diff(edit);
        expect(fatal(changes.size() == 2_u));
        expect(changes[0].before_begin == 0_u && changes[0].before_end == 0_u);
        expect(changes[1].before_begin == 2_u && changes[1].before_end == 2_u);
        auto prefix = prefix_edit(edit, 3);
        expect(prefix.before == U"}{" && prefix.after == U"a}{");
        expect(prefix_edit({U"old", U""}, 0).before == U"old");
    };

    "bounded diff reconstructs exact replacements and all partial acceptance boundaries"_test = [] {
        std::mt19937 random(20261104);
        const std::u32string alphabet = U"a{}(\U0001f642\u0301) \n";
        for (int round = 0; round < 300; ++round) {
            Edit edit;
            for (auto* text : {&edit.before, &edit.after})
                for (unsigned count = random() % 20; count; --count) *text += alphabet[random() % alphabet.size()];
            auto actual = edit.before;
            auto changes = diff(edit);
            for (auto it = changes.rbegin(); it != changes.rend(); ++it)
                actual.replace(it->before_begin, it->before_end - it->before_begin,
                    edit.after.substr(it->after_begin, it->after_end - it->after_begin));
            expect(bool(actual == edit.after));
            for (std::size_t count = 0; count <= edit.after.size(); ++count) {
                auto prefix = prefix_edit(edit, count);
                auto result = edit.before;
                result.replace(0, prefix.before.size(), prefix.after);
                result.replace(prefix.after.size(), edit.before.size() - prefix.before.size(), edit.after.substr(count));
                expect(bool(result == edit.after));
            }
        }
    };

    "completion multiline features count Unicode scalars and original indentation"_test = [] {
        Context context{"第一行\n  x", ")\r\n  下行", U")", 0, {.block = Block::Math, .depth = 2, .has_fence = true}};
        const auto features = multiline_features(context);
        expect(features[0] == 7.0_d);
        expect(features[1] == 3.0_d);
        expect(features[2] == 3.0_d);
        expect(features[3] == 1.0_d);
        expect(features[8] == 4.0_d);
        expect(features[10] == 2.0_d && features[11] == 2.0_d);
        expect(features[14] == 2.0_d && features[15] == 1.0_d && features.back() == 1.0_d);
        context.suffix = "closer)\n  下行";
        expect(features == multiline_features(context));
    };
};
}
