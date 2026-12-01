module;
#include "pdfio_information.h"

module folia.pdf;
import std;

namespace folia::pdf
{
    namespace
    {
        std::string Number(double value)
        {
            if (!std::isfinite(value)) throw std::invalid_argument("Non-finite PDF coordinate");
            auto text = std::format("{:.5f}", value);
            text.erase(text.find_last_not_of('0') + 1);
            if (text.back() == '.') text.pop_back();
            return text;
        }

        std::string Coordinates(Point p) { return Number(p.x) + " " + Number(p.y); }
        std::string Rgb(Color c) { return Number(c.red) + " " + Number(c.green) + " " + Number(c.blue); }

        std::string HexText(std::u16string_view text, bool bom = false)
        {
            std::string result = bom ? "<FEFF" : "<";
            for (auto c : text) result += std::format("{:04X}", static_cast<unsigned>(c));
            return result + '>';
        }

        std::string HexCode(std::size_t code) { return std::format("<{:02X}>", code); }

        std::vector<unsigned char> InfoString(std::string_view utf8)
        {
            std::vector<unsigned char> result{0xfe, 0xff};
            auto append = [&](unsigned value) {
                result.push_back(static_cast<unsigned char>(value >> 8));
                result.push_back(static_cast<unsigned char>(value & 0xff));
            };
            for (std::size_t offset = 0; offset < utf8.size();)
            {
                auto lead = static_cast<unsigned char>(utf8[offset++]);
                if (lead < 0x80) { append(lead); continue; }
                if (lead < 0xc2 || lead > 0xf4) throw std::invalid_argument("Invalid UTF-8 in PDF metadata");
                auto count = lead < 0xe0 ? 1u : lead < 0xf0 ? 2u : 3u;
                if (count > utf8.size() - offset) throw std::invalid_argument("Incomplete UTF-8 in PDF metadata");
                unsigned codepoint = lead & (0x7f >> (count + 1));
                for (unsigned i = 0; i < count; ++i)
                {
                    auto c = static_cast<unsigned char>(utf8[offset++]);
                    if ((c & 0xc0) != 0x80) throw std::invalid_argument("Invalid UTF-8 in PDF metadata");
                    codepoint = (codepoint << 6) | (c & 0x3f);
                }
                auto minimum = count == 1 ? 0x80u : count == 2 ? 0x800u : 0x10000u;
                if (codepoint < minimum || codepoint > 0x10ffff || (codepoint >= 0xd800 && codepoint <= 0xdfff))
                    throw std::invalid_argument("Invalid Unicode scalar in PDF metadata");
                if (codepoint <= 0xffff) append(codepoint);
                else
                {
                    codepoint -= 0x10000;
                    append(0xd800 + (codepoint >> 10));
                    append(0xdc00 + (codepoint & 0x3ff));
                }
            }
            return result;
        }

        void ValidateOpacity(double opacity)
        {
            if (!std::isfinite(opacity) || opacity < 0 || opacity > 1)
                throw std::invalid_argument("Invalid PDF opacity");
        }

        Rect Union(Rect a, Rect b)
        {
            auto x = (std::min)(a.x, b.x), y = (std::min)(a.y, b.y);
            return {x, y, (std::max)(a.x + a.width, b.x + b.width) - x,
                (std::max)(a.y + a.height, b.y + b.height) - y};
        }
    }

    void Path::move_to(Point p) { commands_.push_back({'m', {p}}); }
    void Path::line_to(Point p) { commands_.push_back({'l', {p}}); }
    void Path::cubic_to(Point a, Point b, Point c) { commands_.push_back({'c', {a, b, c}}); }
    void Path::close() { commands_.push_back({'h', {}}); }
    Path Path::rectangle(Rect r)
    {
        Path path;
        path.move_to({r.x, r.y}); path.line_to({r.x + r.width, r.y});
        path.line_to({r.x + r.width, r.y + r.height}); path.line_to({r.x, r.y + r.height});
        path.close();
        return path;
    }

    std::string Path::operators() const
    {
        std::string result;
        for (auto const& command : commands_)
        {
            auto const& p = command.points;
            if (command.verb != 'h') result += Coordinates(p[0]) + ' ';
            if (command.verb == 'c') result += Coordinates(p[1]) + ' ' + Coordinates(p[2]) + ' ';
            result += command.verb;
            result += '\n';
        }
        return result;
    }

