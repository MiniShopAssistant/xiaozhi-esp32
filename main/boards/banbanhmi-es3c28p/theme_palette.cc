#include "theme_palette.h"

namespace {

constexpr ThemePalette kLightPalette = {
    .bg = 0xE9E6DCu,
    .surface = 0xFFFCF3u,
    .surface_alt = 0xDDECE5u,
    .text = 0x17332Fu,
    .text_dim = 0x405D58u,
    .accent = 0x126B60u,
    .shop_chip = 0x126B60u,
    .on_shop = 0xFFFFFFu,
    .warn = 0x995C00u,
    .danger = 0xA9342Bu,
    .ptt_idle = 0x126B60u,
    .ptt_active = 0xB83E33u,
    .ptt_offline = 0x66736Eu,
    .on_offline = 0xFFFFFFu,
    .line = 0xC7D3CCu,
    .on_accent = 0xFFFFFFu,
    .on_warn = 0xFFFFFFu,
    .disabled = 0xC8CDC7u,
    .disabled_text = 0x5E6863u,
    .online = 0x248056u,
    .agent_accent = 0x3157A4u,
    .agent_bubble = 0xE7ECF8u,
    .agent_chip = 0x3157A4u,
    .ptt_agent = 0x365EB4u,
    .on_agent = 0xFFFFFFu,
};

constexpr ThemePalette kDarkPalette = {
    .bg = 0x1B292Au,
    .surface = 0x273839u,
    .surface_alt = 0x304846u,
    .text = 0xF2EBDDu,
    .text_dim = 0xC1D0C8u,
    .accent = 0x74D7BBu,
    .shop_chip = 0x74D7BBu,
    .on_shop = 0x10221Fu,
    .warn = 0xF2BA5Au,
    .danger = 0xF27667u,
    .ptt_idle = 0x4AA58Fu,
    .ptt_active = 0xE36D5Fu,
    .ptt_offline = 0x526260u,
    .on_offline = 0xF2EBDDu,
    .line = 0x526764u,
    .on_accent = 0x10221Fu,
    .on_warn = 0x17251Fu,
    .disabled = 0x3C4948u,
    .disabled_text = 0xC1D0C8u,
    .online = 0x74D7BBu,
    .agent_accent = 0x91ABFFu,
    .agent_bubble = 0x2B3652u,
    .agent_chip = 0x91ABFFu,
    .ptt_agent = 0x7899F6u,
    .on_agent = 0x17233Fu,
};

}  // namespace

const ThemePalette& GetThemePalette(ThemeMode mode) {
    return (mode == ThemeMode::kDark) ? kDarkPalette : kLightPalette;
}

const char* ThemeModeToString(ThemeMode mode) {
    return (mode == ThemeMode::kDark) ? "dark" : "light";
}

ThemeMode ParseStoredThemeMode(std::string_view stored) {
    return (stored == "dark") ? ThemeMode::kDark : ThemeMode::kLight;
}

std::optional<ThemeAction> ParseThemeAction(std::string_view raw) {
    if (raw == "light") {
        return ThemeAction::kLight;
    }
    if (raw == "dark") {
        return ThemeAction::kDark;
    }
    if (raw == "toggle") {
        return ThemeAction::kToggle;
    }
    return std::nullopt;
}

ThemeApplyResult ApplyThemeAction(ThemeMode current, ThemeAction action) {
    ThemeMode next = current;
    switch (action) {
        case ThemeAction::kLight:
            next = ThemeMode::kLight;
            break;
        case ThemeAction::kDark:
            next = ThemeMode::kDark;
            break;
        case ThemeAction::kToggle:
            next = (current == ThemeMode::kLight) ? ThemeMode::kDark : ThemeMode::kLight;
            break;
    }
    return ThemeApplyResult{
        .mode = next,
        .changed = (next != current),
    };
}

std::optional<ThemeApplyResult> ApplyThemeActionString(ThemeMode current,
                                                       std::string_view raw_action) {
    const auto action = ParseThemeAction(raw_action);
    if (!action.has_value()) {
        return std::nullopt;
    }
    return ApplyThemeAction(current, *action);
}
