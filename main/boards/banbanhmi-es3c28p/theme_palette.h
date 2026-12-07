#ifndef BANBANHMI_ES3C28P_THEME_PALETTE_H
#define BANBANHMI_ES3C28P_THEME_PALETTE_H

#include <cstdint>
#include <optional>
#include <string_view>

enum class ThemeMode : uint8_t {
    kLight = 0,
    kDark = 1,
};

enum class ThemeAction : uint8_t {
    kLight,
    kDark,
    kToggle,
};

struct ThemeApplyResult {
    ThemeMode mode;
    bool changed;
};

struct ThemePalette {
    uint32_t bg;
    uint32_t surface;
    uint32_t surface_alt;
    uint32_t text;
    uint32_t text_dim;
    uint32_t accent;
    uint32_t shop_chip;
    uint32_t on_shop;
    uint32_t warn;
    uint32_t danger;
    uint32_t ptt_idle;
    uint32_t ptt_active;
    uint32_t ptt_offline;
    // Label on the offline button ("THỬ LẠI"), >= 4.5:1 against ptt_offline (FR-007).
    uint32_t on_offline;
    uint32_t line;
    uint32_t on_accent;
    uint32_t on_warn;
    uint32_t disabled;
    uint32_t disabled_text;
    uint32_t online;
    // Reserved tokens for spec 021 (unused in spec 019, 0 dynamic RAM).
    uint32_t agent_accent;
    uint32_t agent_bubble;
    uint32_t agent_chip;
    uint32_t ptt_agent;
    uint32_t on_agent;
};

// Returns the immutable palette for the requested theme mode.
const ThemePalette& GetThemePalette(ThemeMode mode);

// Returns "light" or "dark".
const char* ThemeModeToString(ThemeMode mode);

// Parses a stored NVS theme value; only exact "dark" yields kDark, everything else falls back to kLight.
ThemeMode ParseStoredThemeMode(std::string_view stored);

// Strictly parses an external theme command ("light", "dark", or "toggle").
std::optional<ThemeAction> ParseThemeAction(std::string_view raw);

// Applies a validated theme action idempotently; changed is false when the target equals current.
ThemeApplyResult ApplyThemeAction(ThemeMode current, ThemeAction action);

// Parses and applies a raw theme command string; returns std::nullopt when invalid.
std::optional<ThemeApplyResult> ApplyThemeActionString(ThemeMode current,
                                                       std::string_view raw_action);

#endif  // BANBANHMI_ES3C28P_THEME_PALETTE_H