    Rect Path::bounds() const
    {
        Rect result{};
        for (auto const& command : commands_)
        {
            auto count = command.verb == 'h' ? 0 : command.verb == 'c' ? 3 : 1;
            for (int i = 0; i < count; ++i)
                result = Union(result, {command.points[i].x, command.points[i].y, 0, 0});
        }
        return result;
    }

    Page::Page(Size size) : size_(size)
    {
        if (!std::isfinite(size.width) || !std::isfinite(size.height) || size.width <= 0 || size.height <= 0)
            throw std::invalid_argument("Invalid PDF page size");
    }

    void Page::save() { content_.emplace_back(std::string("q\n")); ++depth_; }
    void Page::restore()
    {
        if (depth_ == 0) throw std::logic_error("Unbalanced PDF graphics state");
        content_.emplace_back(std::string("Q\n"));
        --depth_;
    }
    void Page::transform(Transform t)
    {
        content_.emplace_back(std::format("{} {} {} {} {} {} cm\n",
            Number(t.xx), Number(t.yx), Number(t.xy), Number(t.yy), Number(t.dx), Number(t.dy)));
    }
    void Page::clip(Path const& path, FillRule rule)
    {
        content_.emplace_back(path.operators() + (rule == FillRule::Winding ? "W n\n" : "W* n\n"));
    }
    void Page::fill(Path const& path, Color color, FillRule rule)
    {
        ValidateOpacity(color.alpha);
        if (!path.empty()) content_.emplace_back(Painting{Rgb(color) + " rg\n" + path.operators()
            + (rule == FillRule::Winding ? "f\n" : "f*\n"), color.alpha});
    }
    void Page::stroke(Path const& path, Color color, double width)
    {
        ValidateOpacity(color.alpha);
        if (width < 0) throw std::invalid_argument("Negative PDF line width");
        if (!path.empty()) content_.emplace_back(Painting{Rgb(color) + " RG\n" + Number(width) + " w\n"
            + path.operators() + "S\n", color.alpha});
    }
    void Page::draw_image(Rect bounds, Image image, double opacity)
    {
        ValidateOpacity(opacity);
        auto pixels = std::uint64_t{image.width} * image.height;
        if (!pixels || pixels > (std::numeric_limits<std::size_t>::max)() / 3 || pixels * 3 != image.rgb.size()
            || (!image.alpha.empty() && pixels != image.alpha.size()))
            throw std::invalid_argument("Invalid PDF image data");
        content_.emplace_back(Placement{bounds, std::move(image), opacity});
    }
    void Page::draw_text(std::vector<PlacedGlyph> glyphs, double size, Color color, std::u16string actualText)
    {
        ValidateOpacity(color.alpha);
        if (!std::isfinite(size) || size <= 0) throw std::invalid_argument("Invalid PDF text size");
        if (!glyphs.empty()) content_.emplace_back(Text{std::move(glyphs), size, color, std::move(actualText)});
    }
    void Page::link(Rect bounds, std::string uri)
    {
        if (uri.starts_with("http://") || uri.starts_with("https://") || uri.starts_with("mailto:"))
            links_.push_back({bounds, std::move(uri)});
    }

    struct Writer::State
    {
        struct Character { double width; Rect bounds; pdfio_obj_t* program; std::u16string text; };
        struct Font { pdfio_obj_t* object; std::vector<Character> characters; };
        static constexpr std::size_t bankSize = 255;

        explicit State(std::ostream& output, Metadata value) : out(output), metadata(std::move(value)) {}
        ~State() { acceptsOutput = false; if (file) pdfioFileClose(file); }

        std::ostream& out;
        Metadata metadata;
        pdfio_file_t* file = nullptr;
        std::array<char, 256> message{};
        std::vector<Font> fonts;
        std::map<double, pdfio_obj_t*> alphas;
        std::size_t pageCount = 0;
        bool acceptsOutput = true;
        bool failed = false;

