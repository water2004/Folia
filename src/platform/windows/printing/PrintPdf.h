#pragma once

#include <memory>

#include "windows/printing/PrintPage.h"

import folia.pdf;

namespace folia::platform
{
    class PrintPdf
    {
    public:
        PrintPdf(folia::pdf::Writer& writer, ID2D1DeviceContext& context);
        ~PrintPdf();
        PrintPdf(PrintPdf const&) = delete;
        PrintPdf& operator=(PrintPdf const&) = delete;
        void Append(PrintPage const& page);

    private:
        struct State;
        std::unique_ptr<State> state_;
    };
}
