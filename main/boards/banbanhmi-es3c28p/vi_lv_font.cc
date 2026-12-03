#include "vi_lv_font.h"

#include "vi_font_metrics.h"

#include <cstdint>

namespace {

constexpr uint8_t kOpa4Table[16] = {
    0, 17, 34, 51, 68, 85, 102, 119, 136, 153, 170, 187, 204, 221, 238, 255,
};

constexpr ViFontId kFontId38 = ViFontId::kVi38;
constexpr ViFontId kFontId20 = ViFontId::kVi20;
constexpr ViFontId kFontIdDigits72 = ViFontId::kDigits72;

bool ViGetGlyphDsc(const lv_font_t* font, lv_font_glyph_dsc_t* dsc_out, uint32_t letter,
                   uint32_t /*letter_next*/) {
    if (font == nullptr || font->dsc == nullptr || dsc_out == nullptr) {
        return false;
    }
    const ViFontId font_id = *static_cast<const ViFontId*>(font->dsc);
    if (letter == '\t') {
        letter = ' ';
    }
    const int idx = ViFontFindGlyphIndex(font_id, letter);
    if (idx < 0) {
        return false;
    }

    ViGlyphMetrics g = {};
    if (!ViFontGetGlyphByIndex(font_id, static_cast<uint32_t>(idx), &g)) {
        return false;
    }

    dsc_out->adv_w = g.advance;
    dsc_out->box_w = g.width;
    dsc_out->box_h = g.height;
    dsc_out->ofs_x = g.x_offset;
    // y_offset is measured downward from the baseline (negative = above baseline).
    // LVGL places letter_coords.y1 = pos->y + (line_height - base_line) - box_h - ofs_y.
    dsc_out->ofs_y =
        static_cast<int16_t>(-static_cast<int16_t>(g.y_offset) - static_cast<int16_t>(g.height));
    dsc_out->stride = 0;
    dsc_out->format = LV_FONT_GLYPH_FORMAT_A4;
    dsc_out->is_placeholder = 0;
    dsc_out->gid.index = static_cast<uint32_t>(idx);
    return true;
}

const void* ViGetGlyphBitmap(lv_font_glyph_dsc_t* g_dsc, lv_draw_buf_t* draw_buf) {
    if (g_dsc == nullptr || g_dsc->resolved_font == nullptr ||
        g_dsc->resolved_font->dsc == nullptr) {
        return nullptr;
    }
    const ViFontId font_id = *static_cast<const ViFontId*>(g_dsc->resolved_font->dsc);
    ViGlyphMetrics g = {};
    if (!ViFontGetGlyphByIndex(font_id, g_dsc->gid.index, &g)) {
        return nullptr;
    }
    if (g.width == 0 || g.height == 0) {
        return nullptr;
    }

    const uint8_t* src = ViFontGetGlyphBitmap(font_id, g_dsc->gid.index);
    if (src == nullptr) {
        return nullptr;
    }
    if (g_dsc->req_raw_bitmap) {
        return src;
    }

    if (draw_buf == nullptr || draw_buf->data == nullptr) {
        return nullptr;
    }

    const uint32_t stride_out =
        draw_buf->header.stride != 0
            ? draw_buf->header.stride
            : lv_draw_buf_width_to_stride(g.width, LV_COLOR_FORMAT_A8);
    uint8_t* dst = draw_buf->data;

    // 4-bit nibbles packed tightly across rows (high nibble = even pixel, low nibble = odd pixel).
    uint32_t pix_idx = 0;
    for (uint32_t y = 0; y < g.height; ++y) {
        uint8_t* row = dst + y * stride_out;
        for (uint32_t x = 0; x < g.width; ++x, ++pix_idx) {
            uint8_t packed = src[pix_idx >> 1];
            uint8_t alpha4 = (pix_idx & 1u) ? (packed & 0x0Fu) : static_cast<uint8_t>(packed >> 4);
            row[x] = kOpa4Table[alpha4];
        }
    }

    lv_draw_buf_flush_cache(draw_buf, nullptr);
    return draw_buf;
}

lv_font_t MakeLvFont(const ViFontId* font_id) {
    const ViFontHeader header = ViFontGetHeader(*font_id);
    lv_font_t font = {};
    font.get_glyph_dsc = ViGetGlyphDsc;
    font.get_glyph_bitmap = ViGetGlyphBitmap;
    font.release_glyph = nullptr;
    font.line_height = header.line_height;
    font.base_line = header.descent;
    font.subpx = LV_FONT_SUBPX_NONE;
    font.kerning = LV_FONT_KERNING_NONE;
    font.static_bitmap = 0;
    font.underline_position = 0;
    font.underline_thickness = 0;
    font.dsc = font_id;
    font.fallback = nullptr;
    font.user_data = nullptr;
    return font;
}

}  // namespace

const lv_font_t kViFont38 = MakeLvFont(&kFontId38);
const lv_font_t kViFont20 = MakeLvFont(&kFontId20);
const lv_font_t kViFontDigits72 = MakeLvFont(&kFontIdDigits72);
