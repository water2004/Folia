export module folia.app.completion_syntax;
import std;
import folia.ai.completion;
import folia.markdown.block_line_recognizer;
import folia.math.editor.syntax;

namespace winrt::Folia {
export struct CompletionParts {
    std::u32string_view first;
    std::u32string_view remaining;
    bool boundary = false;
};

namespace {
using namespace folia::math::editor;
constexpr std::u32string_view whitespace = U" \t\r\n";

std::u32string_view spelling(std::u32string_view source, SourceRange range) {
    return source.substr(range.start, range.end - range.start);
}

std::optional<SourceRange> math_shift(std::u32string_view source, std::span<SyntaxToken const> tokens,
    std::size_t origin, std::u32string_view closer) {
    auto token = std::ranges::upper_bound(tokens, origin, {}, [](auto const& item) { return item.range.end; });
    for (; token != tokens.end(); ++token) {
        auto marker = token->range;
        const auto text = spelling(source, marker);
        if (text == U"$") {
            const auto next = std::next(token);
            if (next != tokens.end() && marker.end == next->range.start && spelling(source, next->range) == U"$")
                marker.end = (++token)->range.end;
        } else if (text != U"\\[" && text != U"\\]" && text != U"\\(" && text != U"\\)") {
            continue;
        }
        // Text arguments can hold inline math of their own.
        if (!token->inside_text || spelling(source, marker) == closer) return marker;
    }
    return {};
}

std::optional<SourceRange> markdown_fence(std::u32string_view source, std::span<SyntaxToken const> tokens,
    std::size_t origin) {
    const folia::detail::BlockLineRecognizer lines(source);
    const auto prior_break = origin ? source.find_last_of(U"\r\n", origin - 1) : source.npos;
    for (auto line = prior_break == source.npos ? 0 : prior_break + 1; line < source.size(); ) {
        const auto end = lines.line_content_end(line);
        if (lines.line_starts_fenced_code(line)) {
            const auto start = source.find_first_not_of(U" ", line);
            const auto token = std::ranges::lower_bound(tokens, start, {}, [](auto const& item) { return item.range.start; });
            if (start >= origin && (token == tokens.end() || !token->inside_text))
                return SourceRange{start, source.find_last_not_of(U" \t", end - 1) + 1};
        }
        line = lines.next_line_start(end);
    }
    return {};
}

std::size_t before_closer(std::u32string_view text, std::size_t marker) {
    const auto prefix = text.substr(0, marker);
    const auto line = prefix.find_last_of(U"\r\n");
    if (line == prefix.npos || prefix.substr(line + 1).find_first_not_of(U" \t") != prefix.npos) return marker;
    return line && prefix[line] == U'\n' && prefix[line - 1] == U'\r' ? line - 1 : line;
}

CompletionParts formula_parts(std::u32string_view text, CompletionParts parts,
    folia::completion::Context const& context, bool multiline, std::size_t limit) {
    auto const& scope = context.structure;
    const auto origin = context.syntax_prefix.size();
    auto source = context.syntax_prefix;
    source.append(parts.first.substr(0, limit + 1));
    SyntaxSession parser;
    auto const& tokens = parser.Update(source).tokens;
    auto marker = math_shift(source, tokens, origin, scope.closing);
    if (auto fence = markdown_fence(source, tokens, origin); fence && (!marker || fence->start < marker->start)) marker = fence;
    if (!marker) return parts;
    if (marker->start < origin || spelling(source, *marker) != scope.closing) return {};
    const auto body = text.substr(0, before_closer(text, marker->start - origin));
    if (body.find_first_not_of(whitespace) == body.npos) return {};
    if (scope.closing_present) return {.first = body, .boundary = true};
    const auto after = marker->end - origin;
    return {text.substr(0, after), multiline && scope.opening_line ? text.substr(after) : std::u32string_view{}, true};
}
}

export CompletionParts SplitCompletion(std::u32string_view text, folia::completion::Context const& context,
    bool multiline, folia::completion::Budget budget = {}) {
    const bool formula = context.structure.block == folia::completion::Block::Math;
    const auto cut = formula && multiline ? std::nullopt : folia::completion::first_boundary(text, context, multiline);
    CompletionParts parts{text.substr(0, cut.value_or(text.size())),
        multiline && cut ? text.substr(*cut) : std::u32string_view{}, cut.has_value()};
    if (formula && !parts.first.empty())
        return formula_parts(text, parts, context, multiline, std::min(budget.proposal_characters, std::size_t{512}));
    return parts;
}
}
