module;
#include <dwrite.h>

export module folia.platform.editor_paragraph_layout;
import std;
import folia.core.paragraph_breaks;
import folia.platform.editor_text_paint;

export namespace folia::platform::editor {

struct ParagraphSpacing {
    std::uint32_t start;
    std::uint32_t length;
    float leading = 0;
    float trailing = 0;
};

enum class ParagraphSpanKind { Formula, Verbatim };

struct ParagraphSpan {
    std::uint32_t start;
    std::uint32_t end;
    ParagraphSpanKind kind;
};

struct OptimalParagraphPlan {
    std::vector<std::uint32_t> breaks;
    std::vector<ParagraphSpacing> spacing;
};

// Use actual shaped advances and DirectWrite's break opportunities. Formula
// and verbatim ranges are ordered by their UTF-16 display start.
class ParagraphMeasurer {
public:
    ParagraphMeasurer(IDWriteTextLayout& layout, std::wstring_view text);
    std::optional<OptimalParagraphPlan> Plan(std::uint32_t begin, std::uint32_t end,
        float width, bool justify, std::span<const ParagraphSpan> spans, std::stop_token stop) const;

private:
    struct Cluster {
        std::uint32_t start;
        DWRITE_CLUSTER_METRICS metrics;
        char32_t scalar;
        GlyphSideSpace sides;
    };
    std::wstring_view text_;
    std::vector<Cluster> clusters_;
    float em_ = 0;
};

}

