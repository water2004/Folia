#include "windows/printing/PrintPdf.h"

#include <dwrite.h>
#include <winrt/base.h>
#include <wrl/implements.h>

import std;

namespace folia::platform
{
    namespace
    {
        constexpr double pointsPerDip = .75;
        using namespace Microsoft::WRL;
        using Matrix = D2D1::Matrix3x2F;

        pdf::Point Point(D2D1_POINT_2F p) { return {p.x, p.y}; }
        pdf::Rect Rect(D2D1_RECT_F r) { return {r.left, r.top, r.right - r.left, r.bottom - r.top}; }
        pdf::Color Color(D2D1_COLOR_F c) { return {c.r, c.g, c.b, c.a}; }
        pdf::Transform Transform(Matrix const& m) { return {m._11, m._12, m._21, m._22, m._31, m._32}; }
        D2D1_RECT_F Intersect(D2D1_RECT_F a, D2D1_RECT_F b)
        {
            return {(std::max)(a.left, b.left), (std::max)(a.top, b.top),
                (std::min)(a.right, b.right), (std::min)(a.bottom, b.bottom)};
        }
        D2D1_RECT_F TransformBounds(D2D1_RECT_F r, Matrix const& matrix)
        {
            auto a = matrix.TransformPoint({r.left, r.top});
            auto b = matrix.TransformPoint({r.right, r.top});
            auto c = matrix.TransformPoint({r.left, r.bottom});
            auto d = matrix.TransformPoint({r.right, r.bottom});
            return {(std::min)({a.x, b.x, c.x, d.x}), (std::min)({a.y, b.y, c.y, d.y}),
                (std::max)({a.x, b.x, c.x, d.x}), (std::max)({a.y, b.y, c.y, d.y})};
        }
        bool FiniteBounds(D2D1_RECT_F const& rect)
        {
            auto normal = [](float value) { return std::abs(value) < (std::numeric_limits<float>::max)(); };
            return normal(rect.left) && normal(rect.top) && normal(rect.right) && normal(rect.bottom);
        }

        class GeometrySink final : public RuntimeClass<RuntimeClassFlags<ClassicCom>, ID2D1SimplifiedGeometrySink>
        {
        public:
            explicit GeometrySink(bool glyph = false) : glyph_(glyph) {}
            pdf::Path path;
            pdf::FillRule rule = pdf::FillRule::Winding;

            IFACEMETHOD_(void, SetFillMode)(D2D1_FILL_MODE mode) override
            {
                rule = mode == D2D1_FILL_MODE_WINDING ? pdf::FillRule::Winding : pdf::FillRule::EvenOdd;
            }
            IFACEMETHOD_(void, SetSegmentFlags)(D2D1_PATH_SEGMENT) override {}
            IFACEMETHOD_(void, BeginFigure)(D2D1_POINT_2F point, D2D1_FIGURE_BEGIN mode) override try
            {
                filled_ = mode == D2D1_FIGURE_BEGIN_FILLED;
                if (filled_ && SUCCEEDED(status_)) path.move_to(Map(point));
            }
            catch (...) { status_ = winrt::to_hresult(); }
            IFACEMETHOD_(void, AddLines)(D2D1_POINT_2F const* points, UINT32 count) override try
            {
                if (filled_ && SUCCEEDED(status_))
                    for (auto point : std::span(points, count)) path.line_to(Map(point));
            }
            catch (...) { status_ = winrt::to_hresult(); }
            IFACEMETHOD_(void, AddBeziers)(D2D1_BEZIER_SEGMENT const* curves, UINT32 count) override try
            {
                if (filled_ && SUCCEEDED(status_))
                    for (auto const& curve : std::span(curves, count))
                        path.cubic_to(Map(curve.point1), Map(curve.point2), Map(curve.point3));
            }
            catch (...) { status_ = winrt::to_hresult(); }
            IFACEMETHOD_(void, EndFigure)(D2D1_FIGURE_END end) override try
            {
                if (filled_ && SUCCEEDED(status_) && end == D2D1_FIGURE_END_CLOSED) path.close();
            }
            catch (...) { status_ = winrt::to_hresult(); }
            IFACEMETHOD(Close)() override { return status_; }

