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
    return value.substr(0, value.find_first_of(U"\r\n"));
}

std::optional<std::size_t> repeated_next_line(std::u32string_view candidate, std::u32string_view next) {
    next = trim_horizontal(next);
    if (trim_horizontal(first_line(candidate)) == next) return 0;
    for (auto boundary = candidate.find_first_of(U"\r\n"); boundary != candidate.npos;) {
        auto start = boundary + 1;
        if (candidate[boundary] == U'\r' && start < candidate.size() && candidate[start] == U'\n') ++start;
        auto line = trim_horizontal(first_line(candidate.substr(start)));
        if (line == next) return boundary;
        boundary = candidate.find_first_of(U"\r\n", start);
    }
    return {};
}

std::u32string_view before_copied_line(std::u32string_view text, std::string_view suffix) {
    const auto end = suffix.find_first_of("\r\n");
    if (end == suffix.npos) return text;
    const auto start = suffix.find_first_not_of(" \t\r\n", end);
    if (start == suffix.npos) return text;
    const auto line = suffix.substr(start);
    const auto repeated = repeated_next_line(text, scalars(line.substr(0, line.find_first_of("\r\n"))));
    return text.substr(0, repeated.value_or(text.size()));
}

struct Alignment {
    Edit const& edit;
    std::size_t width;
    std::vector<std::uint16_t> lengths;
    explicit Alignment(Edit const& value) : edit(value), width(value.after.size() + 1) {
        if (edit.before.size() > max_proposal_characters)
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
bool valid_source(std::u32string_view text) {
    return std::ranges::none_of(text, [](char32_t c) {
        return c < U' ' && c != U'\r' && c != U'\n' && c != U'\t';
    });
}

std::u32string_view inserted_source(std::u32string_view text, Context const& context) {
    const auto end = context.prefix.find_last_not_of(" \t");
    const auto trailing = scalars(std::string_view(context.prefix).substr(end == context.prefix.npos ? 0 : end + 1));
    const auto leading = text.substr(0, text.find_first_not_of(U" \t"));
    if (leading.starts_with(trailing)) text.remove_prefix(trailing.size());
    else if (trailing.starts_with(leading)) text.remove_prefix(leading.size());
    // A literal insertion can repeat nearby source. Remove only an exact
    // overlap at the splice. The existing suffix stays untouched.
    const std::u32string_view right = context.line_tail;
    for (auto overlap = std::min(text.size(), right.size()); overlap; --overlap) {
        if (!text.ends_with(right.substr(0, overlap))) continue;
        text.remove_suffix(overlap);
        break;
    }
    return text.find_first_not_of(U" \t\r\n") == text.npos ? std::u32string_view{} : text;
}

std::u32string_view trim_response(std::u32string_view text) {
    const auto first = text.find_first_not_of(U" \t\r\n");
    if (first == text.npos) return {};
    return text.substr(first, text.find_last_not_of(U" \t\r\n") - first + 1);
}
}

std::optional<std::size_t> first_boundary(std::u32string_view text, LineMode mode) {
    const auto content = text.find_first_not_of(U" \t\r\n");
    if (content == text.npos) return {};
    if (mode == LineMode::SingleLine) {
        const auto end = text.find_first_of(U"\r\n", content);
        return end == text.npos ? std::nullopt : std::optional{end};
    }
    for (auto end = text.find_first_of(U"\r\n", content); end != text.npos;) {
        auto start = end + 1;
        if (text[end] == U'\r' && start < text.size() && text[start] == U'\n') ++start;
        const auto next = text.find_first_of(U"\r\n", start);
        if (next == text.npos) break;
        if (trim_horizontal(text.substr(start, next - start)).empty()) return end;
        end = next;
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
PreparedCompletion prepare_insertion(std::u32string_view text, const Context& context, LineMode mode, Budget budget) {
    text = before_copied_line(text, context.suffix);
    const auto boundary = first_boundary(text, mode);
    const auto source = inserted_source(text.substr(0, std::min(boundary.value_or(text.size()), max_proposal_characters)), context);
    if (!valid_source(source)) return {};
    const auto limit = budget.suggestion_limit();
    Edit edit{{}, std::u32string(source.substr(0, limit))};
    const bool has_next = boundary && *boundary <= max_proposal_characters
        && mode == LineMode::Multiline && source.size() <= limit;
    return {std::move(edit), has_next ? text.substr(*boundary) : std::u32string_view{}};
}

PreparedCompletion prepare_completion(std::u32string_view text, const Context& context, LineMode mode, Budget budget,
    bool response_complete) {
    constexpr std::u32string_view open = U"<replace>", close = U"</replace>";
    const auto response = trim_response(text);
    if (!response.starts_with(open)) return prepare_insertion(text, context, mode, budget);
    if (!response_complete || context.line_tail.empty()
        || response.size() < open.size() + close.size() || !response.ends_with(close)) return {};

    auto before = std::u32string_view(context.line_tail);
    auto after = response.substr(open.size(), response.size() - open.size() - close.size());
    if (after.contains(close) || !valid_source(after)
        || (mode == LineMode::SingleLine && first_boundary(after, mode))) return {};
    // Keep an identical end in place so accepting the edit leaves the
    // caret just after the changed source.
    while (!before.empty() && !after.empty() && before.back() == after.back()) {
        before.remove_suffix(1);
        after.remove_suffix(1);
    }
    if (after.size() > budget.suggestion_limit()) return {};
    return {Edit{std::u32string(before), std::u32string(after)}};
}

void Proposal::set(std::uint64_t owner, std::size_t offset, Edit edit) {
    if (edit.before.size() > max_proposal_characters || edit.after.size() > max_proposal_characters)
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
