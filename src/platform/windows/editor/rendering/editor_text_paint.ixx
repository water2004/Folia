module;
#include <d2d1_1.h>
#include <dwrite.h>
#include <wrl/client.h>

export module folia.platform.editor_text_paint;
import std;

export namespace folia::platform::editor {

struct EditorTextPaintStatistics {
    std::size_t visitedRuns = 0;
    std::size_t paintedRuns = 0;
    std::size_t paintedGlyphs = 0;
};

struct GlyphSideSpace {
    float leading = 0;
    float trailing = 0;
};

// The caller supplies sorted UTF-16 positions. Measure the actual font
// fallback glyphs rather than assuming an em box's ink is centered.
std::vector<GlyphSideSpace> MeasureGlyphSideSpace(
    IDWriteTextLayout& layout, std::span<const UINT32> positions);

// DirectWrite owns the layout and hit testing. Cache the run ink bounds for
// culling and the content height of each line for background painting.
class EditorTextPaintPlan {
public:
    static std::shared_ptr<const EditorTextPaintPlan> Prepare(IDWriteTextLayout* layout);
    std::vector<DWRITE_HIT_TEST_METRICS> BackgroundMetrics(
        UINT32 start, UINT32 length, D2D1_POINT_2F origin) const;
    HRESULT Draw(ID2D1DeviceContext* context, D2D1_POINT_2F origin,
        ID2D1Brush* foreground, D2D1_RECT_F viewport,
        EditorTextPaintStatistics* statistics = nullptr) const;

private:
    struct VerticalBounds { float top; float bottom; };
    struct BackgroundLine {
        UINT32 start;
        std::optional<VerticalBounds> bounds;
    };
    std::size_t BackgroundLineIndex(UINT32 position) const;

    Microsoft::WRL::ComPtr<IDWriteTextLayout> layout;
    std::vector<VerticalBounds> ink;
    std::vector<BackgroundLine> backgroundLines;
};

}
