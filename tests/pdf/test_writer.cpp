#include <sstream>
#include <stdexcept>
#include <string>
#include "support/folia_test.hpp"

import folia.pdf;

namespace
{
    using namespace boost::ut;
    using namespace folia::pdf;

    suite pdf_writer = [] {
        "PDF vector glyphs are reused across differently sized pages"_test = [] {
            std::ostringstream stream;
            Writer writer(stream, {"PDF 中文", "Folia"});
            auto outline = Path::rectangle({30, 0, 700, 800});
            auto glyph = writer.define_glyph(outline, 800, u"文");
            Page portrait({595, 842});
            portrait.save();
            portrait.clip(Path::rectangle({20, 20, 550, 800}));
            portrait.draw_text({{glyph, {40, 80}}}, 24, {0, 0, 0});
            portrait.fill(outline, {1, 0, 0, .25});
            portrait.restore();
            portrait.link({40, 60, 24, 20}, "https://example.com/");
            writer.append(portrait);
            Page landscape({842, 595});
            landscape.draw_text({{glyph, {40, 80}}}, 24, {0, 0, 0});
            writer.append(landscape);
            writer.finish();
            auto pdf = stream.str();
            expect(pdf.starts_with("%PDF-1.7"));
            expect(pdf.find("/Count 2") != std::string::npos);
            expect(pdf.find("/Subtype/Type3") != std::string::npos || pdf.find("/Subtype /Type3") != std::string::npos);
            expect(pdf.find("/ToUnicode") != std::string::npos);
            expect(pdf.find("<FEFF00500044004600204E2D6587>") != std::string::npos);
            expect(pdf.find("/Annots") != std::string::npos);
            expect(pdf.find("/Subtype/Image") == std::string::npos && pdf.find("/Subtype /Image") == std::string::npos);
            expect(pdf.find("%%EOF") != std::string::npos);
            expect(throws<std::logic_error>([&] { writer.append(landscape); }));
        };
        "PDF rejects unbalanced graphics and glyph handles from another writer"_test = [] {
            std::ostringstream first, second;
            Writer writer(first), other(second);
            auto glyph = other.define_glyph({}, 500, u"s");
            Page page({400, 500});
            expect(throws<std::logic_error>([&] { page.restore(); }));
            page.save();
            expect(throws<std::logic_error>([&] { writer.append(page); }));
            page.restore();
            page.draw_text({{glyph, {12, 12}}}, 12, {0, 0, 0});
            expect(throws<std::invalid_argument>([&] { writer.append(page); }));
        };
    };
}