        private:
            pdf::Point Map(D2D1_POINT_2F p) const { return {p.x, glyph_ ? -p.y : p.y}; }
            bool glyph_;
            bool filled_ = false;
            HRESULT status_ = S_OK;
        };

        void Require(bool condition, char const* feature)
        {
            if (!condition) throw std::runtime_error(std::string("Unsupported print drawing: ") + feature);
        }

        pdf::Color SolidColor(ID2D1Brush* brush)
        {
            ComPtr<ID2D1SolidColorBrush> solid;
            Require(brush && SUCCEEDED(brush->QueryInterface(IID_PPV_ARGS(solid.GetAddressOf()))), "non-solid brush");
            auto c = Color(solid->GetColor());
            c.alpha *= solid->GetOpacity();
            return c;
        }

        bool PermitsGlyphEmbedding(IDWriteFontFace& face)
        {
            void const* data = nullptr;
            UINT32 size = 0;
            void* context = nullptr;
            BOOL exists = FALSE;
            winrt::check_hresult(face.TryGetFontTable(DWRITE_MAKE_OPENTYPE_TAG('O','S','/','2'),
                &data, &size, &context, &exists));
            if (!exists) return true;
            struct FontTable
            {
                IDWriteFontFace& face;
                void* context;
                ~FontTable() { face.ReleaseFontTable(context); }
            } release{face, context};
            if (size < 10) return false;
            auto bytes = static_cast<std::uint8_t const*>(data);
            auto flags = (static_cast<unsigned>(bytes[8]) << 8) | bytes[9];
            auto restricted = (flags & 0x000e) == 0x0002;
            auto prohibitsSubset = (flags & 0x0100) != 0;
            auto bitmapOnly = (flags & 0x0200) != 0;
            return !restricted && !prohibitsSubset && !bitmapOnly;
        }

        class Fonts
        {
        public:
            explicit Fonts(pdf::Writer& writer) : writer_(writer) {}

            pdf::Glyph Glyph(IDWriteFontFace& face, UINT16 glyph, DWRITE_GLYPH_METRICS metrics, std::u16string text)
            {
                auto& entry = faces_[&face];
                if (!entry.face)
                {
                    Require(PermitsGlyphEmbedding(face), "the selected font prohibits embedding its glyphs");
                    entry.face = &face;
                    DWRITE_FONT_METRICS fontMetrics{};
                    face.GetMetrics(&fontMetrics);
                    entry.units = fontMetrics.designUnitsPerEm;
                }
                auto key = std::pair{glyph, std::move(text)};
                if (auto it = entry.glyphs.find(key); it != entry.glyphs.end()) return it->second;
                auto outline = Make<GeometrySink>(true);
                if (!outline) throw std::bad_alloc();
                winrt::check_hresult(face.GetGlyphRunOutline(1000, &glyph, nullptr, nullptr,
                    1, FALSE, FALSE, outline.Get()));
                winrt::check_hresult(outline->Close());
                auto id = writer_.define_glyph(outline->path, metrics.advanceWidth * 1000.0 / entry.units, key.second);
                entry.glyphs.emplace(std::move(key), id);
                return id;
            }

        private:
            struct Face
            {
                ComPtr<IDWriteFontFace> face;
                UINT16 units = 0;
                std::map<std::pair<UINT16, std::u16string>, pdf::Glyph> glyphs;
            };
            pdf::Writer& writer_;
            std::unordered_map<IDWriteFontFace*, Face> faces_;
        };

