export module folia.pdf;
import std;

export namespace folia::pdf
{
    // User space is measured in points, down and right from the top left.
    struct Size { double width, height; };
    struct Point { double x, y; };
    struct Rect { double x, y, width, height; };
    struct Transform { double xx, yx, xy, yy, dx, dy; };
    struct Color { double red, green, blue, alpha = 1; };
    enum class FillRule { Winding, EvenOdd };
    enum class LineCap { Butt = 0, Round = 1, Square = 2 };
    enum class LineJoin { Miter = 0, Round = 1, Bevel = 2 };

    struct StrokeStyle
    {
        LineCap cap = LineCap::Butt;
        LineJoin join = LineJoin::Miter;
        double miter_limit = 10;
        // Dash lengths and phase are in the path's user space. The span is
        // read during Page::stroke and does not need to outlive that call.
        std::span<const double> dashes;
        double dash_phase = 0;
    };

    class Path
    {
    public:
        void move_to(Point p);
        void line_to(Point p);
        void cubic_to(Point a, Point b, Point end);
        void close();
        static Path rectangle(Rect rect);
        bool empty() const noexcept { return commands_.empty(); }

    private:
        friend class Page;
        friend class Writer;
        struct Command { char verb; std::array<Point, 3> points; };
        std::vector<Command> commands_;
        std::string operators() const;
        Rect bounds() const;
    };

    struct Image
    {
        std::uint32_t width, height;
        // Row-major RGB8 and optional straight alpha.
        std::vector<std::uint8_t> rgb, alpha;
    };

    struct JpegImage
    {
        std::uint32_t width, height;
        // Complete eight-bit grayscale or RGB JPEG stream.
        std::span<const std::uint8_t> bytes;
        bool grayscale = false;
    };

    class ImageResource
    {
        friend class Writer;
        ImageResource(std::size_t index, void const* writer) : index_(index), writer_(writer) {}
        std::size_t index_;
        void const* writer_;
    };

    class Glyph
    {
        friend class Writer;
        Glyph(std::size_t index, void const* writer) : index_(index), writer_(writer) {}
        std::size_t index_;
        void const* writer_;
    };

    struct PlacedGlyph { Glyph glyph; Point origin; };
    struct Metadata { std::string title, author, subject; };   // UTF-8

    class Page
    {
    public:
        explicit Page(Size size);
        void save();
        void restore();
        void transform(Transform matrix);
        void clip(Path const& path, FillRule rule = FillRule::Winding);
        void fill(Path const& path, Color color, FillRule rule = FillRule::Winding);
        void stroke(Path const& path, Color color, double width, StrokeStyle const& style = {});
        void draw_image(Rect bounds, Image image, double opacity = 1);
        void draw_image(Rect bounds, ImageResource image, double opacity = 1);
        void draw_text(std::vector<PlacedGlyph> glyphs, double size, Color color, std::u16string actualText = {});
        void link(Rect pageBounds, std::string uri);
        // Bookmarks are supplied in document order. Each item nests below
        // the nearest preceding lower level. The title is UTF-8.
        void bookmark(std::string title, std::uint32_t level, double top);

    private:
        friend class Writer;
        struct Painting { std::string operators; double opacity; };
        struct Placement { Rect bounds; std::variant<Image, ImageResource> image; double opacity; };
        struct Text { std::vector<PlacedGlyph> glyphs; double size; Color color; std::u16string actualText; };
        struct Link { Rect bounds; std::string uri; };
        struct Bookmark { std::string title; std::uint32_t level; double top; };
        using Content = std::variant<std::string, Painting, Placement, Text>;
        Size size_;
        std::size_t depth_ = 0;
        std::vector<Content> content_;
        std::vector<Link> links_;
        std::vector<Bookmark> bookmarks_;
    };

    class Writer
    {
    public:
        // The caller owns the binary output and discards it if finish fails.
        explicit Writer(std::ostream& output, Metadata metadata = {});
        ~Writer();
        Writer(Writer const&) = delete;
        Writer& operator=(Writer const&) = delete;

        // A reusable vector glyph in 1000-em units with positive Y up.
        // Handles belong to the writer that defined them.
        Glyph define_glyph(Path const& outline, double advance, std::u16string text);
        // Embeds the image once. The resource can be placed on any page
        // written by this writer.
        ImageResource define_image(Image const& image);
        ImageResource define_image(JpegImage image);
        void append(Page const& page);
        void finish();

    private:
        struct State;
        std::unique_ptr<State> state_;
    };
}
