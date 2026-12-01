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
        void stroke(Path const& path, Color color, double width);
        void draw_image(Rect bounds, Image image, double opacity = 1);
        void draw_text(std::vector<PlacedGlyph> glyphs, double size, Color color, std::u16string actualText = {});
        void link(Rect pageBounds, std::string uri);

    private:
        friend class Writer;
        struct Painting { std::string operators; double opacity; };
        struct Placement { Rect bounds; Image image; double opacity; };
        struct Text { std::vector<PlacedGlyph> glyphs; double size; Color color; std::u16string actualText; };
        struct Link { Rect bounds; std::string uri; };
        using Content = std::variant<std::string, Painting, Placement, Text>;
        Size size_;
        std::size_t depth_ = 0;
        std::vector<Content> content_;
        std::vector<Link> links_;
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
        void append(Page const& page);
        void finish();

    private:
        struct State;
        std::unique_ptr<State> state_;
    };
}
