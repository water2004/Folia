module folia.ai.completion;
import std;

namespace folia::completion {
namespace {
std::size_t utf8_size(char32_t c) {
    return c < 0x80 ? 1 : c < 0x800 ? 2 : c < 0x10000 ? 3 : 4;
}

void append(std::string& out, char32_t c) {
    if (c > 0x10ffff || (c >= 0xd800 && c < 0xe000)) c = 0xfffd;
    if (c < 0x80) out += static_cast<char>(c);
    else if (c < 0x800) {
        out += static_cast<char>(0xc0 | (c >> 6));
        out += static_cast<char>(0x80 | (c & 63));
    } else if (c < 0x10000) {
        out += static_cast<char>(0xe0 | (c >> 12));
        out += static_cast<char>(0x80 | ((c >> 6) & 63));
        out += static_cast<char>(0x80 | (c & 63));
    } else {
        out += static_cast<char>(0xf0 | (c >> 18));
        out += static_cast<char>(0x80 | ((c >> 12) & 63));
        out += static_cast<char>(0x80 | ((c >> 6) & 63));
        out += static_cast<char>(0x80 | (c & 63));
    }
}

std::string encode(std::u32string_view value) {
    std::string result;
    for (auto c : value) append(result, c);
    return result;
}

std::u32string_view head(std::u32string_view value, std::size_t bytes) {
    std::size_t end = 0;
    while (end < value.size()) {
        auto size = utf8_size(value[end]);
        if (size > bytes) break;
        bytes -= size;
        ++end;
    }
    return value.substr(0, end);
}

std::u32string_view tail(std::u32string_view value, std::size_t bytes) {
    auto start = value.size();
    while (start) {
        auto size = utf8_size(value[start - 1]);
        if (size > bytes) break;
        bytes -= size;
        --start;
    }
    return value.substr(start);
}

std::size_t weight(Context const& context, Edit const& edit) {
    std::size_t bytes = context.prefix.size() + context.suffix.size()
        + sizeof(char32_t) * (context.line_tail.size() + edit.before.size() + edit.after.size());
    for (auto const& reference : context.references) bytes += reference.label.size() + reference.source.size();
    return bytes;
}

std::size_t scalar_count(std::string_view utf8) {
    return std::ranges::count_if(utf8, [](unsigned char byte) { return (byte & 0xc0) != 0x80; });
}
}

Budget make_budget(std::size_t context_bytes, std::size_t suggestion_characters) {
    if (context_bytes < 1000 || context_bytes > max_context_bytes
        || suggestion_characters < 1 || suggestion_characters > max_proposal_characters)
        throw std::invalid_argument("Completion budget is out of range.");
    return {context_bytes, suggestion_characters};
}

Context capture(std::u32string_view source, std::size_t caret, Budget budget, Structure structure) {
    const auto limit = std::min(budget.context_bytes, max_context_bytes);
    caret = std::min(caret, source.size());
    const auto after = source.substr(caret);
    auto captured_suffix = head(after, limit * 15 / 100);
    auto suffix = encode(captured_suffix);
    auto prefix = encode(tail(source.substr(0, caret), limit - suffix.size()));
    if (limit - prefix.size() > suffix.size()) {
        captured_suffix = head(after, limit - prefix.size());
        suffix = encode(captured_suffix);
    }
    auto line_tail = captured_suffix.substr(0, max_proposal_characters);
    line_tail = line_tail.substr(0, line_tail.find_first_of(U"\r\n"));
    const auto last_break = prefix.find_last_of("\r\n");
    const auto stable = last_break == prefix.npos ? 0 : last_break + 1;
    return {std::move(prefix), std::move(suffix), std::u32string(line_tail), stable, structure};
}

std::optional<std::string_view> typed_since(Context const& earlier, Context const& current) {
    if (earlier.suffix != current.suffix || earlier.line_tail != current.line_tail
        || earlier.structure != current.structure
        || earlier.references != current.references || !current.prefix.starts_with(earlier.prefix)) return {};
    return std::string_view(current.prefix).substr(earlier.prefix.size());
}

Cache::Cache(std::size_t max_bytes, std::size_t max_entries)
    : max_bytes_(max_bytes), max_entries_(max_entries) {}

std::optional<Edit> Cache::get(Context const& context) {
    auto exact = std::ranges::find(entries_, context, &Entry::context);
    if (exact != entries_.end()) {
        entries_.splice(entries_.begin(), entries_, exact);
        return entries_.front().proposal;
    }
    for (auto it = entries_.begin(); it != entries_.end(); ++it) {
        auto typed = typed_since(it->context, context);
        if (!typed || typed->empty()) continue;
        const auto& proposal = it->proposal;
        const auto accepted = scalar_count(*typed);
        if (accepted >= proposal.after.size() || encode(std::u32string_view(proposal.after).substr(0, accepted)) != *typed) continue;
        if (!prefix_edit(proposal, accepted).before.empty()) continue;
        Edit remaining{proposal.before, proposal.after.substr(accepted)};
        entries_.splice(entries_.begin(), entries_, it);
        return remaining;
    }
    return {};
}

void Cache::put(Context context, Edit proposal) {
    auto it = std::ranges::find(entries_, context, &Entry::context);
    if (it != entries_.end()) {
        bytes_ -= it->bytes;
        entries_.erase(it);
    }
    const auto size = weight(context, proposal);
    if (size > max_bytes_ || max_entries_ == 0) return;
    while (!entries_.empty() && (bytes_ + size > max_bytes_ || entries_.size() >= max_entries_)) {
        bytes_ -= entries_.back().bytes;
        entries_.pop_back();
    }
    entries_.push_front({std::move(context), std::move(proposal), size});
    bytes_ += size;
}

void Cache::clear() {
    entries_.clear();
    bytes_ = 0;
}
}