        pdf::Image ReadBitmap(ID2D1DeviceContext& context, ID2D1Bitmap& bitmap)
        {
            auto size = bitmap.GetPixelSize();
            auto format = bitmap.GetPixelFormat();
            auto bgra = format.format == DXGI_FORMAT_B8G8R8A8_UNORM;
            Require(bgra || format.format == DXGI_FORMAT_R8G8B8A8_UNORM, "bitmap pixel format");
            auto properties = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW, format);
            ComPtr<ID2D1Bitmap1> staging;
            winrt::check_hresult(context.CreateBitmap(size, nullptr, 0, properties, staging.GetAddressOf()));
            winrt::check_hresult(staging->CopyFromBitmap(nullptr, &bitmap, nullptr));
            D2D1_MAPPED_RECT mapped{};
            winrt::check_hresult(staging->Map(D2D1_MAP_OPTIONS_READ, &mapped));
            struct Mapping { ID2D1Bitmap1* bitmap; ~Mapping() { bitmap->Unmap(); } } unmap{staging.Get()};
            auto count = static_cast<std::size_t>(size.width) * size.height;
            pdf::Image image{size.width, size.height, std::vector<std::uint8_t>(count * 3), std::vector<std::uint8_t>(count)};
            bool transparent = false;
            for (std::uint32_t row = 0; row < size.height; ++row)
            {
                auto input = mapped.bits + static_cast<std::size_t>(row) * mapped.pitch;
                for (std::uint32_t col = 0; col < size.width; ++col, input += 4)
                {
                    auto index = static_cast<std::size_t>(row) * size.width + col;
                    auto alpha = format.alphaMode == D2D1_ALPHA_MODE_IGNORE ? 255u : input[3];
                    image.alpha[index] = static_cast<std::uint8_t>(alpha);
                    transparent = transparent || alpha != 255;
                    for (int channel = 0; channel < 3; ++channel)
                    {
                        auto value = static_cast<unsigned>(input[bgra ? 2 - channel : channel]);
                        if (format.alphaMode == D2D1_ALPHA_MODE_PREMULTIPLIED && alpha)
                            value = (std::min)(255u, (value * 255 + alpha / 2) / alpha);
                        image.rgb[index * 3 + channel] = static_cast<std::uint8_t>(value);
                    }
                }
            }
            if (!transparent) image.alpha.clear();
            return image;
        }

        class VectorSink final : public RuntimeClass<RuntimeClassFlags<ClassicCom>, ID2D1CommandSink>
        {
        public:
            VectorSink(pdf::Page& page, ID2D1DeviceContext& context, Fonts& fonts,
                Matrix base, D2D1_RECT_F clip, bool nested = false)
                : page_(page), context_(context), fonts_(fonts), base_(base), clips_{clip}, nested_(nested) {}

            void Stream(ID2D1CommandList& commands)
            {
                auto result = commands.Stream(this);
                if (failure_) std::rethrow_exception(failure_);
                winrt::check_hresult(result);
            }

