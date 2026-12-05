#include "windows/printing/PrintPage.h"

#include <winrt/base.h>

import std;

namespace folia::platform
{
    std::shared_ptr<const PrintBitmapSource> CapturePrintBitmapSource(
        IWICBitmapDecoder& decoder, IWICBitmapFrameDecode& frame, IWICStream* stream,
        std::shared_ptr<const std::vector<std::uint8_t>> encoded, std::size_t decodedBytes)
    {
        auto source = std::make_shared<PrintBitmapSource>();
        GUID container{}, format{};
        if (FAILED(decoder.GetContainerFormat(&container)) || container != GUID_ContainerFormatJpeg
            || FAILED(frame.GetPixelFormat(&format))
            || (format != GUID_WICPixelFormat24bppBGR && format != GUID_WICPixelFormat8bppGray))
            return source;

        if (!encoded && stream)
        {
            STATSTG info{};
            ULARGE_INTEGER position{};
            if (FAILED(stream->Stat(&info, STATFLAG_NONAME)) || info.cbSize.QuadPart > decodedBytes
                || info.cbSize.QuadPart > (std::numeric_limits<ULONG>::max)()
                || FAILED(stream->Seek({}, STREAM_SEEK_CUR, &position)))
                return source;
            auto bytes = std::make_shared<std::vector<std::uint8_t>>(static_cast<std::size_t>(info.cbSize.QuadPart));
            if (FAILED(stream->Seek({}, STREAM_SEEK_SET, nullptr))) return source;
            ULONG read = 0;
            auto status = stream->Read(bytes->data(), static_cast<ULONG>(bytes->size()), &read);
            LARGE_INTEGER restore{};
            restore.QuadPart = static_cast<LONGLONG>(position.QuadPart);
            stream->Seek(restore, STREAM_SEEK_SET, nullptr);
            if (SUCCEEDED(status) && read == bytes->size()) encoded = std::move(bytes);
        }
        if (encoded && encoded->size() >= 4 && encoded->size() <= decodedBytes
            && (*encoded)[0] == 0xff && (*encoded)[1] == 0xd8)
        {
            source->jpeg = std::move(encoded);
            source->grayscale = format == GUID_WICPixelFormat8bppGray;
        }
        return source;
    }

    PrintPagePixels RasterizePrintPage(ID2D1DeviceContext& context, PrintPage const& page, float dpi)
    {
        if (!std::isfinite(dpi) || dpi <= 0 || page.size.width <= 0 || page.size.height <= 0)
            throw std::invalid_argument("Invalid print raster size");
        auto width = std::ceil(page.size.width * dpi / 96.0f);
        auto height = std::ceil(page.size.height * dpi / 96.0f);
        auto maxSize = static_cast<float>(context.GetMaximumBitmapSize());
        if (width > maxSize || height > maxSize) throw std::length_error("Print bitmap exceeds device size");
        auto size = D2D1::SizeU(static_cast<UINT32>(width), static_cast<UINT32>(height));
        auto format = D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED);
        Microsoft::WRL::ComPtr<ID2D1Bitmap1> bitmap;
        auto target = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET, format, dpi, dpi);
        winrt::check_hresult(context.CreateBitmap(size, nullptr, 0, target, bitmap.GetAddressOf()));

        struct RestoreContext
        {
            explicit RestoreContext(ID2D1DeviceContext& value) : context(value), antialias(value.GetTextAntialiasMode())
            {
                context.GetTarget(image.GetAddressOf());
                context.GetDpi(&x, &y);
                context.GetTransform(&transform);
            }
            ~RestoreContext()
            {
                context.SetTarget(image.Get());
                context.SetDpi(x, y);
                context.SetTransform(transform);
                context.SetTextAntialiasMode(antialias);
            }
            ID2D1DeviceContext& context;
            D2D1_TEXT_ANTIALIAS_MODE antialias;
            Microsoft::WRL::ComPtr<ID2D1Image> image;
            float x, y;
            D2D1_MATRIX_3X2_F transform;
        } restore(context);
        context.SetTarget(bitmap.Get());
        context.SetDpi(dpi, dpi);
        context.SetTransform(D2D1::Matrix3x2F::Identity());
        context.SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        context.BeginDraw();
        context.Clear(D2D1::ColorF(D2D1::ColorF::White));
        context.DrawImage(page.commands.Get());
        auto status = context.EndDraw();
        context.SetTarget(nullptr);
        winrt::check_hresult(status);

        Microsoft::WRL::ComPtr<ID2D1Bitmap1> staging;
        auto readable = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
            format, dpi, dpi);
        winrt::check_hresult(context.CreateBitmap(size, nullptr, 0, readable, staging.GetAddressOf()));
        winrt::check_hresult(staging->CopyFromBitmap(nullptr, bitmap.Get(), nullptr));
        auto rowBytes = static_cast<std::size_t>(size.width) * 4;
        PrintPagePixels pixels{size.width, size.height, std::vector<std::uint8_t>(rowBytes * size.height)};
        D2D1_MAPPED_RECT mapped{};
        winrt::check_hresult(staging->Map(D2D1_MAP_OPTIONS_READ, &mapped));
        for (std::size_t row = 0; row < size.height; ++row)
            std::memcpy(pixels.bgra.data() + row * rowBytes, mapped.bits + row * mapped.pitch, rowBytes);
        winrt::check_hresult(staging->Unmap());
        return pixels;
    }
}