namespace folia::platform::editor {
namespace {

enum class Glyph { Other, Cjk, Western, Space, Open, Close, Formula, Verbatim };

char32_t ScalarAt(std::wstring_view text, std::uint32_t at)
{
    auto first = static_cast<char32_t>(text[at]);
    if (first >= 0xd800 && first <= 0xdbff && at + 1 < text.size())
    {
        auto second = static_cast<char32_t>(text[at + 1]);
        if (second >= 0xdc00 && second <= 0xdfff)
            return 0x10000 + ((first - 0xd800) << 10) + second - 0xdc00;
    }
    return first;
}

bool WideOpen(char32_t c)
{
    return std::u32string_view(U"（［｛〈《「『【〔〖〘〚‘“").contains(c);
}

bool WideClose(char32_t c)
{
    return std::u32string_view(U"，、。：；？！）］｝〉》」』】〕〗〙〛’”").contains(c);
}

Glyph Classify(char32_t c, bool whitespace)
{
    if (whitespace && (c == U' ' || c == U'\u3000')) return Glyph::Space;
    if (WideOpen(c) || std::u32string_view(U"([{").contains(c)) return Glyph::Open;
    if (WideClose(c) || std::u32string_view(U")]},.!?:;%").contains(c)) return Glyph::Close;
    if ((c >= 0x2e80 && c <= 0x2fdf) || (c >= 0x3040 && c <= 0x30ff)
        || (c >= 0x31f0 && c <= 0x31ff) || (c >= 0x3400 && c <= 0x9fff)
        || (c >= 0xac00 && c <= 0xd7a3) || (c >= 0xf900 && c <= 0xfaff)
        || (c >= 0x20000 && c <= 0x323af)) return Glyph::Cjk;
    if ((c >= U'0' && c <= U'9') || (c >= U'A' && c <= U'Z')
        || (c >= U'a' && c <= U'z') || (c >= 0xc0 && c <= 0x24f && c != 0xd7 && c != 0xf7)
        || (c >= 0x370 && c <= 0x3ff)) return Glyph::Western;
    return Glyph::Other;
}

struct Atom {
    std::uint32_t start, end;
    float width;
    char32_t scalar;
    Glyph glyph;
    GlyphSideSpace sides;
    bool breakAfter;
    // A wide formula has native optional cuts between its fragments. Those
    // cuts retain their math spacing and are distinct from outer text gaps.
    ParagraphSpan const* formula = nullptr;
};

struct Gap {
    float added = 0;
    float stretch = 0;
    float shrink = 0;
    bool onNext = false;
};

Gap GapAfter(Atom const& left, Atom const& right, float em)
{
    if (left.glyph == Glyph::Space)
        return {0, left.width * .85f, left.width * .36f};
    if (right.glyph == Glyph::Space || (left.formula && left.formula == right.formula)) return {};
    if (left.glyph == Glyph::Verbatim || right.glyph == Glyph::Verbatim) return {};
    auto mixed = [](Glyph a, Glyph b) {
        return a == Glyph::Cjk && (b == Glyph::Western || b == Glyph::Formula);
    };
    if (mixed(left.glyph, right.glyph) || mixed(right.glyph, left.glyph))
        return {.125f * em, .18f * em, .075f * em, left.glyph == Glyph::Formula};
    if (left.glyph == Glyph::Cjk && right.glyph == Glyph::Cjk) return {0, .16f * em, 0};
    if (left.glyph == Glyph::Close && left.sides.trailing > 0)
        return {0, right.glyph != Glyph::Close ? .08f * em : 0.f, left.sides.trailing * .65f};
    if (right.glyph == Glyph::Open && right.sides.leading > 0)
        return {0, 0, right.sides.leading * .65f, true};
    return {};
}

float OpticalInset(Atom const& atom, bool leading, float em)
{
    if (atom.glyph != (leading ? Glyph::Open : Glyph::Close)) return 0;
    auto space = leading ? atom.sides.leading : atom.sides.trailing;
    // Keep a small normal side bearing. Only surrounding type is moved.
    return std::clamp(space - .04f * em, 0.f, .45f * em);
}

struct Boundary {
    std::size_t next;
    std::size_t lastInk;
    float leadingInset;
    float trailingInset;
};

}

ParagraphMeasurer::ParagraphMeasurer(IDWriteTextLayout& layout, std::wstring_view text)
    : text_(text), em_(layout.GetFontSize())
{
    UINT32 count = 0;
    layout.GetClusterMetrics(nullptr, 0, &count);
    if (!count) return;
    std::vector<DWRITE_CLUSTER_METRICS> metrics(count);
    if (FAILED(layout.GetClusterMetrics(metrics.data(), count, &count))) return;
    clusters_.reserve(count);
    std::vector<UINT32> punctuation;
    UINT32 start = 0;
    for (auto const& cluster : std::span(metrics).first(count))
    {
        auto c = ScalarAt(text, start);
        clusters_.push_back({start, cluster, c, {}});
        if (WideOpen(c) || WideClose(c)) punctuation.push_back(start);
        start += cluster.length;
    }
    if (!punctuation.empty())
    {
        auto sides = MeasureGlyphSideSpace(layout, punctuation);
        auto cluster = clusters_.begin();
        for (std::size_t i = 0; i < punctuation.size(); ++i)
        {
            cluster = std::ranges::lower_bound(cluster, clusters_.end(), punctuation[i], {}, &Cluster::start);
            cluster->sides = sides[i];
        }
    }
}

std::optional<OptimalParagraphPlan> ParagraphMeasurer::Plan(
    std::uint32_t begin, std::uint32_t end, float width, bool justify,
    std::span<const ParagraphSpan> spans, std::stop_token stop) const
{
    if (stop.stop_requested() || begin >= end || end > text_.size() || clusters_.empty() || width <= 0) return {};
    auto first = std::ranges::lower_bound(clusters_, begin, {}, &Cluster::start);
    auto last = std::ranges::lower_bound(clusters_, end, {}, &Cluster::start);
    if (first == last || first->start != begin
        || (last - 1)->start + (last - 1)->metrics.length != end) return {};

    std::vector<Atom> atoms;
    atoms.reserve(static_cast<std::size_t>(last - first));
    auto span = spans.begin();
    for (auto at = first; at != last; ++at)
    {
        if (stop.stop_requested()) return {};
        auto const& cluster = at->metrics;
        if (cluster.isNewline || cluster.isSoftHyphen || at->scalar == U'\t') return {};
        while (span != spans.end() && span->end <= at->start) ++span;
        auto covered = span != spans.end() && span->start <= at->start;
        auto atom = Atom{at->start, at->start + cluster.length, cluster.width, at->scalar,
            Classify(at->scalar, cluster.isWhitespace), at->sides, cluster.canWrapLineAfter != 0};
        if (covered && span->kind == ParagraphSpanKind::Verbatim)
        {
            atom.glyph = Glyph::Verbatim;
            atom.sides = {};
        }
        else if (covered)
        {
            atom.glyph = Glyph::Formula;
            atom.sides = {};
            atom.formula = &*span;
            if (at->start == span->start)
            {
                auto through = at;
                float advance = 0;
                for (; through != last && through->start < span->end; ++through)
                    advance += through->metrics.width;
                // Only formulas wider than the measure expose their existing
                // break opportunities. Their SVGs and baselines stay intact.
                if (advance <= width && through != at)
                {
                    at = std::prev(through);
                    atom.width = advance;
                    atom.end = at->start + at->metrics.length;
                    atom.breakAfter = at->metrics.canWrapLineAfter != 0;
                }
            }
        }
        atoms.push_back(atom);
    }

    // U+2019 also serves as an apostrophe inside Western words.
    for (std::size_t i = 1; i + 1 < atoms.size(); ++i)
        if (atoms[i].scalar == U'\u2019' && atoms[i - 1].glyph == Glyph::Western
            && atoms[i + 1].glyph == Glyph::Western)
            atoms[i].glyph = Glyph::Other;

    std::vector<ParagraphBreakpoint> candidates;
    std::vector<Boundary> boundaries;
    std::vector<Gap> gaps(atoms.size());
    candidates.reserve(atoms.size() + 1);
    boundaries.reserve(atoms.size() + 1);
    auto leading = OpticalInset(atoms.front(), true, em_);
    candidates.push_back({begin, {}, {leading}});
    boundaries.push_back({0, 0, leading, 0});
    ParagraphMeasure prefix, beforeTrailing;
    bool trailing = false;
    std::size_t lastInk = 0;
    for (std::size_t i = 0; i < atoms.size(); ++i)
    {
        if (stop.stop_requested()) return {};
        auto const& atom = atoms[i];
        bool literalSpace = atom.glyph == Glyph::Space;
        if (literalSpace && !trailing) beforeTrailing = prefix;
        if (!literalSpace) lastInk = i;
        trailing = literalSpace;
        prefix.width += atom.width;
        auto before = trailing ? beforeTrailing : prefix;
        bool final = i + 1 == atoms.size();
        if (!final)
        {
            auto gap = GapAfter(atom, atoms[i + 1], em_);
            if (!justify) gap.shrink = 0;
            prefix.width += gap.added;
            prefix.stretch += gap.stretch;
            prefix.shrink += gap.shrink;
            gaps[i] = gap;
        }
        auto const& ink = atoms[lastInk];
        if (!final)
        {
            auto const& next = atoms[i + 1];
            auto formulaEdge = atom.formula != next.formula && (atom.formula || next.formula);
            auto repeated = ink.scalar == next.scalar && (ink.scalar == U'…' || ink.scalar == U'—');
            if ((!atom.breakAfter && !formulaEdge) || next.glyph == Glyph::Space || next.glyph == Glyph::Close
                || ink.glyph == Glyph::Open || repeated) continue;
        }
        auto tail = OpticalInset(ink, false, em_);
        auto lead = final ? 0.f : OpticalInset(atoms[i + 1], true, em_);
        before.width -= tail;
        auto after = prefix;
        after.width += lead;
        auto hyphen = !final && (ink.scalar == U'-' || ink.scalar == U'\u2010');
        auto inFormula = !final && atom.formula && atom.formula == atoms[i + 1].formula;
        candidates.push_back({atom.end, before, after, inFormula ? 85.0 : hyphen ? 25.0 : 0.0, hyphen});
        boundaries.push_back({i + 1, lastInk, lead, tail});
    }

    auto lines = optimal_paragraph_lines(candidates, width - .03, stop);
    if (!lines) return {};
    OptimalParagraphPlan result;
    auto spacing = [&](Atom const& atom, float leading, float trailing) {
        if (std::abs(leading) > .001f || std::abs(trailing) > .001f)
            result.spacing.push_back({atom.start, atom.end - atom.start, leading, trailing});
    };
    auto left = boundaries.begin();
    for (auto const& line : *lines)
    {
        auto candidate = std::ranges::lower_bound(candidates, line.end, {}, &ParagraphBreakpoint::offset);
        auto right = boundaries.begin() + (candidate - candidates.begin());
        if (line.end != end) result.breaks.push_back(line.end);
        spacing(atoms[left->next], -left->leadingInset, 0);
        for (auto i = left->next; i < right->lastInk; ++i)
        {
            auto gap = gaps[i];
            auto ratio = justify ? static_cast<float>(line.adjustment) : 0.f;
            auto amount = gap.added + ratio * (ratio < 0 ? gap.shrink : gap.stretch);
            if (gap.onNext) spacing(atoms[i + 1], amount, 0);
            else spacing(atoms[i], 0, amount);
        }
        spacing(atoms[right->lastInk], 0, -right->trailingInset);
        left = right;
    }
    return result;
}

}
