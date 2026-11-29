#include "support/completion_prompt.hpp"
#include "support/folia_test.hpp"
import folia.ai.completion;

using namespace boost::ut;
namespace {
using namespace folia::completion;

suite completion_edit_tests = [] {
    "completion separates model suffix from the local line tail"_test = [] {
        auto context = capture(U"First\ncall();\nNext\nlast", 11);
        expect(context.prefix == "First\ncall(");
        expect(context.line_tail == U");");
        expect(context.suffix == "Next\nlast");
        expect(eligible(context));
        auto settings = completion_tests::PromptSettings();
        settings.instructions = "Policy: ${policy}; limit ${max_characters}.";
        settings.policies[1] = "stay local";
        settings.examples = {{"call(", "Next", "value);"}};
        const auto prompt = make_prompt(context, settings);
        expect(prompt.instructions.starts_with("Policy: stay local; limit 512."));
        expect(prompt.context + prompt.cursor == settings.document_prefix + context.prefix + settings.suffix_label + context.suffix);
        expect(prompt.examples.front().second == "value);");
        expect(!prompt.cursor.contains(");"));
        settings.instructions = "${unknown}";
        expect(validate_prompt_settings(settings).has_value());
    };

    "completion calculates none partial and full coverage from the live line"_test = [] {
        auto context = capture(U"call();\nnext", 5);
        expect(suffix_coverage(U"value", context.line_tail) == 0_u);
        expect(suffix_coverage(U"value)", context.line_tail) == 1_u);
        expect(suffix_coverage(U"value);", context.line_tail) == 2_u);
        expect(suffix_coverage(U"left) right;", context.line_tail) == 2_u);
        for (auto generated : {U"value", U"value)", U"value);"}) {
            const auto edit = make_edit(generated, context);
            expect(fatal(edit.has_value()));
            expect(edit->before.empty() && edit->after == U"value");
        }
        auto tex = capture(U"$\\frac{}{}$", 7, {}, {}, {}, "\n",
            {.block = Block::Math, .closing = U"$", .inline_only = true, .closing_present = true});
        auto edit = make_edit(U"a}{b}$", tex);
        expect(edit && edit->before == U"}{" && edit->after == U"a}{b");
        expect(make_edit(U"", context)->empty());
    };

    "completion gates ordinary right hand text before generating proposals"_test = [] {
        expect(!eligible(capture(U"first then run tests", 6)));
        expect(!make_edit(U"compile", capture(U"first then run tests", 6)));
        expect(eligible(capture(U"first ", 6)));
        expect(eligible(capture(U"first\n\nnext", 6)));
        expect(eligible(capture(U"$a_$", 3, {}, {}, {}, "\n", {.block = Block::Math, .inline_only = true})));
        expect(!eligible(capture(std::u32string(1000, U')'), 0)));
        expect(!eligible(capture(U"", 0)));
    };

    "completion preserves literal Unicode TeX and leading line breaks"_test = [] {
        const Context context{"left"};
        expect(make_edit(U"\n\nnew", context)->after == U"\n\nnew");
        expect(make_edit(U"a\r\nb\rc", context)->after == U"a\nb\nc");
        expect(make_edit(UR"({n}+\frac{1}{\sqrt{2}})", context)->after == UR"({n}+\frac{1}{\sqrt{2}})");
        expect(make_edit(U"🙂é", context)->after == U"🙂é");
        const auto indented = capture(U"first\n    ", 10);
        expect(make_edit(U"    second", indented)->after == U"second");
        expect(completion_tests::MakePrompt(indented).cursor.starts_with(completion_tests::PromptSettings().suffix_label));
        expect(!make_edit(U"\x01", context));
        expect(make_edit(U"<insert>possible markup</insert>", context)->after == U"<insert>possible markup</insert>");
    };

    "completion splits at the first useful boundary and trims copied next lines"_test = [] {
        auto context = capture(U"left\nnext", 4);
        expect(first_boundary(U"\nfirst\nsecond", context, false).value_or(0) == 6_u);
        expect(!first_boundary(U"\nfirst", context, true));
        expect(first_boundary(U"first\n\nsecond", context, true).value_or(0) == 5_u);
        auto math = capture(U"$$\n\n$$\nNext", 2, {}, {}, {}, "\n",
            {.block = Block::Math, .opening_line = true, .closing = U"$$"});
        auto text = U"\na\n\nb\n$$\n\nFollowing";
        auto boundary = first_boundary(text, math, true);
        expect(boundary.value_or(0) == 8_u);
        expect(make_edit(std::u32string_view(text).substr(0, boundary.value_or(0)), math)->after == U"\na\n\nb");
        expect(make_edit(U"next", context)->empty());
    };

    "completion inserts a missing line break before a fenced body"_test = [] {
        for (auto [source, shape] : {std::pair{U"$$", Block::Math}, std::pair{U"\\[", Block::Math},
             std::pair{U"```cpp", Block::Code}}) {
            const std::u32string_view opening(source);
            auto context = capture(opening, opening.size(), {}, {}, {}, "\n",
                {.block = shape, .opening_line = true});
            expect(make_edit(U"body", context)->after == U"\nbody");
            expect(make_edit(U"\nbody", context)->after == U"\nbody");
            expect(!make_edit(U"body", context, {.proposal_characters = 4}));
        }
    };

    "completion scopes LaTeX replies to the formula and preserves its own closer"_test = [] {
        auto math = capture(U"The previous result.\n\n\\[\n\n\\]\n\nThe next paragraph.", 25, {}, {}, {}, "\n",
            {.block = Block::Math, .empty_body = true, .closing = U"\\]", .closing_present = true});
        expect(math.prefix.ends_with("\\[\n"));
        expect(math.suffix.starts_with("\\]"));
        auto prompt = completion_tests::MakePrompt(math);
        expect(prompt.multiline);
        expect(prompt.instructions.contains("only the LaTeX continuation of its body"));
        expect(prompt.instructions.contains("closing delimiter is already in the document"));

        auto wrapper = make_edit(U"根据 \u03b1 的定义，写出 \\(x\\) 的值\n\\[\nx^2\n\\]", math);
        expect(wrapper && wrapper->empty());
        auto fenced = make_edit(U"```latex\nx^2\n```", math);
        expect(fenced && fenced->empty());
        auto body = make_edit(U"x^2\\text{，其中 $x>0$}\\\\[4pt]\ny^2\n\\]\n普通正文", math);
        expect(body && body->after == U"x^2\\text{，其中 $x>0$}\\\\[4pt]\ny^2");
        auto copied = make_edit(U"\\]", math);
        expect(copied && copied->empty());

        auto unclosed = capture(U"\\[", 2, {}, {}, {}, "\n",
            {.block = Block::Math, .opening_line = true, .closing = U"\\]"});
        expect(completion_tests::MakePrompt(unclosed).instructions.contains("close the display on a separate line with \\]"));
        auto completed = make_edit(U"\nx^2\n\\]\n\nThe next paragraph.", unclosed);
        expect(completed && completed->after == U"\nx^2\n\\]");
    };

    "completion preserves recent and related chunks within the input budget"_test = [] {
        const auto budget = make_budget(1000, 128);
        auto context = capture(U"A first line.\ncurrent", 21, {}, budget);
        context.references = {
            {ReferenceKind::Similar, "similar", std::string(750, 's')},
            {ReferenceKind::RecentEdit, "recent", std::string(400, 'r')},
            {ReferenceKind::Related, "related", std::string(320, 'b')},
        };
        auto prompt = completion_tests::MakePrompt(context, budget);
        expect(prompt.context.contains("recent") && prompt.context.contains("related"));
        expect(!prompt.context.contains("similar"));
        expect(prompt.cursor.starts_with("current"));
    };

    "completion cache reuses a matching typed prefix with the same suffix"_test = [] {
        Cache cache;
        cache.put(capture(U"To )\nNext", 3), {{}, U"build once"});
        auto next = cache.get(capture(U"To build)\nNext", 8));
        expect(next && next->after == U" once");
        expect(!cache.get(capture(U"To write)\nNext", 8)));
        expect(!cache.get(capture(U"To build)\nChanged", 8)));
    };

    "completion diff keeps reused brackets as source through partial acceptance"_test = [] {
        Edit edit{U"}{}", U"a}{b}"};
        auto changes = diff(edit);
        expect(fatal(changes.size() == 2_u));
        expect(changes[0].before_begin == 0_u && changes[0].before_end == 0_u);
        expect(changes[1].before_begin == 2_u && changes[1].before_end == 2_u);
        auto prefix = prefix_edit(edit, 3);
        expect(prefix.before == U"}{" && prefix.after == U"a}{");
    };

    "completion bounded diff reconstructs all partial acceptance boundaries"_test = [] {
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
        Context context{"第一行\n  x", "  下行", {}, 0, true, {.block = Block::Math, .depth = 2, .closing = U"$$"}};
        const auto features = multiline_features(context);
        expect(features[0] == 7.0_d);
        expect(features[1] == 3.0_d);
        expect(features[2] == 3.0_d);
        expect(features[3] == 1.0_d);
        expect(features[8] == 4.0_d);
        expect(features[10] == 2.0_d && features[11] == 2.0_d);
        expect(features[14] == 2.0_d && features[15] == 1.0_d && features.back() == 1.0_d);
        context.structure.opening_line = true;
        expect(request_multiline(context));
        context.structure.inline_only = true;
        expect(!request_multiline(context));
    };
};
}
