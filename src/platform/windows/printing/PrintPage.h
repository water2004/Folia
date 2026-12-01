#pragma once

#include <cstdint>
#include <string>
#include <vector>
#include <d2d1_1.h>
#include <wincodec.h>
#include <wrl/client.h>

namespace folia::platform
{
    struct PrintPage
    {
        struct Link { D2D1_RECT_F bounds; std::string uri; };
        D2D1_SIZE_F size;
        Microsoft::WRL::ComPtr<ID2D1CommandList> commands;
        std::vector<Link> links;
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
