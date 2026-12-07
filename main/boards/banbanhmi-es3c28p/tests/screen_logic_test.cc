#include "button_context.h"
#include "text_pager.h"
#include "theme_palette.h"
#include "vi_font_metrics.h"

#include <cmath>
#include <cstdint>
#include <iostream>
#include <string>
#include <string_view>

namespace {

int g_failures = 0;

void ReportFailure(const char* file, int line, const char* expr, const std::string& detail) {
    ++g_failures;
    std::cerr << file << ":" << line << ": FAILED: " << expr;
    if (!detail.empty()) {
        std::cerr << " (" << detail << ")";
    }
    std::cerr << "\n";
}

#define EXPECT_TRUE(cond)                                                 \
    do {                                                                  \
        if (!(cond)) {                                                    \
            ReportFailure(__FILE__, __LINE__, #cond, "expected true");    \
        }                                                                 \
    } while (0)

#define EXPECT_FALSE(cond)                                                \
    do {                                                                  \
        if ((cond)) {                                                     \
            ReportFailure(__FILE__, __LINE__, #cond, "expected false");   \
        }                                                                 \
    } while (0)

#define EXPECT_EQ(actual, expected)                                       \
    do {                                                                  \
        const auto& a_val = (actual);                                     \
        const auto& e_val = (expected);                                   \
        if (!(a_val == e_val)) {                                          \
            ReportFailure(__FILE__, __LINE__, #actual " == " #expected,   \
                          "values differ");                               \
        }                                                                 \
    } while (0)

#define EXPECT_NEAR(actual, expected, tol)                                \
    do {                                                                  \
        const double a_val = static_cast<double>(actual);                 \
        const double e_val = static_cast<double>(expected);               \
        if (std::fabs(a_val - e_val) > (tol)) {                           \
            ReportFailure(__FILE__, __LINE__, #actual " ~= " #expected,   \
                          "got " + std::to_string(a_val) + ", expected " + \
                              std::to_string(e_val));                     \
        }                                                                 \
    } while (0)

double LinearizeSrgbChannel(uint8_t channel) {
    const double s = static_cast<double>(channel) / 255.0;
    return (s <= 0.04045) ? (s / 12.92) : std::pow((s + 0.055) / 1.055, 2.4);
}

double RelativeLuminance(uint32_t rgb) {
    const uint8_t r = static_cast<uint8_t>((rgb >> 16) & 0xFFu);
    const uint8_t g = static_cast<uint8_t>((rgb >> 8) & 0xFFu);
    const uint8_t b = static_cast<uint8_t>(rgb & 0xFFu);
    return 0.2126 * LinearizeSrgbChannel(r) + 0.7152 * LinearizeSrgbChannel(g) +
           0.0722 * LinearizeSrgbChannel(b);
}

double WcagContrastRatio(uint32_t rgb_a, uint32_t rgb_b) {
    const double lum_a = RelativeLuminance(rgb_a);
    const double lum_b = RelativeLuminance(rgb_b);
    const double lighter = (lum_a > lum_b) ? lum_a : lum_b;
    const double darker = (lum_a > lum_b) ? lum_b : lum_a;
    return (lighter + 0.05) / (darker + 0.05);
}

std::string EncodeUtf8(uint32_t cp) {
    std::string out;
    if (cp < 0x80u) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800u) {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp < 0x10000u) {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else {
        out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
    return out;
}

bool AllCodepointsInFont20(std::string_view text) {
    const size_t len = text.size();
    size_t i = 0;
    while (i < len) {
        const uint8_t b0 = static_cast<uint8_t>(text[i]);
        uint32_t cp = 0;
        size_t seq_len = 0;
        if (b0 < 0x80u) {
            cp = b0;
            seq_len = 1;
        } else if ((b0 & 0xE0u) == 0xC0u && i + 1 < len) {
            const uint8_t b1 = static_cast<uint8_t>(text[i + 1]);
            if ((b1 & 0xC0u) != 0x80u) {
                return false;
            }
            cp = ((b0 & 0x1Fu) << 6) | (b1 & 0x3Fu);
            seq_len = 2;
        } else if ((b0 & 0xF0u) == 0xE0u && i + 2 < len) {
            const uint8_t b1 = static_cast<uint8_t>(text[i + 1]);
            const uint8_t b2 = static_cast<uint8_t>(text[i + 2]);
            if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u) {
                return false;
            }
            cp = ((b0 & 0x0Fu) << 12) | ((b1 & 0x3Fu) << 6) | (b2 & 0x3Fu);
            seq_len = 3;
        } else if ((b0 & 0xF8u) == 0xF0u && i + 3 < len) {
            const uint8_t b1 = static_cast<uint8_t>(text[i + 1]);
            const uint8_t b2 = static_cast<uint8_t>(text[i + 2]);
            const uint8_t b3 = static_cast<uint8_t>(text[i + 3]);
            if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u || (b3 & 0xC0u) != 0x80u) {
                return false;
            }
            cp = ((b0 & 0x07u) << 18) | ((b1 & 0x3Fu) << 12) | ((b2 & 0x3Fu) << 6) |
                 (b3 & 0x3Fu);
            seq_len = 4;
        } else {
            return false;
        }
        if (!ViFont20HasGlyph(cp)) {
            return false;
        }
        i += seq_len;
    }
    return true;
}

void TestThemePaletteTokens() {
    const ThemePalette& light = GetThemePalette(ThemeMode::kLight);
    EXPECT_EQ(light.bg, 0xE9E6DCu);
    EXPECT_EQ(light.surface, 0xFFFCF3u);
    EXPECT_EQ(light.surface_alt, 0xDDECE5u);
    EXPECT_EQ(light.text, 0x17332Fu);
    EXPECT_EQ(light.text_dim, 0x405D58u);
    EXPECT_EQ(light.accent, 0x126B60u);
    EXPECT_EQ(light.shop_chip, 0x126B60u);
    EXPECT_EQ(light.on_shop, 0xFFFFFFu);
    EXPECT_EQ(light.warn, 0x995C00u);
    EXPECT_EQ(light.danger, 0xA9342Bu);
    EXPECT_EQ(light.ptt_idle, 0x126B60u);
    EXPECT_EQ(light.ptt_active, 0xB83E33u);
    EXPECT_EQ(light.ptt_offline, 0x66736Eu);
    EXPECT_EQ(light.on_offline, 0xFFFFFFu);
    EXPECT_EQ(light.line, 0xC7D3CCu);
    EXPECT_EQ(light.on_accent, 0xFFFFFFu);
    EXPECT_EQ(light.on_warn, 0xFFFFFFu);
    EXPECT_EQ(light.disabled, 0xC8CDC7u);
    EXPECT_EQ(light.disabled_text, 0x5E6863u);
    EXPECT_EQ(light.online, 0x248056u);
    EXPECT_EQ(light.agent_accent, 0x3157A4u);
    EXPECT_EQ(light.agent_bubble, 0xE7ECF8u);
    EXPECT_EQ(light.agent_chip, 0x3157A4u);
    EXPECT_EQ(light.ptt_agent, 0x365EB4u);
    EXPECT_EQ(light.on_agent, 0xFFFFFFu);

    const ThemePalette& dark = GetThemePalette(ThemeMode::kDark);
    EXPECT_EQ(dark.bg, 0x1B292Au);
    EXPECT_EQ(dark.surface, 0x273839u);
    EXPECT_EQ(dark.surface_alt, 0x304846u);
    EXPECT_EQ(dark.text, 0xF2EBDDu);
    EXPECT_EQ(dark.text_dim, 0xC1D0C8u);
    EXPECT_EQ(dark.accent, 0x74D7BBu);
    EXPECT_EQ(dark.shop_chip, 0x74D7BBu);
    EXPECT_EQ(dark.on_shop, 0x10221Fu);
    EXPECT_EQ(dark.warn, 0xF2BA5Au);
    EXPECT_EQ(dark.danger, 0xF27667u);
    EXPECT_EQ(dark.ptt_idle, 0x4AA58Fu);
    EXPECT_EQ(dark.ptt_active, 0xE36D5Fu);
    EXPECT_EQ(dark.ptt_offline, 0x526260u);
    EXPECT_EQ(dark.on_offline, 0xF2EBDDu);
    EXPECT_EQ(dark.line, 0x526764u);
    EXPECT_EQ(dark.on_accent, 0x10221Fu);
    EXPECT_EQ(dark.on_warn, 0x17251Fu);
    EXPECT_EQ(dark.disabled, 0x3C4948u);
    EXPECT_EQ(dark.disabled_text, 0xC1D0C8u);
    EXPECT_EQ(dark.online, 0x74D7BBu);
    EXPECT_EQ(dark.agent_accent, 0x91ABFFu);
    EXPECT_EQ(dark.agent_bubble, 0x2B3652u);
    EXPECT_EQ(dark.agent_chip, 0x91ABFFu);
    EXPECT_EQ(dark.ptt_agent, 0x7899F6u);
    EXPECT_EQ(dark.on_agent, 0x17233Fu);

    EXPECT_EQ(std::string_view(ThemeModeToString(ThemeMode::kLight)), "light");
    EXPECT_EQ(std::string_view(ThemeModeToString(ThemeMode::kDark)), "dark");

    // Avoid pure white / pure black canvas backgrounds (FR-007).
    EXPECT_TRUE(light.bg != 0xFFFFFFu && light.bg != 0x000000u);
    EXPECT_TRUE(dark.bg != 0xFFFFFFu && dark.bg != 0x000000u);
}

void TestThemePaletteWcagContrast() {
    const ThemePalette& light = GetThemePalette(ThemeMode::kLight);
    const ThemePalette& dark = GetThemePalette(ThemeMode::kDark);

    // Light theme primary pairs >= 4.5:1 (WCAG AA).
    EXPECT_TRUE(WcagContrastRatio(light.text, light.bg) >= 4.5);
    EXPECT_TRUE(WcagContrastRatio(light.text, light.surface) >= 4.5);
    EXPECT_TRUE(WcagContrastRatio(light.text, light.surface_alt) >= 4.5);
    EXPECT_TRUE(WcagContrastRatio(light.text_dim, light.bg) >= 4.5);
    EXPECT_TRUE(WcagContrastRatio(light.text_dim, light.surface) >= 4.5);
    EXPECT_TRUE(WcagContrastRatio(light.on_shop, light.shop_chip) >= 4.5);
    EXPECT_TRUE(WcagContrastRatio(light.on_accent, light.ptt_idle) >= 4.5);
    EXPECT_TRUE(WcagContrastRatio(light.on_accent, light.ptt_active) >= 4.5);
    EXPECT_TRUE(WcagContrastRatio(light.on_accent, light.danger) >= 4.5);

    // Light warn button: #FFFFFF on #995C00 = 5.40:1 (FR-007).
    const double light_warn_cr = WcagContrastRatio(light.on_warn, light.warn);
    EXPECT_TRUE(light_warn_cr >= 4.5);
    EXPECT_NEAR(light_warn_cr, 5.40, 0.02);

    // Offline "THỬ LẠI" label on the offline button (FR-007).
    EXPECT_TRUE(WcagContrastRatio(light.on_offline, light.ptt_offline) >= 4.5);
    EXPECT_TRUE(WcagContrastRatio(dark.on_offline, dark.ptt_offline) >= 4.5);

    // Dark theme primary pairs >= 4.5:1 (WCAG AA).
    EXPECT_TRUE(WcagContrastRatio(dark.text, dark.bg) >= 4.5);
    EXPECT_TRUE(WcagContrastRatio(dark.text, dark.surface) >= 4.5);
    EXPECT_TRUE(WcagContrastRatio(dark.text, dark.surface_alt) >= 4.5);
    EXPECT_TRUE(WcagContrastRatio(dark.text_dim, dark.bg) >= 4.5);
    EXPECT_TRUE(WcagContrastRatio(dark.text_dim, dark.surface) >= 4.5);
    EXPECT_TRUE(WcagContrastRatio(dark.on_shop, dark.shop_chip) >= 4.5);
    EXPECT_TRUE(WcagContrastRatio(dark.on_accent, dark.ptt_idle) >= 4.5);
    EXPECT_TRUE(WcagContrastRatio(dark.on_accent, dark.ptt_active) >= 4.5);
    EXPECT_TRUE(WcagContrastRatio(dark.on_accent, dark.danger) >= 4.5);

    // Dark warn button: #17251F on #F2BA5A >= 4.5:1 (~8.8:1).
    const double dark_warn_cr = WcagContrastRatio(dark.on_warn, dark.warn);
    EXPECT_TRUE(dark_warn_cr >= 4.5);
    EXPECT_TRUE(dark_warn_cr >= 8.5);
}

void TestParseStoredThemeMode() {
    EXPECT_EQ(ParseStoredThemeMode("light"), ThemeMode::kLight);
    EXPECT_EQ(ParseStoredThemeMode("dark"), ThemeMode::kDark);
    EXPECT_EQ(ParseStoredThemeMode(""), ThemeMode::kLight);
    EXPECT_EQ(ParseStoredThemeMode("DARK"), ThemeMode::kLight);
    EXPECT_EQ(ParseStoredThemeMode("Light"), ThemeMode::kLight);
    EXPECT_EQ(ParseStoredThemeMode("toggle"), ThemeMode::kLight);
    EXPECT_EQ(ParseStoredThemeMode("corrupt_value_123"), ThemeMode::kLight);
    EXPECT_EQ(ParseStoredThemeMode(std::string_view("\0dark", 5)), ThemeMode::kLight);
}

void TestApplyThemeAction() {
    const auto act_light = ParseThemeAction("light");
    const auto act_dark = ParseThemeAction("dark");
    const auto act_toggle = ParseThemeAction("toggle");
    EXPECT_TRUE(act_light.has_value() && *act_light == ThemeAction::kLight);
    EXPECT_TRUE(act_dark.has_value() && *act_dark == ThemeAction::kDark);
    EXPECT_TRUE(act_toggle.has_value() && *act_toggle == ThemeAction::kToggle);

    // Reject unknown values and wrong casing (FR-009).
    EXPECT_FALSE(ParseThemeAction("").has_value());
    EXPECT_FALSE(ParseThemeAction("DARK").has_value());
    EXPECT_FALSE(ParseThemeAction("LIGHT").has_value());
    EXPECT_FALSE(ParseThemeAction("Light").has_value());
    EXPECT_FALSE(ParseThemeAction("Toggle").has_value());
    EXPECT_FALSE(ParseThemeAction(" dark").has_value());
    EXPECT_FALSE(ParseThemeAction("dark ").has_value());
    EXPECT_FALSE(ParseThemeAction("auto").has_value());
    EXPECT_FALSE(ParseThemeAction("invalid").has_value());

    // Idempotent apply (no redundant NVS write when unchanged, FR-010).
    const ThemeApplyResult same_light = ApplyThemeAction(ThemeMode::kLight, ThemeAction::kLight);
    EXPECT_EQ(same_light.mode, ThemeMode::kLight);
    EXPECT_FALSE(same_light.changed);

    const ThemeApplyResult same_dark = ApplyThemeAction(ThemeMode::kDark, ThemeAction::kDark);
    EXPECT_EQ(same_dark.mode, ThemeMode::kDark);
    EXPECT_FALSE(same_dark.changed);

    const ThemeApplyResult to_dark = ApplyThemeAction(ThemeMode::kLight, ThemeAction::kDark);
    EXPECT_EQ(to_dark.mode, ThemeMode::kDark);
    EXPECT_TRUE(to_dark.changed);

    const ThemeApplyResult to_light = ApplyThemeAction(ThemeMode::kDark, ThemeAction::kLight);
    EXPECT_EQ(to_light.mode, ThemeMode::kLight);
    EXPECT_TRUE(to_light.changed);

    const ThemeApplyResult toggle_from_light =
        ApplyThemeAction(ThemeMode::kLight, ThemeAction::kToggle);
    EXPECT_EQ(toggle_from_light.mode, ThemeMode::kDark);
    EXPECT_TRUE(toggle_from_light.changed);

    const ThemeApplyResult toggle_from_dark =
        ApplyThemeAction(ThemeMode::kDark, ThemeAction::kToggle);
    EXPECT_EQ(toggle_from_dark.mode, ThemeMode::kLight);
    EXPECT_TRUE(toggle_from_dark.changed);

    // String helper rejects invalid input without modifying state.
    EXPECT_FALSE(ApplyThemeActionString(ThemeMode::kLight, "DARK").has_value());
    EXPECT_FALSE(ApplyThemeActionString(ThemeMode::kDark, "").has_value());
    EXPECT_FALSE(ApplyThemeActionString(ThemeMode::kDark, "invalid").has_value());

    const auto str_toggle = ApplyThemeActionString(ThemeMode::kLight, "toggle");
    EXPECT_TRUE(str_toggle.has_value());
    if (str_toggle.has_value()) {
        EXPECT_EQ(str_toggle->mode, ThemeMode::kDark);
        EXPECT_TRUE(str_toggle->changed);
    }

    const auto str_noop = ApplyThemeActionString(ThemeMode::kDark, "dark");
    EXPECT_TRUE(str_noop.has_value());
    if (str_noop.has_value()) {
        EXPECT_EQ(str_noop->mode, ThemeMode::kDark);
        EXPECT_FALSE(str_noop->changed);
    }
}

void TestViFontMetricsGlyphTable() {
    const ViFontHeader h20 = ViFontGetHeader(ViFontId::kVi20);
    EXPECT_EQ(h20.size, 20u);
    EXPECT_EQ(h20.ascent, 19u);
    EXPECT_EQ(h20.descent, 5u);
    EXPECT_EQ(h20.line_height, 24u);
    EXPECT_EQ(h20.glyph_count, 229u);
    EXPECT_EQ(ViFont20GlyphCount(), 229u);

    const ViFontHeader h38 = ViFontGetHeader(ViFontId::kVi38);
    EXPECT_EQ(h38.size, 38u);
    EXPECT_EQ(h38.glyph_count, 229u);
    EXPECT_EQ(h38.line_height, 44u);

    const ViFontHeader h72 = ViFontGetHeader(ViFontId::kDigits72);
    EXPECT_EQ(h72.size, 72u);
    EXPECT_EQ(h72.glyph_count, 11u);
    EXPECT_EQ(h72.line_height, 82u);

    // Verify every single one of the 229 font_vi_20 glyphs.
    uint32_t prev_cp = 0;
    for (uint16_t idx = 0; idx < ViFont20GlyphCount(); ++idx) {
        ViGlyphMetrics g = {};
        EXPECT_TRUE(ViFont20GlyphAt(idx, &g));
        if (idx > 0) {
            EXPECT_TRUE(g.codepoint > prev_cp);
        }
        prev_cp = g.codepoint;

        EXPECT_TRUE(ViFont20HasGlyph(g.codepoint));
        EXPECT_EQ(ViFont20GlyphAdvance(g.codepoint), g.advance);
        EXPECT_EQ(ViFontFindGlyphIndex(ViFontId::kVi20, g.codepoint), static_cast<int>(idx));

        const uint8_t* bmp = ViFontGetGlyphBitmap(ViFontId::kVi20, idx);
        if (g.width == 0 || g.height == 0) {
            EXPECT_TRUE(bmp == nullptr);
        } else {
            EXPECT_TRUE(bmp != nullptr);
        }

        // Every supported glyph in font_vi_20 must survive SanitizeForViFont unchanged.
        const std::string utf8 = EncodeUtf8(g.codepoint);
        EXPECT_EQ(SanitizeForViFont(utf8), utf8);
    }

    // Out-of-range index returns false / nullptr.
    ViGlyphMetrics dummy = {};
    EXPECT_FALSE(ViFont20GlyphAt(229u, &dummy));
    EXPECT_TRUE(ViFontGetGlyphBitmap(ViFontId::kVi20, 229u) == nullptr);

    // Spot-check real vi_glyph_t::advance values from fonts/font_vi.h.
    EXPECT_EQ(ViFont20GlyphAdvance(' '), 6u);
    EXPECT_EQ(ViFont20GlyphAdvance('\t'), 6u);
    EXPECT_EQ(ViFont20GlyphAdvance('!'), 7u);
    EXPECT_EQ(ViFont20GlyphAdvance('0'), 11u);
    EXPECT_EQ(ViFont20GlyphAdvance('A'), 14u);
    EXPECT_EQ(ViFont20GlyphAdvance(0x1EF9u), 11u);  // ỹ

    // Check measured widths for key labels ("LILY" = 43 px, "QUÁN" = 58 px).
    const uint32_t lily_w = ViFont20GlyphAdvance('L') + ViFont20GlyphAdvance('I') +
                            ViFont20GlyphAdvance('L') + ViFont20GlyphAdvance('Y');
    EXPECT_EQ(lily_w, 43u);

    const uint32_t quan_w = ViFont20GlyphAdvance('Q') + ViFont20GlyphAdvance('U') +
                            ViFont20GlyphAdvance(0x00C1u) + ViFont20GlyphAdvance('N');
    EXPECT_EQ(quan_w, 58u);

    // Unsupported codepoints must report false and 0 advance.
    const uint32_t missing_cps[] = {
        0x00B7u,   // middle dot ·
        0x2014u,   // em dash —
        0x2013u,   // en dash –
        0x2212u,   // minus −
        0x2026u,   // ellipsis …
        0x20ABu,   // dong sign ₫
        0x00D7u,   // multiplication ×
        0x2192u,   // arrow →
        0x4E2Du,   // CJK 中
        0x1F600u,  // emoji 😀
    };
    for (uint32_t cp : missing_cps) {
        EXPECT_FALSE(ViFont20HasGlyph(cp));
        EXPECT_EQ(ViFont20GlyphAdvance(cp), 0u);
    }
}

void TestSanitizeForViFont() {
    // Punctuation substitutions (FR-016).
    EXPECT_EQ(SanitizeForViFont("LILY \xC2\xB7 H\xE1\xBB\x8EI"), "LILY - H\xE1\xBB\x8EI");
    EXPECT_EQ(SanitizeForViFont("a\xE2\x80\x94" "b\xE2\x80\x93" "c\xE2\x88\x92" "d"), "a-b-c-d");
    EXPECT_EQ(SanitizeForViFont("H\xE1\xBB\x8Fi l\xE1\xBA\xA1i\xE2\x80\xA6"),
              "H\xE1\xBB\x8Fi l\xE1\xBA\xA1i...");
    EXPECT_EQ(SanitizeForViFont("\xE2\x80\x9C" "xin\xE2\x80\x9D \xC2\xAB" "ch\xC3\xA0o\xC2\xBB "
                                "\xE2\x80\x98" "b\xE1\xBA\xA1n\xE2\x80\x99"),
              "\"xin\" \"ch\xC3\xA0o\" 'b\xE1\xBA\xA1n'");
    EXPECT_EQ(SanitizeForViFont("35.000\xE2\x82\xAB 2\xC3\x97" "3"), "35.000\xC4\x91 2x3");

    // Whitespace normalization and collapsing.
    EXPECT_EQ(SanitizeForViFont("hai\t\n\xC2\xA0  \xE1\xBB\x95\r\nb\xC3\xA1nh   m\xC3\xAC"),
              "hai \xE1\xBB\x95 b\xC3\xA1nh m\xC3\xAC");

    // Unsupported codepoints (emoji, arrows, CJK) and invalid UTF-8 bytes are dropped cleanly.
    EXPECT_EQ(SanitizeForViFont("B\xC3\xA1nh \xF0\x9F\xA5\x96 m\xC3\xAC \xE2\x86\x92 \xE4\xB8\xAD"
                                "ok"),
              "B\xC3\xA1nh m\xC3\xAC ok");
    EXPECT_EQ(SanitizeForViFont(std::string("A\xFF\x80\xE1\xBB" "B", 6)), "AB");

    // Vietnamese text with double-diacritic letters survives intact with only font_vi_20 glyphs.
    const std::string vi_sample =
        "Hai \xE1\xBB\x95 b\xC3\xA1nh m\xC3\xAC ch\xE1\xBA\xA3 c\xC3\xA1 \xE1\xBA\xAC \xE1\xBB\x98 "
        "kh\xC3\xB4ng h\xC3\xA0nh, giao A2-1205, t\xE1\xBB\x95ng 70.000\xE2\x82\xAB \xE2\x80\x94 "
        "c\xE1\xBA\xA3m \xC6\xA1n\xE2\x80\xA6";
    const std::string sanitized = SanitizeForViFont(vi_sample);
    EXPECT_TRUE(AllCodepointsInFont20(sanitized));
    EXPECT_EQ(sanitized,
              "Hai \xE1\xBB\x95 b\xC3\xA1nh m\xC3\xAC ch\xE1\xBA\xA3 c\xC3\xA1 \xE1\xBA\xAC "
              "\xE1\xBB\x98 kh\xC3\xB4ng h\xC3\xA0nh, giao A2-1205, t\xE1\xBB\x95ng "
              "70.000\xC4\x91 - c\xE1\xBA\xA3m \xC6\xA1n...");
}

size_t CountUtf8Codepoints(std::string_view text) {
    size_t count = 0;
    for (unsigned char b : text) {
        if ((b & 0xC0u) != 0x80u) {
            ++count;
        }
    }
    return count;
}

uint32_t MeasureLineWidthPx(std::string_view line) {
    uint32_t width = 0;
    const size_t len = line.size();
    size_t i = 0;
    while (i < len) {
        const uint8_t b0 = static_cast<uint8_t>(line[i]);
        uint32_t cp = 0;
        size_t seq_len = 1;
        if (b0 < 0x80u) {
            cp = b0;
        } else if ((b0 & 0xE0u) == 0xC0u && i + 1 < len) {
            cp = ((b0 & 0x1Fu) << 6) | (static_cast<uint8_t>(line[i + 1]) & 0x3Fu);
            seq_len = 2;
        } else if ((b0 & 0xF0u) == 0xE0u && i + 2 < len) {
            cp = ((b0 & 0x0Fu) << 12) | ((static_cast<uint8_t>(line[i + 1]) & 0x3Fu) << 6) |
                 (static_cast<uint8_t>(line[i + 2]) & 0x3Fu);
            seq_len = 3;
        } else if ((b0 & 0xF8u) == 0xF0u && i + 3 < len) {
            cp = ((b0 & 0x07u) << 18) | ((static_cast<uint8_t>(line[i + 1]) & 0x3Fu) << 12) |
                 ((static_cast<uint8_t>(line[i + 2]) & 0x3Fu) << 6) |
                 (static_cast<uint8_t>(line[i + 3]) & 0x3Fu);
            seq_len = 4;
        }
        width += ViFont20GlyphAdvance(cp);
        i += seq_len;
    }
    return width;
}

void VerifyPagedInvariants(const PagedTextBlock& pager, uint16_t max_width_px,
                           uint8_t max_lines_per_page) {
    for (const TextPage& page : pager.pages()) {
        EXPECT_FALSE(page.text.empty());
        // Never add truncation ellipsis.
        EXPECT_TRUE(page.text.find("...") == std::string::npos);
        EXPECT_TRUE(page.text.find("\xE2\x80\xA6") == std::string::npos);

        size_t line_count = 0;
        size_t start = 0;
        size_t non_newline_chars = 0;
        while (true) {
            const size_t nl = page.text.find('\n', start);
            const std::string_view line =
                (nl == std::string::npos) ? std::string_view(page.text).substr(start)
                                          : std::string_view(page.text).substr(start, nl - start);
            ++line_count;
            EXPECT_FALSE(line.empty());
            EXPECT_TRUE(AllCodepointsInFont20(line));
            EXPECT_TRUE(MeasureLineWidthPx(line) <= max_width_px);
            non_newline_chars += CountUtf8Codepoints(line);
            if (nl == std::string::npos) {
                break;
            }
            start = nl + 1;
        }
        EXPECT_TRUE(line_count >= 1 && line_count <= max_lines_per_page);
        EXPECT_EQ(page.char_count, static_cast<uint16_t>(non_newline_chars));
        EXPECT_EQ(page.duration_ms, PagedTextBlock::ComputePageDurationMs(page.char_count));
    }
}

std::string JoinPagesWithSpaces(const PagedTextBlock& pager) {
    std::string out;
    for (const TextPage& page : pager.pages()) {
        for (char c : page.text) {
            out.push_back(c == '\n' ? ' ' : c);
        }
        out.push_back(' ');
    }
    while (!out.empty() && out.back() == ' ') {
        out.pop_back();
    }
    return out;
}

void TestPagedTextBlockEmptyAndSinglePage() {
    PagedTextBlock user_pager(176, 1);
    EXPECT_EQ(user_pager.state(), PagerState::kEmpty);
    EXPECT_TRUE(user_pager.empty());
    EXPECT_EQ(user_pager.page_count(), 0u);
    EXPECT_FALSE(user_pager.has_multiple_pages());
    EXPECT_FALSE(user_pager.should_run_timer());
    EXPECT_TRUE(user_pager.current_page() == nullptr);
    EXPECT_EQ(user_pager.FormatIndicator(), "");

    // Whitespace-only strings stay kEmpty and hide page indicator.
    EXPECT_FALSE(user_pager.SetText("   \t\n\xC2\xA0  "));
    EXPECT_EQ(user_pager.state(), PagerState::kEmpty);
    EXPECT_FALSE(user_pager.OnTap());
    EXPECT_FALSE(user_pager.OnTimerTick());

    // Short 1-line text -> kSinglePage, hides "1/1", tap and tick are no-ops.
    EXPECT_TRUE(user_pager.SetText("hai \xE1\xBB\x95 ch\xE1\xBA\xA3 c\xC3\xA1"));
    EXPECT_EQ(user_pager.state(), PagerState::kSinglePage);
    EXPECT_EQ(user_pager.page_count(), 1u);
    EXPECT_FALSE(user_pager.has_multiple_pages());
    EXPECT_FALSE(user_pager.should_run_timer());
    EXPECT_EQ(user_pager.FormatIndicator(), "");
    EXPECT_FALSE(user_pager.OnTap());
    EXPECT_FALSE(user_pager.OnTimerTick());
    VerifyPagedInvariants(user_pager, 176, 1);

    // Clearing returns to kEmpty.
    EXPECT_TRUE(user_pager.SetText("   "));
    EXPECT_EQ(user_pager.state(), PagerState::kEmpty);
    EXPECT_EQ(user_pager.page_count(), 0u);
}

void TestPagedTextBlockLongVietnameseUserAndAssistant() {
    // 120+ character Vietnamese sentence for user card (1 line/page, 176 px).
    const std::string user_text =
        "Cho anh hai \xE1\xBB\x95 b\xC3\xA1nh m\xC3\xAC ch\xE1\xBA\xA3 c\xC3\xA1 kh\xC3\xB4ng h\xC3\xA0nh, "
        "m\xE1\xBB\x99t \xE1\xBB\x95 \xE1\xBB\x91p la \xC3\xADt \xE1\xBB\x9Bt, "
        "th\xC3\xAAm hai ly tr\xC3\xA0 \xC4\x91\xC3\xA1, "
        "giao t\xE1\xBB\x9Bi t\xC3\xB2" "a Topaz A2 ph\xC3\xB2ng 1205 cho ch\xE1\xBB\x8B Hoa nh\xC3\xA9!";
    EXPECT_TRUE(CountUtf8Codepoints(user_text) >= 120u);

    PagedTextBlock user_pager(176, 1);
    EXPECT_TRUE(user_pager.SetText(user_text));
    EXPECT_EQ(user_pager.state(), PagerState::kAutoRunning);
    EXPECT_TRUE(user_pager.page_count() >= 5u);
    EXPECT_EQ(user_pager.current_page_index(), 0u);
    EXPECT_EQ(user_pager.FormatIndicator(), "1/" + std::to_string(user_pager.page_count()));
    VerifyPagedInvariants(user_pager, 176, 1);
    // Word-boundary integrity: rejoining all pages preserves every word and attached punctuation.
    EXPECT_EQ(JoinPagesWithSpaces(user_pager), user_pager.full_text());

    // 200+ character Vietnamese sentence for assistant card (2 lines/page, 176 px).
    const std::string assistant_text =
        "\xC4\x90\xC3\xA3 ghi \xC4\x91\xC6\xA1n giao Topaz A2 ph\xC3\xB2ng 1205: "
        "hai \xE1\xBB\x95 b\xC3\xA1nh m\xC3\xAC ch\xE1\xBA\xA3 c\xC3\xA1 kh\xC3\xB4ng h\xC3\xA0nh, "
        "m\xE1\xBB\x99t \xE1\xBB\x95 \xE1\xBB\x91p la \xC3\xADt \xE1\xBB\x9Bt, "
        "hai ly tr\xC3\xA0 \xC4\x91\xC3\xA1. "
        "T\xE1\xBB\x95ng ti\xE1\xBB\x81n l\xC3\xA0 95.000\xC4\x91. "
        "B\xE1\xBA\xA1n ki\xE1\xBB\x83m tra l\xE1\xBA\xA1i s\xE1\xBB\x91 l\xC6\xB0\xE1\xBB\xA3ng v\xC3\xA0 \xC4\x91\xE1\xBB\x8B" "a ch\xE1\xBB\x89 nh\xC3\xA9, "
        "n\xE1\xBA\xBFu \xC4\x91\xC3\xBAng r\xE1\xBB\x93i th\xC3\xAC n\xC3\xB3i ch\xE1\xBB\x91t \xC4\x91\xC6\xA1n \xE1\xBA\xA1?";
    EXPECT_TRUE(CountUtf8Codepoints(assistant_text) >= 200u);

    PagedTextBlock assistant_pager(176, 2);
    EXPECT_TRUE(assistant_pager.SetText(assistant_text));
    EXPECT_EQ(assistant_pager.state(), PagerState::kAutoRunning);
    EXPECT_TRUE(assistant_pager.page_count() >= 4u);
    VerifyPagedInvariants(assistant_pager, 176, 2);
    EXPECT_EQ(JoinPagesWithSpaces(assistant_pager), assistant_pager.full_text());

    // Punctuation stays attached to the preceding word (no line starts with comma/period/question).
    for (const TextPage& page : assistant_pager.pages()) {
        size_t pos = 0;
        while (true) {
            const size_t nl = page.text.find('\n', pos);
            const std::string_view line =
                (nl == std::string::npos) ? std::string_view(page.text).substr(pos)
                                          : std::string_view(page.text).substr(pos, nl - pos);
            EXPECT_FALSE(line.empty());
            EXPECT_TRUE(line[0] != ',' && line[0] != '.' && line[0] != '?' && line[0] != '!');
            if (nl == std::string::npos) {
                break;
            }
            pos = nl + 1;
        }
    }
}

void TestPagedTextBlockLongSingleWordAndCap() {
    // Single unbroken ASCII + Vietnamese word exceeding 176 px must split safely on UTF-8 codepoint boundaries.
    const std::string long_word =
        "DONHANG-TOPAZ-A2-1205-\xE1\xBA\xAC\xE1\xBB\x98\xE1\xBB\x86\xE1\xBB\xA2\xE1\xBB\xAC"
        "\xE1\xBA\xAC\xE1\xBB\x98\xE1\xBB\x86\xE1\xBB\xA2\xE1\xBB\xAC-999999999";
    EXPECT_TRUE(MeasureLineWidthPx(long_word) > 176u);

    PagedTextBlock pager(176, 1);
    EXPECT_TRUE(pager.SetText(long_word));
    EXPECT_TRUE(pager.page_count() >= 2u);
    VerifyPagedInvariants(pager, 176, 1);

    // Concatenating pages directly (no spaces added) must reconstruct the entire long word.
    std::string joined;
    for (const TextPage& p : pager.pages()) {
        joined.append(p.text);
    }
    EXPECT_EQ(joined, long_word);

    // max_input_bytes = 1024 safety cap with 3-byte Vietnamese characters straddling byte 1024.
    std::string huge;
    for (int i = 0; i < 450; ++i) {
        huge.append("\xE1\xBA\xAC");  // 3-byte 'Ậ', 450 * 3 = 1350 bytes > 1024
    }
    PagedTextBlock capped_pager(176, 2, 1024);
    EXPECT_TRUE(capped_pager.SetText(huge));
    EXPECT_TRUE(capped_pager.full_text().size() <= 1024u);
    EXPECT_TRUE(AllCodepointsInFont20(capped_pager.full_text()));
    EXPECT_EQ(capped_pager.full_text().size() % 3u, 0u);
    VerifyPagedInvariants(capped_pager, 176, 2);
}

void TestPagedTextBlockDurationFormula() {
    // clamp(1800, 4000, 900 + 55 * min(char_count, 56))
    EXPECT_EQ(PagedTextBlock::ComputePageDurationMs(0), 1800u);
    EXPECT_EQ(PagedTextBlock::ComputePageDurationMs(10), 1800u);
    EXPECT_EQ(PagedTextBlock::ComputePageDurationMs(16), 1800u);
    EXPECT_EQ(PagedTextBlock::ComputePageDurationMs(17), 1835u);
    EXPECT_EQ(PagedTextBlock::ComputePageDurationMs(30), 2550u);
    EXPECT_EQ(PagedTextBlock::ComputePageDurationMs(56), 3980u);
    EXPECT_EQ(PagedTextBlock::ComputePageDurationMs(80), 3980u);
}

void TestPagedTextBlockStateMachineAndDedup() {
    PagedTextBlock pager(176, 1);
    const std::string text =
        "Hai \xE1\xBB\x95 b\xC3\xA1nh m\xC3\xAC ch\xE1\xBA\xA3 c\xC3\xA1 kh\xC3\xB4ng h\xC3\xA0nh giao A2 1205";
    EXPECT_TRUE(pager.SetText(text));
    const size_t total = pager.page_count();
    EXPECT_TRUE(total >= 3u);
    EXPECT_EQ(pager.state(), PagerState::kAutoRunning);
    EXPECT_EQ(pager.current_page_index(), 0u);

    // Tap while kAutoRunning (even within first 500 ms) pauses on current page.
    EXPECT_TRUE(pager.OnTap());
    EXPECT_EQ(pager.state(), PagerState::kPaused);
    EXPECT_EQ(pager.current_page_index(), 0u);
    EXPECT_FALSE(pager.wrapped_to_start());
    EXPECT_FALSE(pager.should_run_timer());

    // Tap while kPaused (not wrapped, page < last) advances to page 1 and resumes auto-running.
    EXPECT_TRUE(pager.OnTap());
    EXPECT_EQ(pager.state(), PagerState::kAutoRunning);
    EXPECT_EQ(pager.current_page_index(), 1u);
    EXPECT_TRUE(pager.should_run_timer());

    // Identical SetText (even with extra whitespace) preserves current page and state (no jump).
    EXPECT_FALSE(pager.SetText("  " + text + "  "));
    EXPECT_EQ(pager.current_page_index(), 1u);
    EXPECT_EQ(pager.state(), PagerState::kAutoRunning);

    // Timer advances through to last page, then stops at kFinishedAtEnd without auto-wrapping.
    while (pager.current_page_index() + 1 < total) {
        EXPECT_TRUE(pager.OnTimerTick());
        EXPECT_EQ(pager.state(), PagerState::kAutoRunning);
    }
    EXPECT_EQ(pager.current_page_index(), total - 1);
    EXPECT_TRUE(pager.OnTimerTick());
    EXPECT_EQ(pager.state(), PagerState::kFinishedAtEnd);
    EXPECT_EQ(pager.current_page_index(), total - 1);
    EXPECT_FALSE(pager.should_run_timer());
    // Extra timer tick at kFinishedAtEnd is a no-op (never auto-wraps).
    EXPECT_FALSE(pager.OnTimerTick());
    EXPECT_EQ(pager.current_page_index(), total - 1);

    // Tap on kFinishedAtEnd wraps to page 0 in kPaused with wrapped_to_start = true.
    EXPECT_TRUE(pager.OnTap());
    EXPECT_EQ(pager.current_page_index(), 0u);
    EXPECT_EQ(pager.state(), PagerState::kPaused);
    EXPECT_TRUE(pager.wrapped_to_start());

    // Next tap after wrap starts auto-running from page 0 (does NOT skip page 0).
    EXPECT_TRUE(pager.OnTap());
    EXPECT_EQ(pager.current_page_index(), 0u);
    EXPECT_EQ(pager.state(), PagerState::kAutoRunning);
    EXPECT_FALSE(pager.wrapped_to_start());

    // Also verify pausing directly on the last page, then tapping wraps to 0 (paused), then resumes.
    while (pager.current_page_index() + 1 < total) {
        EXPECT_TRUE(pager.OnTimerTick());
    }
    EXPECT_EQ(pager.current_page_index(), total - 1);
    EXPECT_EQ(pager.state(), PagerState::kAutoRunning);
    EXPECT_TRUE(pager.OnTap());
    EXPECT_EQ(pager.state(), PagerState::kPaused);
    EXPECT_EQ(pager.current_page_index(), total - 1);
    EXPECT_FALSE(pager.wrapped_to_start());

    EXPECT_TRUE(pager.OnTap());
    EXPECT_EQ(pager.current_page_index(), 0u);
    EXPECT_EQ(pager.state(), PagerState::kPaused);
    EXPECT_TRUE(pager.wrapped_to_start());

    EXPECT_TRUE(pager.OnTap());
    EXPECT_EQ(pager.current_page_index(), 0u);
    EXPECT_EQ(pager.state(), PagerState::kAutoRunning);
    EXPECT_FALSE(pager.wrapped_to_start());

    // New content always resets to page 0 and fresh cycle.
    EXPECT_TRUE(pager.OnTimerTick());
    EXPECT_EQ(pager.current_page_index(), 1u);
    EXPECT_TRUE(pager.SetText(
        "M\xE1\xBB\x99t \xE1\xBB\x95 \xE1\xBB\x91p la v\xC3\xA0 hai ly c\xC3\xA0 ph\xC3\xAA s\xE1\xBB\xAF" "a \xC4\x91\xC3\xA1 giao A1 0802"));
    EXPECT_EQ(pager.current_page_index(), 0u);
    EXPECT_EQ(pager.state(), PagerState::kAutoRunning);
    EXPECT_FALSE(pager.wrapped_to_start());
}

void TestPrimaryButtonPriorityTable() {
    EXPECT_EQ(kHoldThresholdMs, 250u);
    EXPECT_EQ(kTouchDebounceMs, 30u);

    // Priority 1: offline overrides everything (including speaking, asking, ptt_pressed).
    {
        ButtonContextInput in;
        in.offline = true;
        in.speaking = true;
        in.device_listening = true;
        in.ptt_pressed = true;
        in.status_state = SessionUiState::kAsking;
        const PrimaryButtonSpec spec = ResolvePrimaryButton(in);
        EXPECT_EQ(spec.action, PrimaryButtonAction::kTapRetry);
        EXPECT_EQ(spec.icon, PrimaryButtonIcon::kRetry);
        EXPECT_EQ(spec.color_role, ButtonColorRole::kOffline);
        EXPECT_EQ(std::string_view(spec.label), "TH\xE1\xBB\xAC\nL\xE1\xBA\xA0I");
    }

    // Priority 2: speaking overrides asking / processing / listening / closed.
    {
        ButtonContextInput in;
        in.speaking = true;
        in.status_state = SessionUiState::kAsking;
        in.ptt_pressed = true;
        const PrimaryButtonSpec spec = ResolvePrimaryButton(in);
        EXPECT_EQ(spec.action, PrimaryButtonAction::kTapSkipTts);
        EXPECT_EQ(spec.icon, PrimaryButtonIcon::kSpeakerMute);
        EXPECT_EQ(spec.color_role, ButtonColorRole::kDanger);
        EXPECT_EQ(std::string_view(spec.label), "B\xE1\xBB\x8E\nQUA");

        // When speaking ends while still asking, button transitions cleanly to TRẢ LỜI.
        in.speaking = false;
        in.ptt_pressed = false;
        const PrimaryButtonSpec after_speak = ResolvePrimaryButton(in);
        EXPECT_EQ(after_speak.action, PrimaryButtonAction::kHoldAnswer);
        EXPECT_EQ(after_speak.icon, PrimaryButtonIcon::kMic);
        EXPECT_EQ(after_speak.color_role, ButtonColorRole::kIdle);
        EXPECT_EQ(std::string_view(after_speak.label), "TR\xE1\xBA\xA2\nL\xE1\xBB\x9CI");
    }

    // Priority 3: asking (idle vs ptt_pressed, overrides device_listening).
    {
        ButtonContextInput in;
        in.status_state = SessionUiState::kAsking;
        in.device_listening = true;
        in.ptt_pressed = false;
        const PrimaryButtonSpec idle = ResolvePrimaryButton(in);
        EXPECT_EQ(idle.action, PrimaryButtonAction::kHoldAnswer);
        EXPECT_EQ(idle.icon, PrimaryButtonIcon::kMic);
        EXPECT_EQ(idle.color_role, ButtonColorRole::kIdle);
        EXPECT_EQ(std::string_view(idle.label), "TR\xE1\xBA\xA2\nL\xE1\xBB\x9CI");

        in.ptt_pressed = true;
        const PrimaryButtonSpec active = ResolvePrimaryButton(in);
        EXPECT_EQ(active.action, PrimaryButtonAction::kHoldAnswer);
        EXPECT_EQ(active.color_role, ButtonColorRole::kActive);
    }

    // Priority 4: processing ("XỬ LÝ", warn, ignores ptt_pressed).
    {
        ButtonContextInput in;
        in.status_state = SessionUiState::kProcessing;
        in.device_listening = true;
        in.ptt_pressed = true;
        const PrimaryButtonSpec spec = ResolvePrimaryButton(in);
        EXPECT_EQ(spec.action, PrimaryButtonAction::kDisabledWait);
        EXPECT_EQ(spec.icon, PrimaryButtonIcon::kWaitDots);
        EXPECT_EQ(spec.color_role, ButtonColorRole::kWarn);
        EXPECT_EQ(std::string_view(spec.label), "X\xE1\xBB\xAC L\xC3\x9D");
    }

    // Priority 5: listening, open_order, awaiting_ok, or device_listening == true.
    const SessionUiState listen_states[] = {
        SessionUiState::kListening,
        SessionUiState::kOpenOrder,
        SessionUiState::kAwaitingOk,
    };
    for (SessionUiState st : listen_states) {
        ButtonContextInput in;
        in.status_state = st;
        in.ptt_pressed = false;
        const PrimaryButtonSpec idle = ResolvePrimaryButton(in);
        EXPECT_EQ(idle.action, PrimaryButtonAction::kHoldToTalk);
        EXPECT_EQ(idle.icon, PrimaryButtonIcon::kMic);
        EXPECT_EQ(idle.color_role, ButtonColorRole::kIdle);
        EXPECT_EQ(std::string_view(idle.label), "GI\xE1\xBB\xAE \xC4\x90\xE1\xBB\x82\nN\xC3\x93I");

        in.ptt_pressed = true;
        const PrimaryButtonSpec active = ResolvePrimaryButton(in);
        EXPECT_EQ(active.action, PrimaryButtonAction::kHoldToTalk);
        EXPECT_EQ(active.color_role, ButtonColorRole::kActive);
    }
    {
        // Local device_listening while status_state is still kClosed -> GIỮ ĐỂ NÓI.
        ButtonContextInput in;
        in.status_state = SessionUiState::kClosed;
        in.device_listening = true;
        const PrimaryButtonSpec spec = ResolvePrimaryButton(in);
        EXPECT_EQ(spec.action, PrimaryButtonAction::kHoldToTalk);
        EXPECT_EQ(spec.color_role, ButtonColorRole::kIdle);
        EXPECT_EQ(std::string_view(spec.label), "GI\xE1\xBB\xAE \xC4\x90\xE1\xBB\x82\nN\xC3\x93I");
    }

    // Priority 6: closed & online -> GỌI LILY (idle vs ptt_pressed).
    {
        ButtonContextInput in;
        in.status_state = SessionUiState::kClosed;
        const PrimaryButtonSpec idle = ResolvePrimaryButton(in);
        EXPECT_EQ(idle.action, PrimaryButtonAction::kTapCallOrHoldPtt);
        EXPECT_EQ(idle.icon, PrimaryButtonIcon::kMic);
        EXPECT_EQ(idle.color_role, ButtonColorRole::kIdle);
        EXPECT_EQ(std::string_view(idle.label), "G\xE1\xBB\x8CI\nLILY");

        in.ptt_pressed = true;
        const PrimaryButtonSpec active = ResolvePrimaryButton(in);
        EXPECT_EQ(active.action, PrimaryButtonAction::kTapCallOrHoldPtt);
        EXPECT_EQ(active.color_role, ButtonColorRole::kActive);
    }
}

void TestPrimaryButtonGesturesAndDebounce() {
    EXPECT_FALSE(IsHoldDuration(0));
    EXPECT_FALSE(IsHoldDuration(249));
    EXPECT_TRUE(IsHoldDuration(250));
    EXPECT_TRUE(IsHoldDuration(600));

    // Tap retry & skip_tts trigger immediately on press and reject bounce < 30 ms.
    {
        PrimaryButtonGesture g;
        EXPECT_EQ(g.OnPress(PrimaryButtonAction::kTapRetry, 1000),
                  PrimaryGestureCommand::kTriggerRetry);
        EXPECT_FALSE(g.is_pressed());
        EXPECT_EQ(g.OnPress(PrimaryButtonAction::kTapRetry, 1020), PrimaryGestureCommand::kNone);
        EXPECT_EQ(g.OnPress(PrimaryButtonAction::kTapRetry, 1029), PrimaryGestureCommand::kNone);
        EXPECT_EQ(g.OnPress(PrimaryButtonAction::kTapRetry, 1030),
                  PrimaryGestureCommand::kTriggerRetry);
        EXPECT_EQ(g.OnRelease(1040), PrimaryGestureCommand::kNone);

        EXPECT_EQ(g.OnPress(PrimaryButtonAction::kTapSkipTts, 2000),
                  PrimaryGestureCommand::kTriggerSkipTts);
        EXPECT_FALSE(g.is_pressed());
        EXPECT_EQ(g.OnPress(PrimaryButtonAction::kTapSkipTts, 2015), PrimaryGestureCommand::kNone);
        EXPECT_EQ(g.OnPress(PrimaryButtonAction::kTapSkipTts, 2030),
                  PrimaryGestureCommand::kTriggerSkipTts);
    }

    // kDisabledWait ("XỬ LÝ") ignores all presses and releases.
    {
        PrimaryButtonGesture g;
        EXPECT_EQ(g.OnPress(PrimaryButtonAction::kDisabledWait, 1000), PrimaryGestureCommand::kNone);
        EXPECT_FALSE(g.is_pressed());
        EXPECT_FALSE(g.is_hold_active());
        EXPECT_EQ(g.OnRelease(1100), PrimaryGestureCommand::kNone);
        EXPECT_EQ(g.OnPressLost(1200), PrimaryGestureCommand::kNone);
    }

    // kTapCallOrHoldPtt: tap < 250 ms triggers tap call; hold >= 250 ms triggers hold PTT.
    {
        PrimaryButtonGesture g;
        EXPECT_EQ(g.OnPress(PrimaryButtonAction::kTapCallOrHoldPtt, 1000),
                  PrimaryGestureCommand::kArmHoldTimer);
        EXPECT_TRUE(g.is_pressed());
        EXPECT_FALSE(g.is_hold_active());
        EXPECT_EQ(g.OnRelease(1249), PrimaryGestureCommand::kTriggerTapCall);
        EXPECT_FALSE(g.is_pressed());

        // Bounce press within 30 ms of release is rejected.
        EXPECT_EQ(g.OnPress(PrimaryButtonAction::kTapCallOrHoldPtt, 1265),
                  PrimaryGestureCommand::kNone);
        EXPECT_FALSE(g.is_pressed());

        // Press after >= 30 ms and hold >= 250 ms -> promoted by hold timer, ended on release.
        EXPECT_EQ(g.OnPress(PrimaryButtonAction::kTapCallOrHoldPtt, 1300),
                  PrimaryGestureCommand::kArmHoldTimer);
        EXPECT_EQ(g.OnHoldTimer(1549), PrimaryGestureCommand::kNone);
        EXPECT_FALSE(g.is_hold_active());
        EXPECT_EQ(g.OnHoldTimer(1550), PrimaryGestureCommand::kBeginHold);
        EXPECT_TRUE(g.is_pressed());
        EXPECT_TRUE(g.is_hold_active());
        EXPECT_EQ(g.OnRelease(1900), PrimaryGestureCommand::kEndHold);
        EXPECT_FALSE(g.is_pressed());
        EXPECT_FALSE(g.is_hold_active());

        // PRESS_LOST during <250 ms pending hold cancels cleanly without calling or sticking.
        EXPECT_EQ(g.OnPress(PrimaryButtonAction::kTapCallOrHoldPtt, 2000),
                  PrimaryGestureCommand::kArmHoldTimer);
        EXPECT_TRUE(g.is_pressed());
        EXPECT_EQ(g.OnPressLost(2100), PrimaryGestureCommand::kCancelPendingHold);
        EXPECT_FALSE(g.is_pressed());
        EXPECT_FALSE(g.is_hold_active());

        // PRESS_LOST after hold promoted ends hold cleanly and clears ptt_pressed.
        EXPECT_EQ(g.OnPress(PrimaryButtonAction::kTapCallOrHoldPtt, 3000),
                  PrimaryGestureCommand::kArmHoldTimer);
        EXPECT_EQ(g.OnHoldTimer(3250), PrimaryGestureCommand::kBeginHold);
        EXPECT_EQ(g.OnPressLost(3500), PrimaryGestureCommand::kEndHold);
        EXPECT_FALSE(g.is_pressed());
        EXPECT_FALSE(g.is_hold_active());
    }

    // kHoldToTalk and kHoldAnswer: immediate hold begin, release/PRESS_LOST cleanly ends hold.
    {
        PrimaryButtonGesture g;
        EXPECT_EQ(g.OnPress(PrimaryButtonAction::kHoldToTalk, 1000),
                  PrimaryGestureCommand::kBeginHold);
        EXPECT_TRUE(g.is_pressed());
        EXPECT_TRUE(g.is_hold_active());
        EXPECT_EQ(g.active_action(), PrimaryButtonAction::kHoldToTalk);
        // Duplicate press while already held is ignored.
        EXPECT_EQ(g.OnPress(PrimaryButtonAction::kHoldToTalk, 1050), PrimaryGestureCommand::kNone);
        EXPECT_EQ(g.OnRelease(1400), PrimaryGestureCommand::kEndHold);
        EXPECT_FALSE(g.is_pressed());
        EXPECT_FALSE(g.is_hold_active());

        // Bounce < 30 ms after release ignored; >= 30 ms accepted; PRESS_LOST ends cleanly.
        EXPECT_EQ(g.OnPress(PrimaryButtonAction::kHoldAnswer, 1420), PrimaryGestureCommand::kNone);
        EXPECT_EQ(g.OnPress(PrimaryButtonAction::kHoldAnswer, 1430),
                  PrimaryGestureCommand::kBeginHold);
        EXPECT_EQ(g.active_action(), PrimaryButtonAction::kHoldAnswer);
        EXPECT_TRUE(g.is_pressed());
        EXPECT_EQ(g.OnPressLost(1700), PrimaryGestureCommand::kEndHold);
        EXPECT_FALSE(g.is_pressed());
        EXPECT_FALSE(g.is_hold_active());
    }
}

}  // namespace

int main() {
    TestThemePaletteTokens();
    TestThemePaletteWcagContrast();
    TestParseStoredThemeMode();
    TestApplyThemeAction();
    TestViFontMetricsGlyphTable();
    TestSanitizeForViFont();
    TestPagedTextBlockEmptyAndSinglePage();
    TestPagedTextBlockLongVietnameseUserAndAssistant();
    TestPagedTextBlockLongSingleWordAndCap();
    TestPagedTextBlockDurationFormula();
    TestPagedTextBlockStateMachineAndDedup();
    TestPrimaryButtonPriorityTable();
    TestPrimaryButtonGesturesAndDebounce();

    if (g_failures > 0) {
        std::cerr << g_failures << " assertion(s) failed.\n";
        return 1;
    }
    std::cout << "All screen_logic_test checks passed.\n";
    return 0;
}
