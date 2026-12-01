export module folia.core.paragraph_breaks;
import std;

export namespace folia {

enum class ParagraphLayout { Standard, Optimal };

struct ParagraphMeasure {
    double width = 0;
    double stretch = 0;
    double shrink = 0;
};

// Prefix measurements on either side of the whitespace discarded at a
// chosen break. Offset is in the measurer's coordinate system.
struct ParagraphBreakpoint {
    std::uint32_t offset = 0;
    ParagraphMeasure before;
    ParagraphMeasure after;
    double penalty = 0;
    bool flagged = false;
};

struct ParagraphLine {
    std::uint32_t end = 0;
    double adjustment = 0;
};

// One interval between mandatory breaks. Include its start and end in the
// candidates. Widths minus permitted shrink must be nondecreasing. A missing
// solution lets the caller use its native emergency breaks within long words.
std::optional<std::vector<ParagraphLine>> optimal_paragraph_lines(
    std::span<const ParagraphBreakpoint> candidates, double width, std::stop_token stop = {});

}

namespace folia {
namespace {

struct LineCost {
    double badness = 0;
    double adjustment = 0;
    unsigned fitness = 1;
};

LineCost MeasureLine(ParagraphMeasure start, ParagraphMeasure end, double width, bool last) {
    auto remaining = width - (end.width - start.width);
    if (last && remaining >= 0) return {};
    auto stretch = end.stretch - start.stretch;
    auto shrink = end.shrink - start.shrink;
    auto ratio = remaining < 0 ? remaining / (std::max)(shrink, 0.001)
        : remaining <= stretch ? remaining / (std::max)(stretch, 0.001)
        : (remaining - stretch) / (std::max)(stretch, width * 0.12) + (stretch > 0 ? 1 : 0);
    auto magnitude = std::abs(ratio);
    auto fitness = ratio < -0.5 ? 0u : ratio <= 0.5 ? 1u : ratio <= 1.0 ? 2u : 3u;
    return {100 * magnitude * magnitude * magnitude,
        std::clamp(ratio, -1.0, 1.0), fitness};
}

struct BreakState {
    double demerits = (std::numeric_limits<double>::infinity)();
    std::size_t preceding = 0;
    unsigned precedingFitness = 1;
    double adjustment = 0;
};

}

std::optional<std::vector<ParagraphLine>> optimal_paragraph_lines(
    std::span<const ParagraphBreakpoint> candidates, double width, std::stop_token stop)
{
    if (candidates.size() < 2 || width <= 0 || stop.stop_requested()) return std::nullopt;
    auto last = candidates.size() - 1;
    if (candidates.back().before.width - candidates.front().after.width <= width)
        return std::vector<ParagraphLine>{{candidates.back().offset, 0}};

    std::vector<std::array<BreakState, 4>> states(candidates.size());
    states.front()[1].demerits = 0;
    for (std::size_t end = 1; end <= last; ++end)
    {
        if (stop.stop_requested()) return std::nullopt;
        auto const& right = candidates[end];
        for (auto begin = end; begin > 0;)
        {
            auto const& left = candidates[--begin];
            auto tightest = right.before.width - left.after.width
                - (right.before.shrink - left.after.shrink);
            // Once the line is too wide, preceding starts cannot fit either.
            if (tightest > width + 0.01) break;
            if (right.before.width <= left.after.width) continue;
            auto cost = MeasureLine(left.after, right.before, width, end == last);
            auto line = 10.0 + cost.badness;
            auto penalty = right.penalty * std::abs(right.penalty);
            auto demerits = (std::max)(1.0, line * line + penalty)
                + (left.flagged && right.flagged ? 100.0 : 0.0);
            auto& best = states[end][cost.fitness];
            for (unsigned fitness = 0; fitness < states[begin].size(); ++fitness)
            {
                auto difference = std::abs(static_cast<int>(fitness) - static_cast<int>(cost.fitness));
                auto acrossLines = begin > 0 && end != last && difference > 1 ? 100.0 : 0.0;
                auto sum = states[begin][fitness].demerits + demerits + acrossLines;
                if (sum < best.demerits) best = {sum, begin, fitness, cost.adjustment};
            }
        }
    }
    auto fitness = static_cast<unsigned>(std::ranges::min_element(states.back(), {}, &BreakState::demerits)
        - states.back().begin());
    if (!std::isfinite(states.back()[fitness].demerits)) return std::nullopt;
    std::vector<ParagraphLine> lines;
    for (auto end = last; end > 0;)
    {
        auto const& state = states[end][fitness];
        lines.push_back({candidates[end].offset, state.adjustment});
        end = state.preceding;
        fitness = state.precedingFitness;
    }
    std::ranges::reverse(lines);
    return lines;
}

}
