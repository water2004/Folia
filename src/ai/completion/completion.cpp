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

std::string capture_before(std::span<std::u32string_view const> preceding,
    std::size_t remaining, std::string_view separator) {
    std::vector<std::string> fragments;
    for (auto it = preceding.rbegin(); it != preceding.rend() && remaining > separator.size(); ++it) {
        auto part = encode(tail(*it, remaining - separator.size()));
        remaining -= part.size() + separator.size();
        fragments.push_back(std::move(part));
    }
    std::string result;
    for (auto it = fragments.rbegin(); it != fragments.rend(); ++it) {
        result += *it;
        result += separator;
    }
    return result;
}

std::string capture_after(std::u32string_view local, std::span<std::u32string_view const> following,
    std::size_t budget, std::string_view separator) {
    const auto captured = head(local, budget);
    auto result = encode(captured);
    if (captured.size() != local.size()) return result;
    bool needs_separator = !local.empty();
    for (auto block : following) {
        const auto gap = needs_separator ? separator : std::string_view{};
        if (budget - result.size() <= gap.size()) break;
        result += gap;
        result += encode(head(block, budget - result.size()));
        needs_separator = true;
    }
    return result;
}

std::u32string_view trim_horizontal(std::u32string_view value) {
    const auto first = value.find_first_not_of(U" \t");
    if (first == value.npos) return {};
    return value.substr(first, value.find_last_not_of(U" \t") - first + 1);
}

std::string expand_instructions(std::string_view text, std::string_view policy, std::string_view characters) {
    std::string result;
    while (!text.empty()) {
        auto begin = text.find("${");
        if (begin == text.npos) {
            result += text;
            break;
        }
        result += text.substr(0, begin);
        text.remove_prefix(begin + 2);
        auto close = text.find('}');
        if (close == text.npos) throw std::invalid_argument("Unclosed completion prompt parameter.");
        auto name = text.substr(0, close);
        if (name == "policy") result += policy;
        else if (name == "max_characters") result += characters;
        else throw std::invalid_argument("Unknown completion prompt parameter.");
        text.remove_prefix(close + 1);
    }
    return result;
}

std::string reference_text(Reference const& reference) {
    std::string text = reference.label;
    text += '\n';
    text += reference.source;
    text += "\n\n";
    return text;
}

std::string pack_references(Context const& context, std::size_t room) {
    static constexpr std::string_view label = "Reference material (separate from the document):\n";
    if (room <= label.size()) return {};
    room -= label.size();
    // Choose by priority and keep a deterministic presentation order. A
    // reference is a complete Markdown excerpt or edit, including its label.
    std::vector<Reference const*> ranked;
    for (auto const& reference : context.references)
        if (!reference.source.empty()) ranked.push_back(&reference);
    std::ranges::stable_sort(ranked, std::ranges::greater{}, [](auto const* item) { return item->kind; });
    std::vector<std::string> kept;
    for (auto const* reference : ranked) {
        const auto size = reference->label.size() + reference->source.size() + 3;
        if (size > room) continue;
        room -= size;
        kept.push_back(reference_text(*reference));
    }
    if (kept.empty()) return {};
    std::string output{label};
    for (auto it = kept.rbegin(); it != kept.rend(); ++it) output += *it;
    return output;
}

std::size_t weight(Context const& context, Edit const& edit) {
    std::size_t bytes = context.prefix.size() + context.suffix.size()
        + sizeof(char32_t) * (context.line_tail.size() + context.structure.closing.size()
            + edit.before.size() + edit.after.size());
    for (auto const& reference : context.references) bytes += reference.label.size() + reference.source.size();
    return bytes;
}

std::size_t scalar_count(std::string_view utf8) {
    return std::ranges::count_if(utf8, [](unsigned char byte) { return (byte & 0xc0) != 0x80; });
}
}

Budget make_budget(std::size_t context_bytes, std::uint32_t output_tokens) {
    if (context_bytes < 1000 || context_bytes > max_context_bytes || output_tokens < 16 || output_tokens > max_output_tokens)
        throw std::invalid_argument("Completion budget is out of range.");
    return {context_bytes, output_tokens};
}

Context capture(std::u32string_view source, std::size_t caret, std::span<std::u32string_view const> preceding,
    Budget budget, std::span<std::u32string_view const> following, std::string_view separator, Structure structure) {
    const auto limit = std::min(budget.context_bytes, max_context_bytes);
    caret = std::min(caret, source.size());
    auto after = source.substr(caret);
    const auto local_tail = after.substr(0, max_line_tail + 1);
    const auto line_break = local_tail.find_first_of(U"\r\n");
    const bool complete = line_break != local_tail.npos || after.size() <= max_line_tail;
    const auto right = line_break == local_tail.npos ? local_tail : local_tail.substr(0, line_break);
    std::u32string_view next_lines;
    if (line_break != local_tail.npos) {
        auto next = line_break + 1;
        if (after[line_break] == U'\r' && next < after.size() && after[next] == U'\n') ++next;
        next_lines = after.substr(next);
    }

    const auto after_budget = limit * 15 / 100;
    auto suffix = capture_after(next_lines, following, after_budget, separator);
    const auto before_budget = limit - suffix.size();
    auto active = tail(source.substr(0, caret), before_budget);
    auto start = caret - active.size();
    if (start) {
        // Keep the shared prefix stable during nearby edits of long rows.
        start += std::min((256 - start % 256) % 256, caret - start);
        active = source.substr(start, caret - start);
    }
    const auto encoded = encode(active);
    auto prefix = capture_before(preceding, before_budget - encoded.size(), separator);
    const auto last_break = active.find_last_of(U"\r\n");
    const auto last_line = last_break == active.npos ? 0 : last_break + 1;
    const auto stable = prefix.size() + encode(active.substr(0, last_line)).size();
    prefix += encoded;
    if (prefix.size() + suffix.size() < limit && suffix.size() == after_budget)
        suffix = capture_after(next_lines, following, limit - prefix.size(), separator);
    return {std::move(prefix), std::move(suffix), std::u32string(right), stable, complete, std::move(structure)};
}

