module folia.ai.completion;
import std;

namespace folia::completion {
namespace {
struct TreeNode {
    int feature;
    double value;
    std::size_t left, right;
};

#include "multiline_model.inc"

std::size_t characters(std::string_view text) {
    return std::ranges::count_if(text, [](unsigned char c) { return (c & 0xc0) != 0x80; });
}

std::string_view first_line(std::string_view text) {
    return text.substr(0, text.find_first_of("\r\n"));
}

std::string_view last_line(std::string_view text) {
    const auto end = text.find_last_of("\r\n");
    return end == text.npos ? text : text.substr(end + 1);
}

std::string_view rstrip(std::string_view text) {
    const auto end = text.find_last_not_of(" \t\r\n");
    return text.substr(0, end == text.npos ? 0 : end + 1);
}

std::string_view lstrip(std::string_view text) {
    return text.substr(std::min(text.find_first_not_of(" \t\r\n"), text.size()));
}

double edge(std::string_view text, bool first) {
    if (text.empty()) return 0;
    const auto c = first ? text.front() : text.back();
    if (std::string_view("([{$\x60").contains(c)) return 1;
    if (std::string_view(")]}>").contains(c)) return 2;
    if (std::string_view(",;:=").contains(c)) return 3;
    if (std::string_view("-*_#|~").contains(c)) return 4;
    if (std::string_view(".!?").contains(c)) return 5;
    return 6;
}

double leading_horizontal(std::string_view text) {
    return static_cast<double>(std::min(text.find_first_not_of(" \t"), text.size()));
}

double evaluate(std::array<double, multiline_feature_count> const& features) {
    double value = 0;
    for (auto root : tree_roots) {
        auto node = root;
        while (tree_nodes[node].feature >= 0) {
            auto const& split = tree_nodes[node];
            node = features[static_cast<std::size_t>(split.feature)] <= split.value ? split.left : split.right;
        }
        value += tree_nodes[node].value;
    }
    return value;
}
}

std::array<double, multiline_feature_count> multiline_features(Context const& context) {
    const std::string_view prefix = context.prefix;
    const std::string_view suffix = context.suffix;
    const auto active = last_line(prefix);
    const auto trimmed = rstrip(prefix);
    std::array<double, multiline_feature_count> result{
        static_cast<double>(characters(prefix)),
        static_cast<double>(characters(first_line(prefix))),
        static_cast<double>(characters(active)),
        static_cast<double>(characters(lstrip(rstrip(active)))),
        static_cast<double>(characters(trimmed)),
        static_cast<double>(characters(lstrip(last_line(trimmed)))),
        static_cast<double>(prefix.ends_with('\n') || prefix.ends_with('\r')),
        static_cast<double>(characters(suffix)),
        static_cast<double>(characters(first_line(suffix))),
        static_cast<double>(characters(last_line(suffix))),
        leading_horizontal(active),
        leading_horizontal(first_line(suffix)),
        edge(trimmed, false),
        edge(lstrip(suffix), true),
        static_cast<double>(context.structure.depth),
        static_cast<double>(!context.structure.closing.empty()),
    };
    result.at(16 + static_cast<std::size_t>(context.structure.block)) = 1;
    return result;
}

bool request_multiline(Context const& context) {
    const auto block = context.structure.block;
    if (context.structure.inline_only || block == Block::Heading || block == Block::Cell) return false;
    if ((block == Block::Code || block == Block::Math)
        && (context.structure.opening_line || context.structure.empty_body)) return true;
    return evaluate(multiline_features(context)) >= multiline_threshold;
}
}
