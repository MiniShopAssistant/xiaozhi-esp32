#ifndef BANBANHMI_ES3C28P_VI_FONT_METRICS_H
#define BANBANHMI_ES3C28P_VI_FONT_METRICS_H

#include <cstdint>
#include <string>
#include <string_view>

enum class ViFontId : uint8_t {
    kVi38 = 0,
    kVi20 = 1,
    kDigits72 = 2,
};

struct ViFontHeader {
    uint8_t size;
    uint8_t ascent;
    uint8_t descent;
    uint8_t line_height;
    uint16_t glyph_count;
};

struct ViGlyphMetrics {
    uint32_t codepoint;
    uint8_t width;
    uint8_t height;
    int8_t x_offset;
    int8_t y_offset;
    uint8_t advance;
    uint32_t data_offset;
};

// Shared glyph and bitmap accessors backed by fonts/font_vi.h (compiled once in vi_font_metrics.cc).
ViFontHeader ViFontGetHeader(ViFontId id);
int ViFontFindGlyphIndex(ViFontId id, uint32_t codepoint);
bool ViFontGetGlyphByIndex(ViFontId id, uint32_t index, ViGlyphMetrics* out);
const uint8_t* ViFontGetGlyphBitmap(ViFontId id, uint32_t index);

// Returns true when font_vi_20 contains a glyph for the given Unicode codepoint.
bool ViFont20HasGlyph(uint32_t codepoint);

// Returns the horizontal advance in pixels for a codepoint in font_vi_20 (0 if missing).
uint8_t ViFont20GlyphAdvance(uint32_t codepoint);

// Returns total glyph count and indexed metadata for font_vi_20.
uint16_t ViFont20GlyphCount();
bool ViFont20GlyphAt(uint16_t index, ViGlyphMetrics* out);

// Replaces common punctuation missing from font_vi_20 (middle dot, dashes, ellipsis, smart quotes,
// dong sign, multiplication sign), collapses consecutive whitespace, and drops any remaining
// unsupported codepoints so LVGL never draws missing-glyph boxes.
std::string SanitizeForViFont(std::string_view input);

#endif  // BANBANHMI_ES3C28P_VI_FONT_METRICS_H