            IFACEMETHOD(BeginDraw)() override { return S_OK; }
            IFACEMETHOD(EndDraw)() override { return S_OK; }
            IFACEMETHOD(SetAntialiasMode)(D2D1_ANTIALIAS_MODE) override { return S_OK; }
            IFACEMETHOD(SetTags)(D2D1_TAG, D2D1_TAG) override { return S_OK; }
            IFACEMETHOD(SetTextAntialiasMode)(D2D1_TEXT_ANTIALIAS_MODE) override { return S_OK; }
            IFACEMETHOD(SetTextRenderingParams)(IDWriteRenderingParams*) override { return S_OK; }
            IFACEMETHOD(SetTransform)(D2D1_MATRIX_3X2_F const* transform) override
            {
                local_ = *Matrix::ReinterpretBaseType(transform);
                return S_OK;
            }
            IFACEMETHOD(SetPrimitiveBlend)(D2D1_PRIMITIVE_BLEND blend) override
            {
                return Attempt([&] { Require(blend == D2D1_PRIMITIVE_BLEND_SOURCE_OVER, "primitive blending mode"); });
            }
            IFACEMETHOD(SetUnitMode)(D2D1_UNIT_MODE mode) override
            {
                return Attempt([&] { Require(mode == D2D1_UNIT_MODE_DIPS, "pixel coordinates"); });
            }
            IFACEMETHOD(Clear)(D2D1_COLOR_F const* c) override
            {
                return Attempt([&] {
                    Require(c && c->a == 1 && !nested_, "transparent or nested clear");
                    page_.fill(pdf::Path::rectangle(Rect(clips_.back())), Color(*c));
                });
            }
            IFACEMETHOD(FillRectangle)(D2D1_RECT_F const* rect, ID2D1Brush* brush) override
            {
                return Attempt([&] { Paint([&] { page_.fill(pdf::Path::rectangle(Rect(*rect)), SolidColor(brush)); }); });
            }
            IFACEMETHOD(FillGeometry)(ID2D1Geometry* geometry, ID2D1Brush* brush, ID2D1Brush* opacity) override
            {
                return Attempt([&] {
                    Require(!opacity, "opacity brush");
                    auto outline = Geometry(*geometry);
                    Paint([&] { page_.fill(outline->path, SolidColor(brush), outline->rule); });
                });
            }
            IFACEMETHOD(DrawLine)(D2D1_POINT_2F a, D2D1_POINT_2F b, ID2D1Brush* brush,
                FLOAT width, ID2D1StrokeStyle* style) override
            {
                return Attempt([&] {
                    if (!style)
                    {
                        pdf::Path path;
                        path.move_to(Point(a));
                        path.line_to(Point(b));
                        Paint([&] { page_.stroke(path, SolidColor(brush), width); });
                        return;
                    }
                    ComPtr<ID2D1Factory> factory;
                    context_.GetFactory(factory.GetAddressOf());
                    ComPtr<ID2D1PathGeometry> geometry;
                    ComPtr<ID2D1GeometrySink> sink;
                    winrt::check_hresult(factory->CreatePathGeometry(geometry.GetAddressOf()));
                    winrt::check_hresult(geometry->Open(sink.GetAddressOf()));
                    sink->BeginFigure(a, D2D1_FIGURE_BEGIN_HOLLOW);
                    sink->AddLine(b);
                    sink->EndFigure(D2D1_FIGURE_END_OPEN);
                    winrt::check_hresult(sink->Close());
                    Stroke(*geometry.Get(), brush, width, style);
                });
            }
            IFACEMETHOD(DrawRectangle)(D2D1_RECT_F const* rect, ID2D1Brush* brush,
                FLOAT width, ID2D1StrokeStyle* style) override
            {
                return Attempt([&] {
                    if (!style)
                    {
                        Paint([&] { page_.stroke(pdf::Path::rectangle(Rect(*rect)), SolidColor(brush), width); });
                        return;
                    }
                    ComPtr<ID2D1Factory> factory;
                    context_.GetFactory(factory.GetAddressOf());
                    ComPtr<ID2D1RectangleGeometry> geometry;
                    winrt::check_hresult(factory->CreateRectangleGeometry(rect, geometry.GetAddressOf()));
                    Stroke(*geometry.Get(), brush, width, style);
                });
            }
            IFACEMETHOD(DrawGeometry)(ID2D1Geometry* geometry, ID2D1Brush* brush,
                FLOAT width, ID2D1StrokeStyle* style) override
            {
                return Attempt([&] { Stroke(*geometry, brush, width, style); });
            }
            IFACEMETHOD(DrawGdiMetafile)(ID2D1GdiMetafile*, D2D1_POINT_2F const*) override { return Unsupported("GDI metafile"); }
            IFACEMETHOD(FillMesh)(ID2D1Mesh*, ID2D1Brush*) override { return Unsupported("triangle mesh"); }
            IFACEMETHOD(FillOpacityMask)(ID2D1Bitmap*, ID2D1Brush*, D2D1_RECT_F const*, D2D1_RECT_F const*) override
            {
                return Unsupported("bitmap opacity mask");
            }
            IFACEMETHOD(DrawBitmap)(ID2D1Bitmap* bitmap, D2D1_RECT_F const* destination, FLOAT opacity,
                D2D1_INTERPOLATION_MODE, D2D1_RECT_F const* source, D2D1_MATRIX_4X4_F const* perspective) override
            {
                return Attempt([&] {
                    Require(!perspective, "perspective bitmap");
                    auto size = bitmap->GetSize();
                    auto full = D2D1::RectF(0, 0, size.width, size.height);
                    auto from = source ? Rect(*source) : Rect(full);
                    auto to = destination ? Rect(*destination) : pdf::Rect{0, 0, from.width, from.height};
                    if (from.width <= 0 || from.height <= 0 || to.width <= 0 || to.height <= 0) return;
                    Paint([&] {
                        if (source) page_.clip(pdf::Path::rectangle(to));
                        auto sx = to.width / from.width, sy = to.height / from.height;
                        page_.draw_image({to.x - from.x * sx, to.y - from.y * sy, size.width * sx, size.height * sy},
                            ReadBitmap(context_, *bitmap), opacity);
                    });
                });
            }
            IFACEMETHOD(DrawImage)(ID2D1Image* image, D2D1_POINT_2F const* origin, D2D1_RECT_F const* source,
                D2D1_INTERPOLATION_MODE mode, D2D1_COMPOSITE_MODE composite) override
            {
                return Attempt([&] {
                    Require(composite == D2D1_COMPOSITE_MODE_SOURCE_OVER, "image composition mode");
                    ComPtr<ID2D1Bitmap> bitmap;
                    if (SUCCEEDED(image->QueryInterface(IID_PPV_ARGS(bitmap.GetAddressOf()))))
                    {
                        auto size = bitmap->GetSize();
                        auto from = source ? Rect(*source) : pdf::Rect{0, 0, size.width, size.height};
                        auto x = origin ? origin->x : 0, y = origin ? origin->y : 0;
                        auto destination = D2D1::RectF(x, y, x + static_cast<float>(from.width), y + static_cast<float>(from.height));
                        winrt::check_hresult(DrawBitmap(bitmap.Get(), &destination, 1, mode, source, nullptr));
                        return;
                    }
                    ComPtr<ID2D1CommandList> list;
                    Require(SUCCEEDED(image->QueryInterface(IID_PPV_ARGS(list.GetAddressOf()))), "image effect");
                    auto x = origin ? origin->x : 0, y = origin ? origin->y : 0;
                    auto shift = Matrix::Translation(x - (source ? source->left : 0), y - (source ? source->top : 0)) * Current();
                    page_.save();
                    auto clip = clips_.back();
                    if (source)
                    {
                        clip = Intersect(clip, TransformBounds(*source, shift));
                        page_.clip(pdf::Path::rectangle(Rect(clip)));
                    }
                    auto child = Make<VectorSink>(page_, context_, fonts_, shift, clip, true);
                    if (!child) throw std::bad_alloc();
                    child->Stream(*list.Get());
                    page_.restore();
                });
            }

