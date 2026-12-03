#include "vi_font_metrics.h"

#include "fonts/font_vi.h"

namespace {

const vi_font_t* GetRawFont(ViFontId id) {
    switch (id) {
        case ViFontId::kVi38:
            return &font_vi_38;
        case ViFontId::kVi20:
            return &font_vi_20;
        case ViFontId::kDigits72:
            return &font_digits_72;
    }
    return &font_vi_20;
}

int FindGlyphIndexRaw(const vi_font_t* font, uint32_t codepoint) {
    int lo = 0;
    int hi = static_cast<int>(font->glyph_count) - 1;
    while (lo <= hi) {
        const int mid = lo + ((hi - lo) >> 1);
        const uint32_t mid_cp = font->glyphs[mid].codepoint;
        if (mid_cp == codepoint) {
            return mid;
        }
        if (mid_cp < codepoint) {
            lo = mid + 1;
        } else {
            hi = mid - 1;
        }
    }
    return -1;
}

ViGlyphMetrics ToGlyphMetrics(const vi_glyph_t& g) {
    return ViGlyphMetrics{
        .codepoint = g.codepoint,
        .width = g.width,
        .height = g.height,
        .x_offset = g.x_offset,
        .y_offset = g.y_offset,
        .advance = g.advance,
        .data_offset = g.data_offset,
    };
}

void AppendCollapsedSpace(std::string& out) {
    if (out.empty() || out.back() != ' ') {
        out.push_back(' ');
    }
}

}  // namespace

ViFontHeader ViFontGetHeader(ViFontId id) {
    const vi_font_t* font = GetRawFont(id);
    return ViFontHeader{
        .size = font->size,
        .ascent = font->ascent,
        .descent = font->descent,
        .line_height = font->line_height,
        .glyph_count = font->glyph_count,
    };
}

int ViFontFindGlyphIndex(ViFontId id, uint32_t codepoint) {
    return FindGlyphIndexRaw(GetRawFont(id), codepoint);
}

bool ViFontGetGlyphByIndex(ViFontId id, uint32_t index, ViGlyphMetrics* out) {
    const vi_font_t* font = GetRawFont(id);
    if (out == nullptr || index >= font->glyph_count) {
        return false;
    }
    *out = ToGlyphMetrics(font->glyphs[index]);
    return true;
}

const uint8_t* ViFontGetGlyphBitmap(ViFontId id, uint32_t index) {
    const vi_font_t* font = GetRawFont(id);
    if (index >= font->glyph_count) {
        return nullptr;
    }
    const vi_glyph_t& g = font->glyphs[index];
    if (g.width == 0 || g.height == 0) {
        return nullptr;
    }
    return &font->bitmap[g.data_offset];
}

bool ViFont20HasGlyph(uint32_t codepoint) {
    return FindGlyphIndexRaw(&font_vi_20, codepoint) >= 0;
}

uint8_t ViFont20GlyphAdvance(uint32_t codepoint) {
    if (codepoint == '\t') {
        codepoint = ' ';
    }
    const int idx = FindGlyphIndexRaw(&font_vi_20, codepoint);
    if (idx < 0) {
        return 0;
    }
    return font_vi_20.glyphs[idx].advance;
}

uint16_t ViFont20GlyphCount() {
    return font_vi_20.glyph_count;
}

bool ViFont20GlyphAt(uint16_t index, ViGlyphMetrics* out) {
    return ViFontGetGlyphByIndex(ViFontId::kVi20, index, out);
}

std::string SanitizeForViFont(std::string_view input) {
    std::string out;
    out.reserve(input.size());

    const size_t len = input.size();
    size_t i = 0;
    while (i < len) {
        const uint8_t b0 = static_cast<uint8_t>(input[i]);
        uint32_t cp = 0;
        size_t seq_len = 1;

        if (b0 < 0x80u) {
            cp = b0;
        } else if ((b0 & 0xE0u) == 0xC0u && i + 1 < len) {
            const uint8_t b1 = static_cast<uint8_t>(input[i + 1]);
            if ((b1 & 0xC0u) == 0x80u) {
                const uint32_t decoded = ((b0 & 0x1Fu) << 6) | (b1 & 0x3Fu);
                if (decoded >= 0x80u) {
                    cp = decoded;
                    seq_len = 2;
                }
            }
        } else if ((b0 & 0xF0u) == 0xE0u && i + 2 < len) {
            const uint8_t b1 = static_cast<uint8_t>(input[i + 1]);
            const uint8_t b2 = static_cast<uint8_t>(input[i + 2]);
            if ((b1 & 0xC0u) == 0x80u && (b2 & 0xC0u) == 0x80u) {
                const uint32_t decoded =
                    ((b0 & 0x0Fu) << 12) | ((b1 & 0x3Fu) << 6) | (b2 & 0x3Fu);
                if (decoded >= 0x800u && !(decoded >= 0xD800u && decoded <= 0xDFFFu)) {
                    cp = decoded;
                    seq_len = 3;
                }
            }
        } else if ((b0 & 0xF8u) == 0xF0u && i + 3 < len) {
            const uint8_t b1 = static_cast<uint8_t>(input[i + 1]);
            const uint8_t b2 = static_cast<uint8_t>(input[i + 2]);
            const uint8_t b3 = static_cast<uint8_t>(input[i + 3]);
            if ((b1 & 0xC0u) == 0x80u && (b2 & 0xC0u) == 0x80u && (b3 & 0xC0u) == 0x80u) {
                const uint32_t decoded = ((b0 & 0x07u) << 18) | ((b1 & 0x3Fu) << 12) |
                                         ((b2 & 0x3Fu) << 6) | (b3 & 0x3Fu);
                if (decoded >= 0x10000u && decoded <= 0x10FFFFu) {
                    cp = decoded;
                    seq_len = 4;
                }
            }
        }

        switch (cp) {
            case 0x2026u:  // horizontal ellipsis
                out.append("...");
                break;
            case 0x00B7u:  // middle dot
            case 0x2013u:  // en dash
            case 0x2014u:  // em dash
            case 0x2212u:  // minus sign
                out.push_back('-');
                break;
            case 0x201Cu:  // left double quotation mark
            case 0x201Du:  // right double quotation mark
            case 0x00ABu:  // left guillemet
            case 0x00BBu:  // right guillemet
                out.push_back('"');
                break;
            case 0x2018u:  // left single quotation mark
            case 0x2019u:  // right single quotation mark
                out.push_back('\'');
                break;
            case 0x20ABu:  // dong sign -> lowercase d-stroke (U+0111, present in font)
                out.append("\xC4\x91");
                break;
            case 0x00D7u:  // multiplication sign
                out.push_back('x');
                break;
            case ' ':
            case 0x00A0u:  // non-breaking space
            case '\t':
            case '\n':
                AppendCollapsedSpace(out);
                break;
            case '\r':
            case 0:
                break;
            default:
                if (ViFont20HasGlyph(cp)) {
                    out.append(input.data() + i, seq_len);
                }
                break;
        }
        i += seq_len;
    }
    return out;
}
