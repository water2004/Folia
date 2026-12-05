#include "pch.h"
#include "support/folia_test.hpp"
#include "editor/rendering/layout/EditorContentPreparation.h"
#include "editor/rendering/layout/EditorTextLayoutEngine.h"
#include "editor/rendering/EditorSurfaceRenderer.h"
#include "editor/session/EditorSession.h"
#include "windows/printing/PrintPdf.h"

import folia.markdown.utf;

namespace
{
    using namespace boost::ut;
    using namespace winrt::Folia;

    std::filesystem::path OutputDirectory()
    {
        wchar_t root[32768]{};
        auto length = GetEnvironmentVariableW(L"FOLIA_TEST_ROOT", root, static_cast<DWORD>(std::size(root)));
        if (!length || length >= std::size(root)) throw std::runtime_error("FOLIA_TEST_ROOT is missing");
        auto directory = std::filesystem::path(root) / "build/tests/reading";
        std::filesystem::create_directories(directory);
        return directory;
    }

    folia::platform::PrintPage RecordFirstPrintPage(
        EditorSurfaceRenderer& renderer, winrt::Folia::detail::EditorRenderFrame const& frame)
    {
        auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (!renderer.PreparePrintPage(frame, 0))
        {
            if (std::chrono::steady_clock::now() > deadline)
                throw std::runtime_error("Print page remained unprepared");
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        return renderer.RecordPrintPage(frame, 0);
    }

    suite readingLayout = [] {
        "read-only navigation and search use the rendered document from source mode"_test = [] {
            EditorSession session;
            session.SetText(L"# Start\n\n[Go to section](#destination)\n\n## Destination\n\nAn observation.\n");
            expect(session.Search(U"observation", {}).matchCount == 1_u);
            if (!expect(session.EnterSourceMode())) return;
            auto selection = session.Selection();
            auto heading = session.RenderedOutline().find_item_by_url_fragment("#destination");
            auto sourceHeading = session.RenderModel().outline.find_item_by_url_fragment("#destination");
            auto position = session.RenderedPositionAt({EditorSourceLocation::Kind::Line, 5});
            if (!expect(heading && sourceHeading) || !expect(position.has_value())) return;
            expect(position->container_id == heading->position.container_id);
            expect(sourceHeading->position.container_id != heading->position.container_id);
            expect(session.Search(U"observation", {}, true).matchCount == 1_u);
            expect(session.Selection() == selection && session.IsSourceMode());
            expect(session.ExitSourceMode());
            expect(session.Search(U"observation", {}).matchCount == 1_u);
        };

        "reading layout preserves styled text and source positions across optimal wraps"_test = [] {
            auto sheet = CreateEditorStyleSheet(folia::default_theme_profile(folia::Theme::Light));
            EditorRenderResources resources;
            resources.InitializeTextMeasurement(sheet, 400, 400);
            EditorTextLayoutEngine native(resources, sheet);
            EditorTextLayoutEngine optimal(resources, sheet, folia::ParagraphLayout::Optimal);
            std::u32string source = U"Good typesetting looks ahead over the whole paragraph. "
                U"It can keep a phrase on one line, or distribute its spaces in a different way. "
                U"同一段里也有中文、e\u0301 和 \U0001F642。";
            folia::NodeId owner{42};
            DisplayInlineText normal;
            auto style = folia::InlineStyle::plain();
            style.bold = true;
            folia::platform::editor::AppendDisplayText(normal, std::u32string_view(source).substr(0, 16),
                {owner, {0, 16}}, style, false);
            folia::platform::editor::AppendDisplayText(normal, std::u32string_view(source).substr(16),
                {owner, {16, source.size()}}, folia::InlineStyle::plain(), false);
            normal.displayToSource.push_back({owner, source.size(), folia::TextAffinity::Upstream});
            auto refined = normal;
            auto ordinary = native.CreateFlow(normal, resources.textFormat.Get(), 245, {}, true, true);
            auto layout = optimal.CreateFlow(refined, resources.textFormat.Get(), 245, {}, true, true);
            if (!expect(bool(layout)) || !expect(bool(ordinary))) return;
            expect(bool(normal.text == source));
            auto copy = refined.text;
            auto breaks = std::erase(copy, U'\u2028');
            expect(breaks > 0_u);
            expect(bool(copy == source));
            expect(refined.displayToSource.size() == folia::utf16_len(refined.text) + 1);
            std::size_t projected = 0, original = 0;
            for (auto value : refined.text)
            {
                auto point = refined.displayToSource[projected];
                expect(point.container_id == owner);
                if (value == U'\u2028')
                    expect(point.kind == EditorDisplayPositionKind::BoundaryDecoration);
                else
                    expect(point.source_offset == original++);
                projected += value > 0xffff ? 2 : 1;
            }
            UINT32 count = 0;
            layout->GetLineMetrics(nullptr, 0, &count);
            expect(count == breaks + 1) << "DirectWrite must honor the selected breaks without adding extra wraps";
            DWRITE_TEXT_METRICS metrics{};
            winrt::check_hresult(layout->GetMetrics(&metrics));
            expect(metrics.width <= 245.1f);
        };

        "reading layout can be selected for vector PDF pagination"_test = [] {
            EditorSession session;
            session.SetTheme(folia::default_theme_profile(folia::Theme::Light));
            auto text = L"# 中英混排\n\n"
                L"研究者用Folia记录实验。正文包含English words、中文标点和公式$E=mc^2$，"
                L"排版时要处理行首和行尾的标点。阅读时，每行尽可能对齐，"
                L"而标点符号的留白来自字体本身。The same phrase can wrap naturally across "
                L"several lines when the paper is narrow. 全段比较比逐行填满更均匀。\n\n"
                L"> （左侧标点）也要跟正文对齐。[链接](https://example.com/)仍能点击。\n\n"
                L"\\[\n\\int_0^1 x^2\\,dx=\\frac13\n\\]\n";
            session.SetText(text);
            auto model = session.BuildPublicationRenderModel(true);
            auto const& directory = OutputDirectory();
            winrt::Folia::detail::EditorRenderFrame frame{model, {}, {}, session.BaseDirectory()};
            frame.readOnlyPresentation = true;
            for (auto mode : {folia::ParagraphLayout::Standard, folia::ParagraphLayout::Optimal})
            {
                EditorPrintSettings settings;
                settings.paper = PrintPaper::A5;
                settings.paragraphs = mode;
                settings.marginMm = 29;
                EditorSurfaceRenderer renderer;
                renderer.SetTheme(folia::default_theme_profile(folia::Theme::Light));
                renderer.InitializeForPrint(settings);
                auto page = RecordFirstPrintPage(renderer, frame);
                expect(page.links.size() == 1_u);
                auto name = mode == folia::ParagraphLayout::Optimal ? "optimal.pdf" : "standard.pdf";
                std::ofstream output(directory / name, std::ios::binary);
                folia::pdf::Writer writer(output, {"Folia paragraph layout"});
                folia::platform::PrintPdf exporter(writer, renderer.PrintDeviceContext());
                exporter.Append(page);
                writer.finish();
                output.close();
                expect(bool(output));
            }
            expect(bool(session.Text() == text));
        };

        "print spacing changes heading positions through the shared layout"_test = [] {
            EditorSession session;
            session.SetText(L"# First heading\n\nA paragraph before the formula.\n\n\\[\nx^2+y^2\n\\]\n\n# Second heading");
            auto model = session.BuildPublicationRenderModel();
            winrt::Folia::detail::EditorRenderFrame frame{model, {}, {}, {}};
            frame.readOnlyPresentation = true;
            auto measure = [&](TextLayoutOptions const& text) {
                EditorPrintSettings settings;
                settings.text = text;
                EditorSurfaceRenderer renderer;
                renderer.SetTheme(folia::default_theme_profile(folia::Theme::Light));
                renderer.InitializeForPrint(settings);
                auto page = RecordFirstPrintPage(renderer, frame);
                expect(fatal(page.bookmarks.size() == 2_u));
                return page.bookmarks[1].top - page.bookmarks[0].top;
            };
            auto normal = measure({});
            expect(measure({.paragraphSpacing = 50}) < normal);
            expect(measure({.mathSpacing = 50}) < normal);
        };
    };
}