        void check(bool success)
        {
            if (success) return;
            failed = true;
            throw std::runtime_error(message.front() ? message.data() : "PDF write failed");
        }
        template<class T> T* check(T* pointer) { check(pointer != nullptr); return pointer; }
        void ready() const
        {
            if (!file || failed) throw std::logic_error("PDF writer is closed");
        }
        static ssize_t Write(void* data, void const* bytes, std::size_t size) noexcept
        {
            auto& state = *static_cast<State*>(data);
            if (!state.acceptsOutput) return -1;
            try
            {
                state.out.write(static_cast<char const*>(bytes), static_cast<std::streamsize>(size));
                return state.out ? static_cast<ssize_t>(size) : -1;
            }
            catch (...) { return -1; }
        }
        static bool Error(pdfio_file_t*, char const* error, void* data) noexcept
        {
            auto& message = static_cast<State*>(data)->message;
            auto size = (std::min)(message.size() - 1, std::string_view(error).size());
            std::copy_n(error, size, message.begin());
            message[size] = '\0';
            return false;
        }

        pdfio_dict_t* dictionary() { return check(pdfioDictCreate(file)); }
        pdfio_array_t* array() { return check(pdfioArrayCreate(file)); }
        pdfio_obj_t* object(pdfio_dict_t* dict) { return check(pdfioFileCreateObj(file, dict)); }
        char const* string(std::string const& value) { return check(pdfioStringCreate(file, value.c_str())); }

        pdfio_array_t* numbers(std::initializer_list<double> values)
        {
            auto result = array();
            for (auto value : values) check(pdfioArrayAppendNumber(result, value));
            return result;
        }
        void box(pdfio_dict_t* dict, char const* key, Rect r)
        {
            check(pdfioDictSetArray(dict, key, numbers({r.x, r.y, r.x + r.width, r.y + r.height})));
        }
        void write_stream(pdfio_stream_t* stream, void const* bytes, std::size_t length)
        {
            check(stream);
            auto written = pdfioStreamWrite(stream, bytes, length);
            auto closed = pdfioStreamClose(stream);
            check(written && closed);
        }
        pdfio_obj_t* data(pdfio_dict_t* dict, void const* bytes, std::size_t length)
        {
            check(pdfioDictSetName(dict, "Filter", "FlateDecode"));
            auto obj = object(dict);
            write_stream(pdfioObjCreateStream(obj, PDFIO_FILTER_FLATE), bytes, length);
            return obj;
        }
        pdfio_obj_t* data(std::string_view text) { return data(dictionary(), text.data(), text.size()); }

        pdfio_obj_t* image(Image const& image)
        {
            auto description = [&](char const* space) {
                auto dict = dictionary();
                check(pdfioDictSetName(dict, "Type", "XObject"));
                check(pdfioDictSetName(dict, "Subtype", "Image"));
                check(pdfioDictSetName(dict, "ColorSpace", space));
                check(pdfioDictSetNumber(dict, "Width", image.width));
                check(pdfioDictSetNumber(dict, "Height", image.height));
                check(pdfioDictSetNumber(dict, "BitsPerComponent", 8));
                return dict;
            };
            auto dict = description("DeviceRGB");
            if (!image.alpha.empty())
                check(pdfioDictSetObj(dict, "SMask", data(description("DeviceGray"), image.alpha.data(), image.alpha.size())));
            return data(dict, image.rgb.data(), image.rgb.size());
        }

        std::string opacity(pdfio_dict_t* resources, double alpha)
        {
            if (alpha == 1) return {};
            auto entry = alphas.find(alpha);
            if (entry == alphas.end())
            {
                auto dict = dictionary();
                check(pdfioDictSetName(dict, "Type", "ExtGState"));
                check(pdfioDictSetNumber(dict, "ca", alpha));
                check(pdfioDictSetNumber(dict, "CA", alpha));
                auto obj = object(dict);
                check(pdfioObjClose(obj));
                entry = alphas.emplace(alpha, obj).first;
            }
            auto key = string(std::format("GS{}", pdfioObjGetNumber(entry->second)));
            check(pdfioDictSetObj(resources, key, entry->second));
            return std::string("/") + key + " gs\n";
        }