            IFACEMETHOD(PushAxisAlignedClip)(D2D1_RECT_F const* clip, D2D1_ANTIALIAS_MODE) override
            {
                return Attempt([&] { PushClip(*clip); });
            }
            IFACEMETHOD(PopAxisAlignedClip)() override { return Attempt([&] { PopClip(); }); }
            IFACEMETHOD(PushLayer)(D2D1_LAYER_PARAMETERS1 const* layer, ID2D1Layer*) override
            {
                return Attempt([&] {
                    Require(layer->opacity == 1 && !layer->opacityBrush, "layer opacity");
                    PushClip(layer->contentBounds);
                    if (layer->geometricMask)
                    {
                        auto matrix = Matrix::ReinterpretBaseType(&layer->maskTransform)[0] * Current();
                        auto outline = Geometry(*layer->geometricMask, &matrix);
                        D2D1_RECT_F bounds{};
                        winrt::check_hresult(layer->geometricMask->GetBounds(&matrix, &bounds));
                        clips_.back() = Intersect(clips_.back(), bounds);
                        page_.clip(outline->path, outline->rule);
                    }
                });
            }
            IFACEMETHOD(PopLayer)() override { return PopAxisAlignedClip(); }

            IFACEMETHOD(DrawGlyphRun)(D2D1_POINT_2F origin, DWRITE_GLYPH_RUN const* run,
                DWRITE_GLYPH_RUN_DESCRIPTION const* description, ID2D1Brush* brush, DWRITE_MEASURING_MODE) override
            {
                return Attempt([&] {
                    if (run->glyphCount) DrawText(origin, *run, description, SolidColor(brush));
                });
            }

