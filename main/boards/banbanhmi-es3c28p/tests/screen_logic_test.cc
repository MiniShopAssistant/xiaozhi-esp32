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
    EXPECT_EQ(light.ptt_offline, 0x778681u);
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

}  // namespace

int main() {
    TestThemePaletteTokens();
    TestThemePaletteWcagContrast();
    TestParseStoredThemeMode();
    TestApplyThemeAction();
    TestViFontMetricsGlyphTable();
    TestSanitizeForViFont();

    if (g_failures > 0) {
        std::cerr << g_failures << " assertion(s) failed.\n";
        return 1;
    }
    std::cout << "All screen_logic_test checks passed.\n";
    return 0;
}