        void write_fonts()
        {
            for (auto const& font : fonts)
            {
                auto dict = check(pdfioObjGetDict(font.object));
                auto procs = dictionary();
                auto differences = numbers({1});
                auto widths = array();
                Rect bounds{};
                std::vector<std::string> mappings;
                for (std::size_t i = 0; i < font.characters.size(); ++i)
                {
                    auto const& c = font.characters[i];
                    auto key = string(std::format("g{}", i + 1));
                    check(pdfioDictSetObj(procs, key, c.program));
                    check(pdfioArrayAppendName(differences, key));
                    check(pdfioArrayAppendNumber(widths, c.width));
                    if (!c.text.empty()) mappings.push_back(HexCode(i + 1) + " " + HexText(c.text) + "\n");
                    bounds = Union(bounds, c.bounds);
                }
                auto encoding = dictionary();
                check(pdfioDictSetName(encoding, "Type", "Encoding"));
                check(pdfioDictSetArray(encoding, "Differences", differences));
                check(pdfioDictSetName(dict, "Type", "Font"));
                check(pdfioDictSetName(dict, "Subtype", "Type3"));
                check(pdfioDictSetDict(dict, "CharProcs", procs));
                check(pdfioDictSetDict(dict, "Encoding", encoding));
                check(pdfioDictSetDict(dict, "Resources", dictionary()));
                box(dict, "FontBBox", bounds);
                check(pdfioDictSetArray(dict, "FontMatrix", numbers({.001, 0, 0, .001, 0, 0})));
                check(pdfioDictSetArray(dict, "Widths", widths));
                check(pdfioDictSetNumber(dict, "FirstChar", 1));
                check(pdfioDictSetNumber(dict, "LastChar", static_cast<double>(font.characters.size())));
                std::string cmap = "/CIDInit /ProcSet findresource begin\n12 dict begin\nbegincmap\n"
                    "/CIDSystemInfo << /Registry (Adobe) /Ordering (UCS) /Supplement 0 >> def\n"
                    "/CMapName /FoliaUnicode def\n/CMapType 2 def\n"
                    "1 begincodespacerange\n<00> <FF>\nendcodespacerange\n";
                for (std::size_t i = 0; i < mappings.size();)
                {
                    auto count = (std::min)(std::size_t{100}, mappings.size() - i);
                    cmap += std::format("{} beginbfchar\n", count);
                    for (auto end = i + count; i < end; ++i) cmap += mappings[i];
                    cmap += "endbfchar\n";
                }
                cmap += "endcmap\nCMapName currentdict /CMap defineresource pop\nend end\n";
                check(pdfioDictSetObj(dict, "ToUnicode", data(cmap)));
                check(pdfioObjClose(font.object));
            }
        }

        void write_information()
        {
            auto fields = std::array{
                std::pair{"Title", &metadata.title},
                std::pair{"Author", &metadata.author},
                std::pair{"Subject", &metadata.subject},
            };
            std::array<std::vector<unsigned char>, fields.size()> storage;
            std::array<folia_pdf_info_entry, fields.size()> entries;
            std::size_t count = 0;
            for (auto const& [key, text] : fields)
            {
                if (text->empty()) continue;
                auto& bytes = storage[count];
                bytes = InfoString(*text);
                entries[count++] = {key, bytes.data(), bytes.size()};
            }
            if (count == 0) return;
            check(folia_pdf_write_info(file, entries.data(), count));
            // The Info object has been written. These UTF-8 strings now feed
            // PDFio's XMP writer when the document is closed.
            if (!metadata.title.empty()) pdfioFileSetTitle(file, metadata.title.c_str());
            if (!metadata.author.empty()) pdfioFileSetAuthor(file, metadata.author.c_str());
            if (!metadata.subject.empty()) pdfioFileSetSubject(file, metadata.subject.c_str());
        }
    };

    Writer::Writer(std::ostream& output, Metadata metadata)
        : state_(std::make_unique<State>(output, std::move(metadata)))
    {
        auto& s = *state_;
        s.file = s.check(pdfioFileCreateOutput(State::Write, &s, "1.7", nullptr, nullptr, State::Error, &s));
    }
    Writer::~Writer() = default;

    Glyph Writer::define_glyph(Path const& path, double advance, std::u16string text)
    {
        auto& s = *state_;
        s.ready();
        auto b = path.bounds();
        auto program = std::format("{} 0 {} {} {} {} d1\n", Number(advance), Number(b.x), Number(b.y),
            Number(b.x + b.width), Number(b.y + b.height));
        if (!path.empty()) program += path.operators() + "f\n";
        if (s.fonts.empty() || s.fonts.back().characters.size() == State::bankSize)
            s.fonts.push_back({s.object(s.dictionary()), {}});
        auto& font = s.fonts.back();
        auto index = (s.fonts.size() - 1) * State::bankSize + font.characters.size();
        font.characters.push_back({advance, b, s.data(program), std::move(text)});
        return Glyph(index, &s);
    }