        private:
            template<class F> HRESULT Attempt(F&& fn) noexcept
            {
                try { fn(); return S_OK; }
                catch (...)
                {
                    failure_ = std::current_exception();
                    return winrt::to_hresult();
                }
            }
            HRESULT Unsupported(char const* feature) noexcept { return Attempt([&] { Require(false, feature); }); }
            Matrix Current() const { return local_ * base_; }
            void Paint(auto&& fn)
            {
                page_.save();
                page_.transform(Transform(Current()));
                fn();
                page_.restore();
            }
            void PushClip(D2D1_RECT_F rect)
            {
                auto clip = clips_.back();
                if (FiniteBounds(rect)) clip = Intersect(clip, TransformBounds(rect, Current()));
                clips_.push_back(clip);
                page_.save();
                page_.clip(pdf::Path::rectangle({clip.left, clip.top,
                    (std::max)(0.f, clip.right - clip.left), (std::max)(0.f, clip.bottom - clip.top)}));
            }
            void PopClip()
            {
                Require(clips_.size() > 1, "unbalanced clip");
                clips_.pop_back();
                page_.restore();
            }
            ComPtr<GeometrySink> Geometry(ID2D1Geometry& geometry, Matrix const* matrix = nullptr)
            {
                auto sink = Make<GeometrySink>();
                if (!sink) throw std::bad_alloc();
                winrt::check_hresult(geometry.Simplify(D2D1_GEOMETRY_SIMPLIFICATION_OPTION_CUBICS_AND_LINES,
                    matrix, .05f, sink.Get()));
                winrt::check_hresult(sink->Close());
                return sink;
            }
            void Stroke(ID2D1Geometry& geometry, ID2D1Brush* brush, float width, ID2D1StrokeStyle* style)
            {
                auto sink = Make<GeometrySink>();
                if (!sink) throw std::bad_alloc();
                winrt::check_hresult(geometry.Widen(width, style, nullptr, .05f, sink.Get()));
                winrt::check_hresult(sink->Close());
                Paint([&] { page_.fill(sink->path, SolidColor(brush), sink->rule); });
            }
            void DrawText(D2D1_POINT_2F origin, DWRITE_GLYPH_RUN const& run,
                DWRITE_GLYPH_RUN_DESCRIPTION const* description, pdf::Color color)
            {
                Require(!run.isSideways, "vertical text");
                auto matrix = Current();
                auto const viewport = clips_.back();
                auto baseline = matrix.TransformPoint(origin);
                if (baseline.y < viewport.top || baseline.y > viewport.bottom) return;
                auto& face = *run.fontFace;
                std::vector<DWRITE_GLYPH_METRICS> metrics(run.glyphCount);
                winrt::check_hresult(face.GetDesignGlyphMetrics(run.glyphIndices, run.glyphCount, metrics.data(), FALSE));
                DWRITE_FONT_METRICS fontMetrics{};
                face.GetMetrics(&fontMetrics);
                auto size = run.fontEmSize;
                auto direction = (run.bidiLevel & 1) ? -1.0f : 1.0f;
                std::vector<D2D1_POINT_2F> positions(run.glyphCount);
                for (UINT32 i = 0; i < run.glyphCount; ++i)
                {
                    float advance = run.glyphAdvances ? run.glyphAdvances[i]
                        : metrics[i].advanceWidth * size / fontMetrics.designUnitsPerEm;
                    auto offset = run.glyphOffsets ? run.glyphOffsets[i] : DWRITE_GLYPH_OFFSET{};
                    positions[i] = {origin.x + direction * offset.advanceOffset - (direction < 0 ? advance : 0),
                        origin.y - offset.ascenderOffset};
                    origin.x += direction * advance;
                }
                auto visible = [&](UINT32 i) {
                    auto width = metrics[i].advanceWidth * size / fontMetrics.designUnitsPerEm;
                    auto middle = matrix.TransformPoint({positions[i].x + width * .5f, positions[i].y});
                    return middle.x >= viewport.left && middle.x <= viewport.right;
                };
                auto glyph = [&](UINT32 i, std::u16string text) {
                    return pdf::PlacedGlyph{fonts_.Glyph(face, run.glyphIndices[i], metrics[i], std::move(text)), Point(positions[i])};
                };
                Paint([&] {
                    std::vector<pdf::PlacedGlyph> simple;
                    auto flush = [&] {
                        page_.draw_text(std::move(simple), size, color);
                        simple.clear();
                    };
                    auto valid = description && description->string && description->clusterMap && description->stringLength;
                    if (!valid)
                    {
                        for (UINT32 i = 0; i < run.glyphCount; ++i)
                            if (visible(i)) simple.push_back(glyph(i, {}));
                        flush();
                        return;
                    }
                    std::span clusters(description->clusterMap, description->stringLength);
                    std::vector<UINT16> starts(clusters.begin(), clusters.end());
                    std::ranges::sort(starts);
                    for (std::size_t a = 0; a < clusters.size();)
                    {
                        auto b = a + 1;
                        UINT32 first = clusters[a];
                        while (b < clusters.size() && clusters[b] == first) ++b;
                        auto next = std::ranges::upper_bound(starts, first);
                        UINT32 end = next == starts.end() ? run.glyphCount : *next;
                        Require(first < end && end <= run.glyphCount, "invalid glyph cluster");
                        if (visible(first))
                        {
                            std::u16string text(description->string + a, description->string + b);
                            if (end == first + 1)
                                simple.push_back(glyph(first, std::move(text)));
                            else
                            {
                                flush();
                                std::vector<pdf::PlacedGlyph> composite;
                                for (auto i = first; i < end; ++i) composite.push_back(glyph(i, {}));
                                page_.draw_text(std::move(composite), size, color, std::move(text));
                            }
                        }
                        a = b;
                    }
                    flush();
                });
            }

