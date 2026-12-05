#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <d2d1.h>
#include <dwrite.h>

import folia.core.theme;
import folia.core.render_model;
import folia.app.text_layout_options;

namespace winrt::Folia
{
    struct EditorFontStyle
    {
        std::wstring family;
        float size = 0.0f;
        float lineHeight = 0.0f;
        DWRITE_FONT_WEIGHT weight = DWRITE_FONT_WEIGHT_NORMAL;
        DWRITE_FONT_STYLE style = DWRITE_FONT_STYLE_NORMAL;
    };

    struct EditorBlockVerticalSpacing
    {
        float marginTop, marginBottom;
        float paddingTop, paddingBottom;
    };

    struct EditorStyleSheet
    {
        EditorFontStyle const* HeadingFont(std::uint8_t level) const;
        float HeadingSize(std::uint8_t level) const;
        EditorBlockVerticalSpacing BlockSpacing(folia::RenderBlock const&) const;

        // Fixed SVG tile and external clearance, relative to the body size.
        struct MarkerStyle
        {
            float sizeEm = 1.05f;
            float gapEm = 0.30f;
        } marker;
        std::shared_ptr<const folia::SyntaxMarkerTheme> markerAssets;
        D2D1_COLOR_F markerColor{};
        EditorFontStyle body;
        EditorFontStyle heading1;
        EditorFontStyle heading2;
        EditorFontStyle heading3;
        EditorFontStyle code;
        D2D1_COLOR_F canvasColor{};
        D2D1_COLOR_F textColor{};
        D2D1_COLOR_F mutedColor{};
        D2D1_COLOR_F lineNumberColor{};
        D2D1_COLOR_F lineNumberBackgroundColor{};
        D2D1_COLOR_F accentColor{};
        D2D1_COLOR_F codeTextColor{};
        D2D1_COLOR_F inlineCodeTextColor{}, inlineCodeBackgroundColor{};
        D2D1_COLOR_F highlightBackgroundColor{}, highlightUnderlineColor{};
        float highlightUnderlineWidth = 0.0f;
        D2D1_COLOR_F panelColor{};
        D2D1_COLOR_F tableBorderColor{}, tableHeaderColor{};
        std::array<D2D1_COLOR_F, 7> tablePalette{};
        D2D1_COLOR_F previewBackgroundColor{}, previewBorderColor{};
        folia::ThemeMathPreview mathPreview;
        folia::ThemeEditor editor;
        D2D1_COLOR_F nestedQuoteColor{};
        D2D1_COLOR_F calloutNoteBackgroundColor{};
        D2D1_COLOR_F calloutNoteBorderColor{};
        D2D1_COLOR_F calloutTipBackgroundColor{};
        D2D1_COLOR_F calloutTipBorderColor{};
        D2D1_COLOR_F calloutWarningBackgroundColor{};
        D2D1_COLOR_F calloutWarningBorderColor{};
        D2D1_COLOR_F selectionColor{};
        D2D1_COLOR_F caretColor{};
        std::array<D2D1_COLOR_F, 11> syntaxColors{};
        float horizontalPadding = 48.0f;
        float verticalPadding = 40.0f;
        float marginScale = 1.0f;
        float fontScale = 1.0f;
        float lineGapScale = 1.0f;
        float paragraphSpacingScale = 1.0f;
        float mathSpacingScale = 1.0f;
        float blockGap = 6.0f;
    };

    EditorStyleSheet CreateEditorStyleSheet(folia::ThemeProfile const& theme, TextLayoutOptions const& options = {});
}
