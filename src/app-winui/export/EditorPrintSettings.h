#pragma once

#include <string>

import folia.app.text_layout_options;
import folia.core.paragraph_breaks;

namespace winrt::Folia
{
    enum class PrintPaper { A4, Letter, A5 };
    enum class PrintPageNumbers { None, Left, Center, Right };

    struct EditorPrintSettings
    {
        PrintPaper paper = PrintPaper::A4;
        bool landscape = false;
        int marginMm = 18;
        TextLayoutOptions text;
        folia::ParagraphLayout paragraphs = folia::ParagraphLayout::Standard;
        PrintPageNumbers pageNumbers = PrintPageNumbers::None;
        int firstNumber = 1;
        bool cover = false;
        std::wstring title;
        std::wstring subtitle;
        std::wstring author;

        bool operator==(EditorPrintSettings const&) const = default;
    };

    struct PrintPaperSize { float width, height; };

    inline constexpr float printDipPerMillimeter = 96.0f / 25.4f;

    inline PrintPaperSize PrintPaperDips(EditorPrintSettings const& settings)
    {
        PrintPaperSize size{210 * printDipPerMillimeter, 297 * printDipPerMillimeter};
        if (settings.paper == PrintPaper::Letter) size = {8.5f * 96.0f, 11.0f * 96.0f};
        if (settings.paper == PrintPaper::A5) size = {148 * printDipPerMillimeter, 210 * printDipPerMillimeter};
        if (settings.landscape) return {size.height, size.width};
        return size;
    }
}
