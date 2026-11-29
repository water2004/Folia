#include "support/completion_prompt.hpp"
#include "support/folia_test.hpp"
import folia.ai.completion;

using namespace boost::ut;
namespace {
suite completion_tests = [] {
    "completion request remains bounded for 10 MB documents"_test = [] {
        std::u32string source(10 * 1024 * 1024, U'x');
        auto const& settings = completion_tests::PromptSettings();
        const auto framing = settings.document_prefix.size() + settings.suffix_label.size();
        using namespace folia::completion;
        const Budget budget;
        const auto empty = completion_tests::MakePrompt({}, budget);
        for (auto offset : {std::size_t{0}, source.size() / 2, source.size()}) {
            auto context = capture(source, offset, budget);
            auto prompt = completion_tests::MakePrompt(context, budget);
            const auto captured = context.prefix.size() + context.suffix.size();
            expect(captured <= budget.context_bytes);
            expect(context.line_tail.size() <= max_proposal_characters);
            expect(bool(prompt.examples == empty.examples));
            const auto document_end = prompt.cursor_context.rfind("\n\nLine mode: ");
            expect(fatal(document_end != std::string::npos));
            const auto markers = context.line_tail.empty() ? 0u : std::string_view("<editable></editable>").size();
            expect(prompt.stable_context.size() + document_end == framing + captured + markers);
            expect(prompt.instructions.contains("at most 512 characters"));
        }
    };
    "completion budgets bound encoded Unicode and untrusted custom limits"_test = [] {
        std::u32string source(10000, U'\U0001f642');
        auto c = folia::completion::capture(source, 5000,
            {(std::numeric_limits<std::size_t>::max)(), (std::numeric_limits<std::uint32_t>::max)()});
        expect(!c.prefix.empty() && c.prefix.size() + c.suffix.size() <= folia::completion::max_context_bytes);
        const auto untrusted = (std::numeric_limits<std::size_t>::max)();
        expect(completion_tests::MakePrompt(c, {.suggestion_characters = untrusted}).instructions.contains("at most 512 characters"));
        expect(c.prefix.substr(0, 4) == std::string("\xf0\x9f\x99\x82"));
        expect(source.size() == 10000_u);
    };
    "completion long paragraph context keeps a stable provider cache prefix while typing"_test = [] {
        std::u32string source(10000, U'x');
        auto before = folia::completion::capture(source, 5000);
        source[5000] = U'y';
        auto after = folia::completion::capture(source, 5001);
        expect(after.prefix.starts_with(before.prefix));
        expect(after.prefix.size() == before.prefix.size() + 1);
        expect(after.prefix.back() == 'y');
        auto first = completion_tests::MakePrompt(before), second = completion_tests::MakePrompt(after);
        expect(first.instructions == second.instructions);
        expect(first.stable_context == second.stable_context);
        expect(bool(first.examples == second.examples));
    };
    "completion configurable budgets stay bounded for a ten megabyte document"_test = [] {
        using namespace folia::completion;
        std::u32string source(10 * 1024 * 1024, U'x');
        for (std::size_t bytes : {1000, 7000, 64000}) {
            const auto budget = make_budget(bytes, 64);
            auto context = capture(source, source.size() / 2, budget);
            expect(context.prefix.size() + context.suffix.size() <= bytes);
            expect(completion_tests::MakePrompt(context, budget).instructions.contains("at most 64 characters"));
        }
    };
    "completion eagerness changes stable instructions without changing context or output budget"_test = [] {
        folia::completion::Context context{"abc", "suffix"};
        auto conservative = completion_tests::MakePrompt(context, {}, folia::completion::Eagerness::Conservative);
        auto balanced = completion_tests::MakePrompt(context);
        auto proactive = completion_tests::MakePrompt(context, {}, folia::completion::Eagerness::Proactive);
        expect(conservative.instructions != balanced.instructions && balanced.instructions != proactive.instructions);
        expect(conservative.stable_context == proactive.stable_context
            && conservative.cursor_context == proactive.cursor_context);
        for (const auto* prompt : {&conservative, &balanced, &proactive})
            expect(prompt->instructions.contains("at most 512 characters"));
    };
    "completion proposal consumes typed and accepted prefixes without regeneration"_test = [] {
        folia::completion::Proposal proposal;
        proposal.set(9, 2, {{}, U" hello 世界"});
        expect(proposal.consume(9, 2, U" hello"));
        expect(proposal.at(9, 8));
        expect(proposal.text() == U" 世界");
        expect(!proposal.consume(10, 8, U" "));
        expect(proposal.text().empty());
        proposal.set(9, 2, {{}, U"abc"});
        expect(!proposal.consume(9, 2, U"abx"));
        expect(proposal.text().empty());
    };
    "completion cache is bounded LRU and clears document-derived text"_test = [] {
        folia::completion::Cache cache(64, 2);
        folia::completion::Context a{"a"}, b{"b"}, c{"c"};
        cache.put(a, {{}, U"one"}); cache.put(b, {{}, U"two"});
        expect(cache.get(a).has_value());
        cache.put(c, {{}, U"three"});
        expect(!cache.get(b));
        expect(cache.get(a).value().after == U"one");
        cache.put(c, {{}, std::u32string(40, U'x')});
        expect(cache.bytes() <= 64_u);
        expect(cache.size() <= 2_u);
        cache.clear();
        expect(cache.bytes() == 0_u); expect(cache.size() == 0_u);
    };
    "completion output is bounded without restricting document line structure"_test = [] {
        using namespace folia::completion;
        const Context context{"left"};
        const auto over_limit = prepare_completion(std::u32string(513, U'a'), context, LineMode::Multiline, {});
        expect(fatal(over_limit.edit.has_value()));
        expect(over_limit.edit->after.size() == 512_u);
        const auto lines = prepare_completion(U"a\nb\nc\nd\ne", context, LineMode::Multiline, {});
        expect(lines.edit && lines.edit->after == U"a\nb\nc\nd\ne");
    };
};
}
