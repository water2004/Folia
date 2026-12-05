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
        "PDF bookmarks nest across pages and carry Unicode titles and point destinations"_test = [] {
            std::ostringstream stream;
            Writer writer(stream);
            Page cover({400, 500});
            writer.append(cover);

            Page body({400, 500});
            body.bookmark("Part", 1, 40);
            body.bookmark("Section 中", 3, 190);
            writer.append(body);

            Page continuation({400, 300});
            continuation.bookmark("Next section", 2, 90);
            continuation.bookmark("Next part", 1, 140);
            writer.append(continuation);
            writer.finish();

            auto pdf = stream.str();
            expect(pdf.find("/Outlines") != std::string::npos);
            expect(pdf.find("<FEFF00530065006300740069006F006E00204E2D>") != std::string::npos);
            expect(pdf.find("/XYZ 0 310 0") != std::string::npos);
            expect(pdf.find("/XYZ 0 210 0") != std::string::npos);
            expect(pdf.find("/First") != std::string::npos && pdf.find("/Last") != std::string::npos);
            expect(pdf.find("/Prev") != std::string::npos && pdf.find("/Next") != std::string::npos);
            expect(throws<std::invalid_argument>([&] { body.bookmark("Invalid", 1, 501); }));
        };
        "PDF image resources are reused across pages and retain their alpha mask"_test = [] {
            std::ostringstream stream;
            Writer writer(stream);
            auto image = writer.define_image(Image{2, 1, {255, 10, 80, 80, 10, 255}, {128, 255}});
            Page page({400, 500});
            page.draw_image({40, 50, 60, 30}, image);
            page.draw_image({30, 30, 40, 20}, image, .6);
            writer.append(page);
            writer.append(page);
            writer.finish();
            auto pdf = stream.str();
            auto mask = pdf.find("/SMask");
            expect(mask != std::string::npos);
            if (mask != std::string::npos) expect(pdf.find("/SMask", mask + 1) == std::string::npos);

            std::ostringstream otherStream;
            Writer other(otherStream);
            expect(throws<std::invalid_argument>([&] { other.append(page); }));
        };
    };
}
