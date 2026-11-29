module folia.ai.completion;
import std;

namespace folia::completion {
namespace {
std::u32string scalars(std::string_view text) {
    std::u32string out;
    for (std::size_t at = 0; at < text.size();) {
        auto lead = static_cast<unsigned char>(text[at++]);
        if (lead < 0x80) { out.push_back(lead); continue; }
        auto extra = lead < 0xe0 ? 1 : lead < 0xf0 ? 2 : 3;
        char32_t value = lead & (extra == 1 ? 0x1f : extra == 2 ? 0x0f : 0x07);
        if (text.size() - at < extra) break;
        while (extra--) value = (value << 6) | (static_cast<unsigned char>(text[at++]) & 0x3f);
        out.push_back(value);
    }
    return out;
}

std::u32string_view trim_horizontal(std::u32string_view line) {
    const auto start = line.find_first_not_of(U" \t\r");
    if (start == line.npos) return {};
    return line.substr(start, line.find_last_not_of(U" \t\r") - start + 1);
}

std::u32string_view first_line(std::u32string_view value) {
    return value.substr(0, value.find(U'\n'));
}

std::optional<std::size_t> repeated_next_line(std::u32string_view candidate, std::u32string_view suffix) {
    auto start = suffix.find_first_not_of(U" \t\n\r");
    if (start == suffix.npos) return {};
    const auto next = trim_horizontal(first_line(suffix.substr(start)));
    for (auto boundary = candidate.find(U'\n'); boundary != candidate.npos;
        boundary = candidate.find(U'\n', boundary + 1)) {
        auto line = trim_horizontal(first_line(candidate.substr(boundary + 1)));
        if (line == next) return boundary;
    }
    if (trim_horizontal(candidate) == next) return 0;
    return {};
}

std::size_t math_delimiter_length(std::u32string_view text) {
    if (text.front() == U'$') return text.starts_with(U"$$") ? 2 : 1;
    if (text.front() == U'\\' && text.size() >= 2 && std::u32string_view(U"[]()").contains(text[1])) return 2;
    if (text.front() == U'`' || text.front() == U'~') {
        const auto count = std::min(text.find_first_not_of(text.front()), text.size());
        if (count >= 3) return count;
    }
    return 0;
}

std::optional<std::size_t> math_body_end(std::u32string_view text, Structure const& structure) {
    std::size_t groups = 0;
    for (std::size_t at = 0; at < text.size(); ++at) {
        auto rest = text.substr(at);
        if (const auto length = math_delimiter_length(rest)) {
            const auto marker = rest.substr(0, length);
            if (marker == structure.closing) {
                if (!structure.closing_present) return at + length;
                const auto line_break = at ? text.rfind(U'\n', at - 1) : text.npos;
                if (line_break != text.npos && trim_horizontal(text.substr(line_break + 1, at - line_break - 1)).empty())
                    return line_break;
                return at;
            }
            // TeX groups can contain literal text and nested inline TeX.
            // An outer Markdown delimiter would leave the active formula.
            if (!groups) return {};
            at += length - 1;
        } else if (text[at] == U'\\' && at + 1 < text.size()) {
            ++at;
        } else if (text[at] == U'{') {
            ++groups;
        } else if (text[at] == U'}' && groups) {
            --groups;
        }
    }
    return text.size();
}

struct Alignment {
    Edit const& edit;
    std::size_t width;
    std::vector<std::uint16_t> lengths;
    explicit Alignment(Edit const& value) : edit(value), width(value.after.size() + 1) {
        if (edit.before.size() > 128 || edit.after.size() > 512)
            throw std::invalid_argument("Completion edit exceeds its bounded window.");
        lengths.resize((edit.before.size() + 1) * width);
        for (auto i = edit.before.size(); i-- > 0;)
            for (auto j = edit.after.size(); j-- > 0;)
                lengths[i * width + j] = edit.before[i] == edit.after[j]
                    ? 1 + get(i + 1, j + 1) : std::max(get(i + 1, j), get(i, j + 1));
    }
    std::uint16_t get(std::size_t i, std::size_t j) const { return lengths[i * width + j]; }
    bool equal(std::size_t i, std::size_t j) const {
        return i < edit.before.size() && j < edit.after.size() && edit.before[i] == edit.after[j];
    }
    void step(std::size_t& i, std::size_t& j) const {
        if (equal(i, j)) { ++i; ++j; }
        else if (i < edit.before.size() && (j == edit.after.size() || get(i + 1, j) >= get(i, j + 1))) ++i;
        else ++j;
    }
};
}
std::size_t suffix_coverage(std::u32string_view suggestion, std::u32string_view tail) {
    if (tail.empty() || suggestion.empty()) return 0;
    if (suggestion.contains(tail)) return tail.size();
    std::size_t from = 0, covered = 0;
    for (auto c : tail) {
        const auto found = suggestion.find(c, from);
        if (found == suggestion.npos) break;
        from = found + 1;
        ++covered;
    }
    return covered;
}

std::optional<Edit> make_edit(std::u32string_view text, Context const& context, Budget budget) {
    const auto limit = std::min(budget.proposal_characters, std::size_t{512});
    if (text.size() > limit) return {};
    if (text.empty() || text.find_first_not_of(U" \t\r\n") == text.npos) return Edit{};
    if (!eligible(context)) return {};
    Edit result;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const auto ch = text[i];
        if (ch == U'\r') {
            result.after += U'\n';
            if (i + 1 < text.size() && text[i + 1] == U'\n') ++i;
        } else if (ch >= 32 || ch == U'\n' || ch == U'\t') result.after += ch;
        else return {};
    }
    if (context.structure.block == Block::Math) {
        const auto end = math_body_end(result.after, context.structure);
        if (!end) return Edit{};
        result.after.resize(*end);
    }
    if (auto repeated = repeated_next_line(result.after, scalars(context.suffix)))
        result.after.resize(*repeated);
    const auto end = context.prefix.find_last_not_of(" \t");
    const auto trailing = scalars(std::string_view(context.prefix).substr(end == context.prefix.npos ? 0 : end + 1));
    const auto leading = std::u32string_view(result.after).substr(0, result.after.find_first_not_of(U" \t"));
    if (leading.starts_with(trailing)) result.after.erase(0, trailing.size());
    else if (trailing.starts_with(leading)) result.after.erase(0, leading.size());
    if (result.after.find_first_not_of(U" \t\r\n") == result.after.npos) return Edit{};
    if (context.at_opening_line_end() && !trim_horizontal(first_line(result.after)).empty()) {
        if (result.after.size() == limit) return {};
        result.after.insert(result.after.begin(), U'\n');
    }
    result.before = context.line_tail.substr(0, suffix_coverage(result.after, context.line_tail));
    // Exact trailing source remains in place, also preserving the original
    // caret convention around paired Markdown and TeX markers.
    while (!result.before.empty() && !result.after.empty() && result.before.back() == result.after.back()) {
        result.before.pop_back(); result.after.pop_back();
    }
    return result;
}

