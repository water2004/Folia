module folia.ai.completion;
import std;

namespace folia::completion {
namespace {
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

std::string frame_suffix(std::string_view suffix, std::size_t editable_characters) {
    const auto line = suffix.substr(0, suffix.find_first_of("\r\n"));
    std::size_t end = 0;
    for (; end < line.size(); ++end) {
        if ((static_cast<unsigned char>(line[end]) & 0xc0) == 0x80) continue;
        if (editable_characters == 0) break;
        --editable_characters;
    }
    if (!end) return std::string(suffix);
    std::string result = "<editable>";
    result += line.substr(0, end);
    result += "</editable>";
    result += suffix.substr(end);
    return result;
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

Prompt make_prompt(Context const& context, PromptSettings const& settings, LineMode mode, Budget budget, Eagerness eagerness) {
    if (auto error = validate_prompt_settings(settings)) throw std::invalid_argument(*error);
    const auto level = static_cast<std::size_t>(eagerness);
    if (level >= settings.policies.size()) throw std::invalid_argument("Invalid completion eagerness.");
    auto instructions = expand_instructions(settings.instructions, settings.policies[level],
        std::to_string(budget.suggestion_limit()));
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
    Prompt result{
        std::move(instructions),
        std::move(references) + settings.document_prefix + context.prefix.substr(start, stable - start),
        context.prefix.substr(stable) + settings.suffix_label + frame_suffix(context.suffix, context.line_tail.size()) };
    result.cursor_context += mode == LineMode::Multiline ? "\n\nLine mode: multiline" : "\n\nLine mode: single line";
    for (auto const& example : settings.examples)
        result.examples.emplace_back(settings.document_prefix + example.prefix + settings.suffix_label
            + frame_suffix(example.suffix, max_proposal_characters), example.response);
    return result;
}
}
