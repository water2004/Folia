#include <dwrite.h>
#include <wrl/client.h>
#include "support/folia_test.hpp"

import folia.platform.editor_inline_layout;
import folia.platform.editor_paragraph_layout;

namespace {
using namespace boost::ut;
using namespace folia::platform::editor;
using Microsoft::WRL::ComPtr;

ComPtr<IDWriteTextLayout> Layout(std::wstring_view text, float width) {
    ComPtr<IDWriteFactory> factory;
    auto status = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
        reinterpret_cast<IUnknown**>(factory.GetAddressOf()));
    if (FAILED(status)) throw std::runtime_error("DirectWrite factory");
    ComPtr<IDWriteTextFormat> format;
    if (FAILED(factory->CreateTextFormat(L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
            DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 18, L"zh-CN", format.GetAddressOf())))
        throw std::runtime_error("DirectWrite font");
    ComPtr<IDWriteTextLayout> layout;
    if (FAILED(factory->CreateTextLayout(text.data(), static_cast<UINT32>(text.size()), format.Get(),
            width, 400, layout.GetAddressOf()))) throw std::runtime_error("DirectWrite layout");
    return layout;
}

suite paragraphLayout = [] {
    "optimal text layout adds mixed script spacing without stretching Western letters"_test = [] {
        std::wstring_view text = L"中文Folia123混排";
        auto layout = Layout(text, 280);
        ParagraphMeasurer measure(*layout.Get(), text);
        auto plan = measure.Plan(0, static_cast<UINT32>(text.size()), 280, true, {}, {});
        if (!expect(plan.has_value())) return;
        expect(plan->breaks.empty());
        expect(plan->spacing.size() == 2_u);
        expect(std::ranges::all_of(plan->spacing, [](auto const& space) {
            return space.leading == 0 && space.trailing > 1.f && space.trailing < 4.f;
        }));
    };
    "optimal text layout keeps Chinese punctuation off the wrong edge"_test = [] {
        std::wstring_view text = L"中英文排版「合适的分行」，需要留意（括号）、顿号……"
            L"还有句号与问号。正文需要足够的字数，再排一行让两个段落边缘都可以核对。";
        auto layout = Layout(text, 117);
        ParagraphMeasurer measure(*layout.Get(), text);
        auto plan = measure.Plan(0, static_cast<UINT32>(text.size()), 117, true, {}, {});
        if (!expect(plan.has_value())) return;
        expect(plan->breaks.size() > 2_u);
        for (auto place : plan->breaks)
        {
            expect(!std::wstring_view(L"，。？）、」").contains(text[place]));
            expect(!std::wstring_view(L"（「").contains(text[place - 1]));
            expect(!(text[place] == L'…' && text[place - 1] == L'…'));
        }
    };
    "optimal text layout treats the measured fragments of a fitting inline formula as a box"_test = [] {
        std::wstring_view text = L"中文数学\uFFFC\u200B\uFFFC示例，排版文字足够长。";
        constexpr float width = 108;
        auto layout = Layout(text, width);
        auto left = CreateInlinePlaceholder({42, 23, 17, FALSE});
        auto right = CreateInlinePlaceholder({47, 23, 17, FALSE}, DWRITE_BREAK_CONDITION_CAN_BREAK);
        if (FAILED(layout->SetInlineObject(left.Get(), {4, 1}))
            || FAILED(layout->SetInlineObject(right.Get(), {6, 1}))) throw std::runtime_error("Math placeholders");
        ParagraphMeasurer measure(*layout.Get(), text);
        std::array spans{ParagraphSpan{4, 7, ParagraphSpanKind::Formula}};
        auto plan = measure.Plan(0, static_cast<UINT32>(text.size()), width, true, spans, {});
        if (!expect(plan.has_value())) return;
        expect(plan->breaks.size() > 1_u);
        expect(std::ranges::none_of(plan->breaks, [](auto offset) { return offset > 4 && offset < 7; }));
    };
};
}
