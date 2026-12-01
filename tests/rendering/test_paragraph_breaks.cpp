#include "support/folia_test.hpp"
import folia.core.paragraph_breaks;

namespace {
using namespace boost::ut;

suite paragraph_breaks = [] {
    "optimal paragraph layout balances preceding lines globally"_test = [] {
        // A first-fit line would consume the first three short words and leave
        // a single short word on the next line, before the final long word.
        std::vector<folia::ParagraphBreakpoint> breaks{
            {0},
            {1, {2, 0, 0}, {3, .5, .25}},
            {2, {5, .5, .25}, {6, 1, .5}},
            {3, {8, 1, .5}, {9, 1.5, .75}},
            {4, {11, 1.5, .75}, {12, 2, 1}},
            {5, {20, 2, 1}, {20, 2, 1}},
        };
        auto result = folia::optimal_paragraph_lines(breaks, 10);
        if (!expect(result.has_value()) || !expect(result->size() == 3_u)) return;
        expect((*result)[0].end == 2_u);
        expect((*result)[1].end == 4_u);
        expect((*result)[2].end == 5_u);
        expect((*result)[2].adjustment == 0.0_d);
    };

    "optimal paragraph layout subtracts discarded glue and honors shrink"_test = [] {
        std::vector<folia::ParagraphBreakpoint> breaks{{0}, {9, {10.2, 1, .4}, {12, 2, .6}},
            {20, {20, 2, .6}, {20, 2, .6}}};
        auto result = folia::optimal_paragraph_lines(breaks, 10);
        if (!expect(result.has_value()) || !expect(result->size() == 2_u)) return;
        expect((*result)[0].end == 9_u);
        expect((*result)[0].adjustment < 0.0_d);
        expect((*result)[0].adjustment > -1.0_d);
    };

    "optimal paragraph layout reports impossible or cancelled measurements"_test = [] {
        std::vector<folia::ParagraphBreakpoint> breaks{{0}, {14, {90}, {90}}};
        expect(!folia::optimal_paragraph_lines(breaks, 40).has_value());
        std::stop_source stop;
        stop.request_stop();
        expect(!folia::optimal_paragraph_lines(breaks, 180, stop.get_token()).has_value());
    };
};
}
