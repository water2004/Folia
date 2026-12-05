#include "pch.h"
#include "support/folia_test.hpp"
#include "editor/session/EditorSession.h"
#include "editor/rendering/EditorSurfaceRenderer.h"
#include "windows/printing/PrintPdf.h"
#include "../../third_party/pdfio/pdfio.h"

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

    std::string PageOperators(std::filesystem::path const& path, std::size_t index = 0)
    {
        std::unique_ptr<pdfio_file_t, decltype(&pdfioFileClose)> pdf(
            pdfioFileOpen(winrt::to_string(path.wstring()).c_str(), nullptr, nullptr, nullptr, nullptr), pdfioFileClose);
        if (!pdf) throw std::runtime_error("Cannot open the exported PDF");
        std::unique_ptr<pdfio_stream_t, decltype(&pdfioStreamClose)> stream(
            pdfioPageOpenStream(pdfioFileGetPage(pdf.get(), index), 0, true), pdfioStreamClose);
        if (!stream) throw std::runtime_error("Cannot read the exported page");
        std::string operators;
        std::array<char, 4096> buffer;
        while (auto count = pdfioStreamRead(stream.get(), buffer.data(), buffer.size()))
        {
            if (count < 0) throw std::runtime_error("Cannot decode the exported page");
            operators.append(buffer.data(), static_cast<std::size_t>(count));
        }
        return operators;
    }

    suite printing = [] {
        "print export keeps open curves and expands incompatible stroke styles"_test = [] {
            using ::Microsoft::WRL::ComPtr;
            EditorSurfaceRenderer renderer;
            renderer.SetTheme(folia::default_theme_profile(folia::Theme::Light));
            renderer.InitializeForPrint({});
            auto& context = renderer.PrintDeviceContext();
            ComPtr<ID2D1Factory> factory;
            context.GetFactory(factory.GetAddressOf());
            auto curve = [&](D2D1_PATH_SEGMENT flags) {
                ComPtr<ID2D1PathGeometry> geometry;
                ComPtr<ID2D1GeometrySink> sink;
                winrt::check_hresult(factory->CreatePathGeometry(geometry.GetAddressOf()));
                winrt::check_hresult(geometry->Open(sink.GetAddressOf()));
                sink->BeginFigure({20, 100}, D2D1_FIGURE_BEGIN_HOLLOW);
                sink->SetSegmentFlags(flags);
                sink->AddBezier(D2D1::BezierSegment({60, 20}, {140, 20}, {180, 100}));
                sink->EndFigure(D2D1_FIGURE_END_OPEN);
                winrt::check_hresult(sink->Close());
                return geometry;
            };
            auto open = curve(D2D1_PATH_SEGMENT_NONE);
            auto skipped = curve(D2D1_PATH_SEGMENT_FORCE_UNSTROKED);
            auto properties = D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
                D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND, 4, D2D1_DASH_STYLE_CUSTOM, -.25f);
            constexpr float dashes[]{3, 2};
            ComPtr<ID2D1StrokeStyle> dashed, triangle;
            winrt::check_hresult(factory->CreateStrokeStyle(properties, dashes, 2, dashed.GetAddressOf()));
            properties.startCap = D2D1_CAP_STYLE_TRIANGLE;
            properties.dashStyle = D2D1_DASH_STYLE_SOLID;
            winrt::check_hresult(factory->CreateStrokeStyle(properties, nullptr, 0, triangle.GetAddressOf()));

            folia::platform::PrintPage page{D2D1::SizeF(400, 400)};
            winrt::check_hresult(context.CreateCommandList(page.commands.GetAddressOf()));
            ComPtr<ID2D1SolidColorBrush> brush;
            winrt::check_hresult(context.CreateSolidColorBrush(D2D1::ColorF(0, 0, 1), brush.GetAddressOf()));
            context.SetTarget(page.commands.Get());
            context.BeginDraw();
            context.SetTransform(D2D1::Matrix3x2F::Scale(1.5f, .75f));
            context.DrawGeometry(open.Get(), brush.Get(), 4, dashed.Get());
            // DrawGeometry captures the current brush color.
            brush->SetColor(D2D1::ColorF(1, 0, 0));
            context.SetTransform(D2D1::Matrix3x2F::Translation(0, 110));
            context.DrawGeometry(open.Get(), brush.Get(), 6, triangle.Get());
            brush->SetColor(D2D1::ColorF(0, 1, 0));
            context.SetTransform(D2D1::Matrix3x2F::Translation(0, 220));
            context.DrawGeometry(skipped.Get(), brush.Get(), 6);
            context.SetTransform(D2D1::Matrix3x2F::Identity());
            auto status = context.EndDraw();
            context.SetTarget(nullptr);
            winrt::check_hresult(status);
            winrt::check_hresult(page.commands->Close());

            auto directory = FixtureRoot() / "build/tests/printing";
            std::filesystem::create_directories(directory);
            auto pdf = directory / "stroke-styles.pdf";
            {
                std::ofstream output(pdf, std::ios::binary);
                folia::pdf::Writer writer(output);
                folia::platform::PrintPdf exporter(writer, context);
                exporter.Append(page);
                writer.finish();
            }
            auto ops = PageOperators(pdf);
            expect(ops.find("1.5 0 0 0.75 0 0 cm\n") != std::string::npos);
            expect(ops.find("0 0 1 RG\n4 w\n1 J\n1 j\n[12 8] 19 d\n20 100 m\n60 20 140 20 180 100 c\nS\n") != std::string::npos);
            expect(ops.find("1 0 0 rg\n") != std::string::npos);
            expect(ops.find("1 0 0 RG\n") == std::string::npos);
            expect(ops.find("0 1 0 RG\n") == std::string::npos);
        };

        "print export skips bitmaps outside the page clip"_test = [] {
            EditorSurfaceRenderer renderer;
            renderer.SetTheme(folia::default_theme_profile(folia::Theme::Light));
            renderer.InitializeForPrint({});
            auto& context = renderer.PrintDeviceContext();
            ::Microsoft::WRL::ComPtr<ID2D1Bitmap1> bitmap;
            auto format = D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED);
            auto properties = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE, format);
            std::uint32_t pixel = 0xff223344;
            winrt::check_hresult(context.CreateBitmap(D2D1::SizeU(1, 1), &pixel, sizeof(pixel),
                properties, bitmap.GetAddressOf()));
            folia::platform::PrintPage page{D2D1::SizeF(400, 500)};
            winrt::check_hresult(context.CreateCommandList(page.commands.GetAddressOf()));
            context.SetTarget(page.commands.Get());
            context.BeginDraw();
            context.PushAxisAlignedClip(D2D1::RectF(0, 0, 400, 300), D2D1_ANTIALIAS_MODE_ALIASED);
            context.SetTransform(D2D1::Matrix3x2F::Translation(0, 310));
            context.DrawBitmap(bitmap.Get(), D2D1::RectF(20, 5, 120, 100));
            context.SetTransform(D2D1::Matrix3x2F::Identity());
            context.PopAxisAlignedClip();
            auto status = context.EndDraw();
            context.SetTarget(nullptr);
            winrt::check_hresult(status);
            winrt::check_hresult(page.commands->Close());
            std::ostringstream output;
            folia::pdf::Writer writer(output);
            folia::platform::PrintPdf exporter(writer, context);
            exporter.Append(page);
            writer.finish();
            auto pdf = output.str();
            expect(pdf.find("/Subtype/Image") == std::string::npos && pdf.find("/Subtype /Image") == std::string::npos);
        };

        "print cover, body and footer share the preview and vector export path"_test = [] {
            auto root = FixtureRoot();
            auto directory = root / "build/tests/printing";
            std::filesystem::create_directories(directory);
            EditorSession session;
            session.SetText(L"# Folia 打印样张\n\n普通正文，café 与 [链接](https://example.com/)。\n\n"
                L"\\[\n\\theta^{\\theta^\\theta} + \\circ^{\\circ^\\circ} + \\int_0^1 x^2\\,dx = \\frac{1}{3}\n\\]\n\n"
                L"```mermaid\nflowchart LR\nA[Preview] --> B[PDF]\n```\n\n"
                L"![Folia](StoreLogo.png)\n\n"
                L"> ### 引文中的标题\n> 引文内容。\n");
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
            expect(cover.bookmarks.empty());
            if (expect(body.bookmarks.size() == 2_u))
            {
                expect(body.bookmarks[0].title == "Folia 打印样张");
                expect(body.bookmarks[0].level == 1_u);
                expect(body.bookmarks[1].title == "引文中的标题");
                expect(body.bookmarks[1].level == 3_u);
                expect(body.bookmarks[1].top > body.bookmarks[0].top);
            }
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
            auto pdf = directory / "folia-cover.pdf";
            std::ofstream output(pdf, std::ios::binary);
            folia::pdf::Writer writer(output, {"折笺打印预览", "Folia 验收样张"});
            folia::platform::PrintPdf exporter(writer, renderer.PrintDeviceContext());
            exporter.Append(cover);
            exporter.Append(body);
            writer.finish();
            output.close();
            expect(bool(output));
            auto bodyOps = PageOperators(pdf, 1);
            expect(bodyOps.find(" c\nh\nS\n") != std::string::npos);
        };
    };
}
