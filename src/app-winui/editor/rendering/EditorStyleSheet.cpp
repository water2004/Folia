#include "pch.h"
#include "editor/rendering/EditorStyleSheet.h"
#include "theme/ThemeConfig.h"

namespace
{
    D2D1_COLOR_F ToD2D(folia::Color color)
    {
        constexpr auto scale = 1.0f / 255.0f;
        return D2D1::ColorF(color.r * scale, color.g * scale, color.b * scale, color.a * scale);
    }

    std::wstring ToWide(std::string const& text)
    {
        auto value = winrt::to_hstring(text);
        return { value.c_str(), value.size() };
    }

    winrt::Folia::EditorFontStyle ConvertFont(folia::ThemeFont const& font, float fontScale)
    {
        return {
            ToWide(font.family),
            font.size * fontScale,
            font.line_height * fontScale,
            static_cast<DWRITE_FONT_WEIGHT>(font.weight),
            font.italic ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL,
        };
    }
}

namespace winrt::Folia
{
    EditorFontStyle const* EditorStyleSheet::HeadingFont(std::uint8_t level) const
    {
        switch (level)
        {
            case 1: return &heading1;
            case 2: return &heading2;
            case 3: return &heading3;
            default: return nullptr;
        }
    }

    float EditorStyleSheet::HeadingSize(std::uint8_t level) const
    {
        if (auto const* heading = HeadingFont(level)) return heading->size;
        return level == 4 ? body.size * 1.15f : body.size;
    }

    EditorBlockVerticalSpacing EditorStyleSheet::BlockSpacing(folia::RenderBlock const& block) const
    {
        using Kind = folia::RenderBlockKind;
        const auto& style = block.block_style;
        const bool math = !block.source_mode && block.kind == Kind::Math;
        const bool paragraph = !block.source_mode && block.text_heading_level == 0
            && (block.kind == Kind::Text || block.kind == Kind::Blank);
        const auto marginScale = math ? mathSpacingScale : paragraph ? paragraphSpacingScale : 1.0f;
        const auto paddingScale = math ? mathSpacingScale : 1.0f;
        const auto gap = block.source_mode || block.fragment_continues ? 0.0f : blockGap;
        return {style.margin_top * marginScale, (style.margin_bottom + gap) * marginScale,
            style.padding_top * paddingScale, style.padding_bottom * paddingScale};
    }

    EditorStyleSheet CreateEditorStyleSheet(folia::ThemeProfile const& theme, TextLayoutOptions const& options)
    {
        EditorStyleSheet sheet;
        sheet.markerAssets = theme.syntax_markers ? theme.syntax_markers : DefaultSyntaxMarkerTheme();
        sheet.marker.sizeEm = sheet.markerAssets->size_em;
        sheet.marker.gapEm = sheet.markerAssets->gap_em;
        sheet.fontScale = options.font / 100.0f;
        sheet.lineGapScale = options.lineSpacing / 100.0f;
        sheet.paragraphSpacingScale = options.paragraphSpacing / 100.0f;
        sheet.mathSpacingScale = options.mathSpacing / 100.0f;
        auto font = [&](folia::ThemeFont const& value) {
            return ConvertFont(value, sheet.fontScale);
        };
        sheet.body = font(theme.typography.body);
        sheet.heading1 = font(theme.typography.heading1);
        sheet.heading2 = font(theme.typography.heading2);
        sheet.heading3 = font(theme.typography.heading3);
        sheet.code = font(theme.typography.code);

        auto const& colors = theme.colors;
        sheet.canvasColor = ToD2D(colors.bg);
        sheet.textColor = ToD2D(colors.fg);
        sheet.mutedColor = ToD2D(colors.muted_fg);
        sheet.markerColor = ToD2D(colors.marker_fg);
        sheet.lineNumberColor = ToD2D(colors.line_number_fg);
        sheet.lineNumberBackgroundColor = ToD2D(colors.line_number_bg);
        sheet.accentColor = ToD2D(colors.accent_fg);
        sheet.codeTextColor = ToD2D(colors.code_block_fg);
        sheet.inlineCodeTextColor = ToD2D(colors.inline_code_fg);
        sheet.inlineCodeBackgroundColor = ToD2D(colors.inline_code_bg);
        sheet.highlightBackgroundColor = ToD2D(colors.highlight_bg);
        sheet.highlightUnderlineColor = ToD2D(colors.highlight_underline);
        sheet.highlightUnderlineWidth = theme.layout.highlight_underline_width;
        sheet.panelColor = ToD2D(colors.code_block_bg);
        sheet.tableBorderColor = ToD2D(colors.table_border);
        sheet.tableHeaderColor = ToD2D(colors.table_header_bg);
        std::ranges::transform(colors.table_palette(), sheet.tablePalette.begin(),
            [](folia::Color color) { return ToD2D(color); });
        sheet.previewBackgroundColor = ToD2D(colors.shell_layer_bg);
        sheet.previewBorderColor = ToD2D(colors.shell_border);
        sheet.mathPreview = theme.math_preview;
        sheet.editor = theme.editor;
        sheet.nestedQuoteColor = ToD2D(colors.nested_quote_bg);
        sheet.calloutNoteBackgroundColor = ToD2D(colors.callout_note_bg);
        sheet.calloutNoteBorderColor = ToD2D(colors.callout_note_border);
        sheet.calloutTipBackgroundColor = ToD2D(colors.callout_tip_bg);
        sheet.calloutTipBorderColor = ToD2D(colors.callout_tip_border);
        sheet.calloutWarningBackgroundColor = ToD2D(colors.callout_warning_bg);
        sheet.calloutWarningBorderColor = ToD2D(colors.callout_warning_border);
        sheet.selectionColor = ToD2D(colors.selection_bg);
        sheet.caretColor = ToD2D(colors.caret_fg);
        for (std::size_t index = 0; index < sheet.syntaxColors.size(); ++index)
            sheet.syntaxColors[index] = ToD2D(colors.syntax[index]);

        sheet.horizontalPadding = theme.layout.document_horizontal_padding;
        sheet.marginScale = options.margin / 100.0f;
        sheet.verticalPadding = theme.layout.document_vertical_padding * sheet.marginScale;
        sheet.blockGap = theme.layout.block_gap;
        return sheet;
    }
}