bool eligible(Context const& context) {
    if (!context.tail_complete || (context.prefix.empty() && context.suffix.empty())) return false;
    auto right = trim_horizontal(context.line_tail);
    static constexpr std::u32string_view closing = U")>}]\"\x60";
    static constexpr std::u32string_view punctuation = U":{;,";
    static constexpr std::u32string_view markdown_closing = U"*_~";
    while (!right.empty()) {
        if (closing.contains(right.front()) || markdown_closing.contains(right.front())) right.remove_prefix(1);
        else if (context.structure.block == Block::Math && (right.starts_with(U"\\]") || right.starts_with(U"\\)") || right.starts_with(U"{}"))) right.remove_prefix(2);
        else if (context.structure.block == Block::Math && std::u32string_view(U"$;:,").contains(right.front())) right.remove_prefix(1);
        else if (context.structure.block == Block::Cell && right.front() == U'|') right.remove_prefix(1);
        else break;
    }
    right = trim_horizontal(right);
    return right.empty() || (right.size() == 1 && punctuation.contains(right.front()));
}

std::optional<std::string_view> typed_since(Context const& earlier, Context const& current) {
    if (earlier.suffix != current.suffix || earlier.line_tail != current.line_tail
        || earlier.tail_complete != current.tail_complete || earlier.structure != current.structure
        || earlier.references != current.references || !current.prefix.starts_with(earlier.prefix)) return {};
    return std::string_view(current.prefix).substr(earlier.prefix.size());
}

std::optional<std::string> validate_prompt_settings(PromptSettings const& settings) {
    if (settings.instructions.empty() || settings.instructions.size() > 16384
        || settings.document_prefix.empty() || settings.document_prefix.size() > 1024
        || settings.suffix_label.empty() || settings.suffix_label.size() > 1024)
        return "Completion prompt settings are empty or exceed their size limit.";
    for (auto const& policy : settings.policies)
        if (policy.empty() || policy.size() > 1024) return "Completion prompt policies are empty or exceed their size limit.";
    if (settings.examples.size() > 4) return "Completion prompt has too many examples.";
    std::size_t example_bytes = 0;
    for (auto const& example : settings.examples)
        example_bytes += example.prefix.size() + example.suffix.size() + example.response.size();
    if (example_bytes > 4096) return "Completion prompt examples exceed their size limit.";
    try { (void)expand_instructions(settings.instructions, "", "512"); }
    catch (std::invalid_argument const& error) { return error.what(); }
    return {};
}

Prompt make_prompt(Context const& context, PromptSettings const& settings, Budget budget, Eagerness eagerness) {
    if (auto error = validate_prompt_settings(settings)) throw std::invalid_argument(*error);
    const auto level = static_cast<std::size_t>(eagerness);
    if (level >= settings.policies.size()) throw std::invalid_argument("Invalid completion eagerness.");
    const auto multiline = request_multiline(context);
    auto instructions = expand_instructions(settings.instructions, settings.policies[level],
        std::to_string(std::min(budget.proposal_characters, std::size_t{512})));
    auto const& structure = context.structure;
    if (structure.block == Block::Math) {
        instructions += structure.inline_only
            ? "\nThe cursor is inside an inline formula. Return only the LaTeX continuation on this line."
            : "\nThe cursor is inside a display formula. Return only the LaTeX continuation of its body.";
        if (!structure.inline_only && !multiline) instructions += " Stay on the current source line.";
        instructions += " Use surrounding prose for notation only. Put any formula annotations in TeX text commands."
            " Leave the opening delimiter in place. Stop at the end of this formula.";
        if (structure.closing_present) {
            instructions += " The closing delimiter is already in the document. Stop before it.";
        } else if (!structure.closing.empty()) {
            instructions += structure.inline_only ? " When needed, close the expression with "
                : " When needed, close the display on a separate line with ";
            instructions += encode(structure.closing) + ".";
        }
    } else {
        instructions += multiline
            ? "\nFor this request, continue the nearest Markdown unit. It may span multiple source lines."
            : "\nFor this request, continue the current source line only.";
    }
    if (context.at_opening_line_end())
        instructions += "\nStart the fenced block body on a new source line.";
    const auto stable = std::min(context.stable_prefix_bytes, context.prefix.size());
    const auto limit = std::min(budget.context_bytes, max_context_bytes);
    const auto occupied = std::min(limit, context.prefix.size() + context.suffix.size());
    const auto free = limit - occupied;
    auto references = pack_references(context, free + std::min(stable, limit / 5));
    std::size_t start = 0;
    if (references.size() > free) {
        const auto breakAt = context.prefix.find('\n', references.size() - free - 1);
        start = breakAt == context.prefix.npos ? stable : std::min(stable, breakAt + 1);
    }
    auto active = std::string_view(context.prefix).substr(stable);
    const auto final_text = active.find_last_not_of(" \t");
    active = active.substr(0, final_text == active.npos ? 0 : final_text + 1);
    Prompt result{
        std::move(instructions),
        std::move(references) + settings.document_prefix + context.prefix.substr(start, stable - start),
        std::string(active) + settings.suffix_label + context.suffix,
        std::clamp(budget.output_tokens, std::uint32_t{16}, max_output_tokens), multiline };
    for (auto const& example : settings.examples)
        result.examples.emplace_back(settings.document_prefix + example.prefix + settings.suffix_label + example.suffix,
            example.response);
    return result;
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