std::optional<std::size_t> first_boundary(std::u32string_view text, Context const& context, bool multiline) {
    const auto content = text.find_first_not_of(U" \t\r\n");
    if (content == text.npos) return {};
    if (!multiline) {
        const auto end = text.find_first_of(U"\r\n", content);
        return end == text.npos ? std::nullopt : std::optional{end};
    }
    if (!context.structure.closing.empty()) {
        auto start = content;
        for (auto end = text.find(U'\n', start); end != text.npos; end = text.find(U'\n', start)) {
            if (trim_horizontal(text.substr(start, end - start)) == context.structure.closing) return end;
            start = end + 1;
        }
        return {};
    }
    for (auto end = text.find(U'\n', content); end != text.npos; end = text.find(U'\n', end + 1)) {
        auto next = text.find(U'\n', end + 1);
        if (next == text.npos) break;
        if (trim_horizontal(text.substr(end + 1, next - end - 1)).empty()) return end;
    }
    return {};
}
std::vector<Change> diff(Edit const& edit) {
    Alignment alignment(edit);
    std::vector<Change> result;
    std::size_t i = 0, j = 0;
    while (i < edit.before.size() || j < edit.after.size()) {
        if (alignment.equal(i, j)) { ++i; ++j; continue; }
        Change change{i, i, j, j};
        do { alignment.step(i, j); }
        while ((i < edit.before.size() || j < edit.after.size()) && !alignment.equal(i, j));
        change.before_end = i; change.after_end = j;
        result.push_back(change);
    }
    return result;
}
Edit prefix_edit(Edit const& edit, std::size_t count) {
    count = std::min(count, edit.after.size());
    if (count == edit.after.size()) return edit;
    Alignment alignment(edit);
    std::size_t i = 0, j = 0;
    while (j < count) alignment.step(i, j);
    return {edit.before.substr(0, i), edit.after.substr(0, count)};
}
void Proposal::set(std::uint64_t owner, std::size_t offset, Edit edit) {
    if (edit.before.size() > 128 || edit.after.size() > 512)
        throw std::invalid_argument("Completion edit exceeds its bounded window.");
    owner_ = owner; offset_ = offset; edit_ = std::move(edit); ++generation_;
}
void Proposal::clear() {
    if (active()) { edit_ = {}; ++generation_; }
}
bool Proposal::at(std::uint64_t owner, std::size_t offset) const {
    return active() && owner_ == owner && offset_ == offset;
}
bool Proposal::consume(std::uint64_t owner, std::size_t offset, std::u32string_view inserted) {
    if (!at(owner, offset) || inserted.empty() || !edit_.after.starts_with(inserted)) { clear(); return false; }
    auto accepted = prefix_edit(edit_, inserted.size());
    edit_.before.erase(0, accepted.before.size()); edit_.after.erase(0, inserted.size());
    offset_ += inserted.size(); ++generation_; return true;
}
}