    void Writer::append(Page const& page)
    {
        auto& s = *state_;
        s.ready();
        if (page.depth_) throw std::logic_error("Unbalanced PDF graphics state");
        auto desc = s.dictionary();
        auto resources = s.dictionary();
        auto fonts = s.dictionary();
        auto images = s.dictionary();
        auto alphas = s.dictionary();
        s.check(pdfioDictSetDict(desc, "Resources", resources));
        s.check(pdfioDictSetDict(resources, "Font", fonts));
        s.check(pdfioDictSetDict(resources, "XObject", images));
        s.check(pdfioDictSetDict(resources, "ExtGState", alphas));
        auto paper = Rect{0, 0, page.size_.width, page.size_.height};
        s.box(desc, "MediaBox", paper);
        s.box(desc, "CropBox", paper);
        std::string commands = "q 1 0 0 -1 0 " + Number(paper.height) + " cm\n";
        for (auto const& item : page.content_)
        {
            if (auto op = std::get_if<std::string>(&item)) commands += *op;
            else if (auto paint = std::get_if<Page::Painting>(&item))
                commands += "q\n" + s.opacity(alphas, paint->opacity) + paint->operators + "Q\n";
            else if (auto image = std::get_if<Page::Placement>(&item))
            {
                auto obj = s.image(image->image);
                auto key = s.string(std::format("Im{}", pdfioObjGetNumber(obj)));
                s.check(pdfioDictSetObj(images, key, obj));
                auto r = image->bounds;
                commands += "q\n" + s.opacity(alphas, image->opacity) + std::format("{} 0 0 {} {} cm /{} Do Q\n",
                    Number(r.width), Number(-r.height), Coordinates({r.x, r.y + r.height}), key);
            }
            else
            {
                auto const& text = std::get<Page::Text>(item);
                commands += "q\n" + s.opacity(alphas, text.color.alpha) + Rgb(text.color) + " rg\n";
                if (!text.actualText.empty()) commands += "/Span << /ActualText " + HexText(text.actualText, true) + " >> BDC\n";
                commands += "BT\n";
                std::optional<std::size_t> active;
                for (auto const& g : text.glyphs)
                {
                    if (g.glyph.writer_ != &s) throw std::invalid_argument("Glyph belongs to another PDF writer");
                    auto bank = g.glyph.index_ / State::bankSize;
                    if (active != bank)
                    {
                        active = bank;
                        auto key = s.string(std::format("F{}", bank));
                        s.check(pdfioDictSetObj(fonts, key, s.fonts.at(bank).object));
                        commands += std::format("/{} {} Tf\n", key, Number(text.size));
                    }
                    commands += "1 0 0 -1 " + Coordinates(g.origin) + " Tm "
                        + HexCode(g.glyph.index_ % State::bankSize + 1) + " Tj\n";
                }
                commands += "ET\n";
                if (!text.actualText.empty()) commands += "EMC\n";
                commands += "Q\n";
            }
        }
        commands += "Q\n";
        if (!page.links_.empty())
        {
            auto links = s.array();
            s.check(pdfioDictSetArray(desc, "Annots", links));
            for (auto const& link : page.links_)
            {
                auto annotation = s.dictionary(), action = s.dictionary();
                s.check(pdfioDictSetName(annotation, "Type", "Annot"));
                s.check(pdfioDictSetName(annotation, "Subtype", "Link"));
                auto r = link.bounds;
                r.y = paper.height - r.y - r.height;
                s.box(annotation, "Rect", r);
                s.check(pdfioDictSetArray(annotation, "Border", s.numbers({0, 0, 0})));
                s.check(pdfioDictSetName(action, "S", "URI"));
                s.check(pdfioDictSetString(action, "URI", s.string(link.uri)));
                s.check(pdfioDictSetDict(annotation, "A", action));
                auto obj = s.object(annotation);
                s.check(pdfioObjClose(obj));
                s.check(pdfioArrayAppendObj(links, obj));
            }
        }
        s.write_stream(pdfioFileCreatePage(s.file, desc), commands.data(), commands.size());
        ++s.pageCount;
    }
    void Writer::finish()
    {
        auto& s = *state_;
        s.ready();
        if (!s.pageCount) throw std::logic_error("PDF requires at least one page");
        s.write_fonts();
        s.write_information();
        s.check(pdfioFileClose(std::exchange(s.file, nullptr)));
    }
}
