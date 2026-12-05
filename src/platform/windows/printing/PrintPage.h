#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>
#include <d2d1_1.h>
#include <wincodec.h>
#include <wrl/client.h>

namespace folia::platform
{
    // Shares the identity of one decoded, immutable print bitmap. Eligible
    // JPEGs retain their original bytes for lossless embedding into a PDF.
    struct PrintBitmapSource
    {
        std::shared_ptr<const std::vector<std::uint8_t>> jpeg;
        bool grayscale = false;
    };

    std::shared_ptr<const PrintBitmapSource> CapturePrintBitmapSource(
        IWICBitmapDecoder& decoder, IWICBitmapFrameDecode& frame, IWICStream* stream,
        std::shared_ptr<const std::vector<std::uint8_t>> encoded, std::size_t decodedBytes);

    struct PrintPage
    {
        struct Link { D2D1_RECT_F bounds; std::string uri; };
        struct Bookmark { std::string title; std::uint32_t level; float top; };
        struct Bitmap
        {
            Microsoft::WRL::ComPtr<ID2D1Bitmap1> bitmap;
            std::shared_ptr<const PrintBitmapSource> source;
        };
        D2D1_SIZE_F size;
        Microsoft::WRL::ComPtr<ID2D1CommandList> commands;
        std::vector<Link> links;
        std::vector<Bookmark> bookmarks;
        std::vector<Bitmap> bitmaps;
    };

    struct PrintPagePixels
    {
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        // Top-down, tightly packed BGRA8 pixels.
        std::vector<std::uint8_t> bgra;
    };

    PrintPagePixels RasterizePrintPage(ID2D1DeviceContext& context, PrintPage const& page, float dpi);
}
