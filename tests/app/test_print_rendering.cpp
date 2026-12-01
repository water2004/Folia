#include "pch.h"
#include "support/folia_test.hpp"
#include "editor/session/EditorSession.h"
#include "editor/rendering/EditorSurfaceRenderer.h"
#include "windows/printing/PrintPdf.h"

using namespace boost::ut;
using namespace winrt::Folia;

namespace
{
    std::filesystem::path FixtureRoot()
    {
        std::wstring root(32768, L'\0');
        auto length = GetEnvironmentVariableW(L"FOLIA_TEST_ROOT", root.data(), static_cast<DWORD>(root.size()));
        if (!length || length >= root.size()) throw std::runtime_error("FOLIA_TEST_ROOT is missing");
        root.resize(length);
        return root;
    }

    suite printing = [] {
        "print cover, body and footer share the preview and vector export path"_test = [] {
            auto root = FixtureRoot();
            auto directory = root / "build/tests/printing";
            std::filesystem::create_directories(directory);
            EditorSession session;
            session.SetText(L"# Folia 打印样张\n\n普通正文，café 与 [链接](https://example.com/)。\n\n"
                L"\\[\n\\int_0^1 x^2\\,dx = \\frac{1}{3}\n\\]\n\n"
                L"```mermaid\nflowchart LR\nA[Preview] --> B[PDF]\n```\n\n"
                L"![Folia](StoreLogo.png)\n");
            auto base = (root / "src/app-winui/Assets").wstring();
            auto model = session.BuildPublicationRenderModel();
            winrt::Folia::detail::EditorRenderFrame frame{model, {}, {}, base};
            frame.readOnlyPresentation = true;
            EditorPrintSettings settings;
            settings.paper = PrintPaper::Letter;
            settings.landscape = true;
            settings.cover = true;
            settings.title = L"折笺打印预览";
            settings.subtitle = L"分页、公式与矢量绘制";
            settings.author = L"Folia 验收样张";
            settings.pageNumbers = PrintPageNumbers::Center;
            settings.firstNumber = 7;
            EditorSurfaceRenderer renderer;
            renderer.SetTheme(folia::default_theme_profile(folia::Theme::Light));
            renderer.InitializeForPrint(settings);
            auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
            while (!renderer.PreparePrintPage(frame, 1))
            {
                if (std::chrono::steady_clock::now() > deadline)
                    throw std::runtime_error("The print page remained unprepared");
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
            auto cover = renderer.RecordPrintPage(frame, 0);
            auto body = renderer.RecordPrintPage(frame, 1);
            auto pixels = folia::platform::RasterizePrintPage(renderer.PrintDeviceContext(), cover, 96);
            expect(pixels.width == 1056_u);
            expect(pixels.height == 816_u);
            expect(std::ranges::any_of(pixels.bgra, [](auto pixel) { return pixel < 100; }));
            expect(body.links.size() == 1_u);
            {
                std::ofstream preview(directory / "cover-preview.ppm", std::ios::binary);
                preview << "P6\n" << pixels.width << " " << pixels.height << "\n255\n";
                for (std::size_t i = 0; i < pixels.bgra.size(); i += 4)
                {
                    preview.put(static_cast<char>(pixels.bgra[i + 2]));
                    preview.put(static_cast<char>(pixels.bgra[i + 1]));
                    preview.put(static_cast<char>(pixels.bgra[i]));
                }
                expect(bool(preview));
            }
            std::ofstream output(directory / "folia-cover.pdf", std::ios::binary);
            folia::pdf::Writer writer(output, {"折笺打印预览", "Folia 验收样张"});
            folia::platform::PrintPdf exporter(writer, renderer.PrintDeviceContext());
            exporter.Append(cover);
            exporter.Append(body);
            writer.finish();
            output.close();
            expect(bool(output));
        };
    };
}