            pdf::Page& page_;
            ID2D1DeviceContext& context_;
            Fonts& fonts_;
            Matrix base_, local_ = Matrix::Identity();
            std::vector<D2D1_RECT_F> clips_;
            std::exception_ptr failure_;
            bool nested_;
        };
    }

    struct PrintPdf::State
    {
        State(pdf::Writer& writer, ID2D1DeviceContext& context)
            : writer(writer), context(context), fonts(writer) {}
        pdf::Writer& writer;
        ID2D1DeviceContext& context;
        Fonts fonts;
    };

    PrintPdf::PrintPdf(pdf::Writer& writer, ID2D1DeviceContext& context)
        : state_(std::make_unique<State>(writer, context)) {}
    PrintPdf::~PrintPdf() = default;

    void PrintPdf::Append(PrintPage const& source)
    {
        auto& state = *state_;
        pdf::Page page({source.size.width * pointsPerDip, source.size.height * pointsPerDip});
        page.transform({pointsPerDip, 0, 0, pointsPerDip, 0, 0});
        auto sink = Make<VectorSink>(page, state.context, state.fonts, Matrix::Identity(),
            D2D1::RectF(0, 0, source.size.width, source.size.height));
        if (!sink) throw std::bad_alloc();
        sink->Stream(*source.commands.Get());
        for (auto const& link : source.links)
        {
            auto bounds = Rect(link.bounds);
            page.link({bounds.x * pointsPerDip, bounds.y * pointsPerDip,
                bounds.width * pointsPerDip, bounds.height * pointsPerDip}, link.uri);
        }
        state.writer.append(page);
    }
}
