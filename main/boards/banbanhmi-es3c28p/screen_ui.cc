#include "screen_ui.h"

#include "vi_font_metrics.h"
#include "vi_lv_font.h"

#include <esp_timer.h>

#include <cstdio>
#include <cstring>
#include <string>

namespace {

// Exact layout constants from specs/019-board-screen-ui/data-model.md §2 and actions/SPEC.md.
constexpr int kHeaderHeight = 40;
constexpr int kAgentX = 8;
constexpr int kAgentY = 5;
constexpr int kAgentW = 84;
constexpr int kAgentH = 28;

constexpr int kModeChipX = 96;
constexpr int kModeChipY = 4;
constexpr int kModeChipW = 76;
constexpr int kModeChipH = 32;

constexpr int kThemeHitX = 176;
constexpr int kThemeHitY = 0;
constexpr int kThemeHitW = 64;
constexpr int kThemeHitH = 40;
constexpr int kThemeChipLocalX = 4;  // screen x = 180 (8 px gap after mode_chip_ at x=172)
constexpr int kThemeChipLocalY = 4;  // screen y = 4
constexpr int kThemeChipW = 56;
constexpr int kThemeChipH = 32;
constexpr int kThemeIconBoxSize = 20;

// Centered vertically in the 40 px header ((40 - 8) / 2 = 16);
// intentional adjustment from 288,12,8,8 in docs/design/board-screen/SPEC.md:14.
constexpr int kOnlineDotX = 288;
constexpr int kOnlineDotY = 16;
constexpr int kOnlineDotSize = 8;

constexpr int kCardX = 10;
constexpr int kCardW = 194;
constexpr int kCardRadius = 10;
constexpr int kCardStripeW = 4;
constexpr int kCardTextX = 10;  // 4 px stripe + 6 px left padding

constexpr int kUserCardY = 44;
constexpr int kUserCardH = 50;
constexpr int kUserRoleY = 1;
constexpr int kUserTextY = 25;
constexpr int kUserTextMaxH = 24;  // 1 line of kViFont20

constexpr int kAssistantCardY = 100;
constexpr int kAssistantCardH = 78;
constexpr int kAssistantRoleY = 2;
constexpr int kAssistantTextY = 28;
constexpr int kAssistantTextMaxH = 48;  // 2 lines of kViFont20
// "LILY" measured width = 43 px in font_vi_20; 3 px gap on each side of the 4x4 dot.
constexpr int kLilyWidthPx = 43;
constexpr int kDotGapPx = 3;
constexpr int kInlineDotSize = 4;
constexpr int kAskDotX = kCardTextX + kLilyWidthPx + kDotGapPx;  // 56
constexpr int kAskDotY = kAssistantRoleY + 10;                   // 12 (vertical center of 24 px line)
constexpr int kAskLabelX = kAskDotX + kInlineDotSize + kDotGapPx;  // 63

constexpr int kOrderCardY = 184;
constexpr int kOrderCardH = 52;
constexpr int kOrderTextY = 14;  // (52 - 24) / 2
// "ĐƠN MỞ" measured width = 85 px in font_vi_20; 85 + 3 + 4 + 3 + 79 ("120 giây") = 174 <= 176 px.
constexpr int kDonMoWidthPx = 85;
constexpr int kOrderDotX = kCardTextX + kDonMoWidthPx + kDotGapPx;      // 98
constexpr int kOrderDotY = (kOrderCardH - kInlineDotSize) / 2;          // 24
constexpr int kOrderCountdownX = kOrderDotX + kInlineDotSize + kDotGapPx;  // 105

constexpr int kPrimaryBtnX = 220;
constexpr int kPrimaryBtnY = 76;
constexpr int kPrimaryBtnSize = 88;
constexpr int kPrimaryIconSize = 16;
constexpr int kPrimaryIconTwoLineY = 12;
constexpr int kPrimaryLabelTwoLineY = 32;
constexpr int kPrimaryIconOneLineY = 20;
constexpr int kPrimaryLabelOneLineY = 44;

constexpr int kSecondaryBtnX = 234;
constexpr int kSecondaryBtnY = 178;
constexpr int kSecondaryBtnW = 84;
constexpr int kSecondaryBtnH = 50;
constexpr int kSecondaryBtnRadius = 12;
constexpr int kSecondaryDashW = 16;
constexpr int kSecondaryDashH = 3;

std::string NormalizeForCompare(std::string_view input) {
    std::string s = SanitizeForViFont(input);
    size_t start = 0;
    while (start < s.size() && s[start] == ' ') {
        ++start;
    }
    size_t end = s.size();
    while (end > start && s[end - 1] == ' ') {
        --end;
    }
    if (start == 0 && end == s.size()) {
        return s;
    }
    return s.substr(start, end - start);
}

}  // namespace

ScreenUi::ScreenUi()
    : user_pager_(kCardTextWidthPx, 1, PagedTextBlock::kDefaultMaxInputBytes),
      assistant_pager_(kCardTextWidthPx, 2, PagedTextBlock::kDefaultMaxInputBytes) {}

ScreenUi::~ScreenUi() {
    Deinit();
}

void ScreenUi::InitPlainBox(lv_obj_t* obj, int w, int h) {
    lv_obj_set_size(obj, w, h);
    lv_obj_set_style_radius(obj, 0, 0);
    lv_obj_set_style_border_width(obj, 0, 0);
    lv_obj_set_style_outline_width(obj, 0, 0);
    lv_obj_set_style_shadow_width(obj, 0, 0);
    lv_obj_set_style_pad_all(obj, 0, 0);
    lv_obj_set_scrollbar_mode(obj, LV_SCROLLBAR_MODE_OFF);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_CLICKABLE);
}

void ScreenUi::SetObjVisible(lv_obj_t* obj, bool visible) {
    if (obj == nullptr) {
        return;
    }
    if (visible) {
        lv_obj_remove_flag(obj, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
    }
}

bool ScreenUi::AcceptDebouncedTap(int64_t& last_tap_us) {
    const int64_t now_us = esp_timer_get_time();
    if (last_tap_us > 0 && (now_us - last_tap_us) < kTouchDebounceUs) {
        return false;
    }
    last_tap_us = now_us;
    return true;
}

void ScreenUi::Init(lv_obj_t* parent, const ScreenUiCallbacks& callbacks, ThemeMode initial_theme) {
    callbacks_ = callbacks;
    theme_mode_ = initial_theme;

    status_root_ = lv_obj_create(parent);
    InitPlainBox(status_root_, kScreenWidth, kScreenHeight);
    lv_obj_set_pos(status_root_, 0, 0);
    lv_obj_set_style_bg_opa(status_root_, LV_OPA_COVER, 0);

    BuildHeader(callbacks);
    BuildLeftCards();
    BuildRightColumn();

    // Persistent paused timers so page transitions and primary holds never allocate/free lv_timer_t.
    user_pager_timer_ = lv_timer_create(UserPagerTimerCb, PagedTextBlock::kMinPageDurationMs, this);
    lv_timer_pause(user_pager_timer_);
    assistant_pager_timer_ =
        lv_timer_create(AssistantPagerTimerCb, PagedTextBlock::kMinPageDurationMs, this);
    lv_timer_pause(assistant_pager_timer_);
    primary_hold_timer_ = lv_timer_create(PrimaryHoldTimerCb, kHoldThresholdMs, this);
    lv_timer_pause(primary_hold_timer_);

    lv_obj_move_foreground(status_root_);
    ApplyTheme(theme_mode_);
    UpdateVisualState(visual_state_);
}

void ScreenUi::Deinit() {
    if (user_pager_timer_ != nullptr) {
        lv_timer_delete(user_pager_timer_);
        user_pager_timer_ = nullptr;
    }
    if (assistant_pager_timer_ != nullptr) {
        lv_timer_delete(assistant_pager_timer_);
        assistant_pager_timer_ = nullptr;
    }
    if (primary_hold_timer_ != nullptr) {
        lv_timer_delete(primary_hold_timer_);
        primary_hold_timer_ = nullptr;
    }
}

void ScreenUi::BuildHeader(const ScreenUiCallbacks& callbacks) {
    header_bar_ = lv_obj_create(status_root_);
    InitPlainBox(header_bar_, kScreenWidth, kHeaderHeight);
    lv_obj_set_pos(header_bar_, 0, 0);
    lv_obj_set_style_bg_opa(header_bar_, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(header_bar_, 1, 0);
    lv_obj_set_style_border_side(header_bar_, LV_BORDER_SIDE_BOTTOM, 0);

    agent_label_ = lv_label_create(header_bar_);
    lv_obj_set_pos(agent_label_, kAgentX, kAgentY);
    lv_obj_set_size(agent_label_, kAgentW, kAgentH);
    lv_label_set_text(agent_label_, "LILY");
    lv_obj_set_style_text_font(agent_label_, &kViFont20, 0);
    lv_obj_set_style_text_align(agent_label_, LV_TEXT_ALIGN_LEFT, 0);
    lv_label_set_long_mode(agent_label_, LV_LABEL_LONG_MODE_CLIP);
    lv_obj_remove_flag(agent_label_, LV_OBJ_FLAG_CLICKABLE);

    // Static shop mode chip (spec 019: non-clickable; reserved for spec 021).
    mode_chip_ = lv_obj_create(header_bar_);
    InitPlainBox(mode_chip_, kModeChipW, kModeChipH);
    lv_obj_set_pos(mode_chip_, kModeChipX, kModeChipY);
    lv_obj_set_style_radius(mode_chip_, kCardRadius, 0);
    lv_obj_set_style_bg_opa(mode_chip_, LV_OPA_COVER, 0);

    mode_label_ = lv_label_create(mode_chip_);
    lv_label_set_text(mode_label_, "QUÁN");
    lv_obj_set_style_text_font(mode_label_, &kViFont20, 0);
    lv_obj_set_style_text_align(mode_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(mode_label_);
    lv_obj_remove_flag(mode_label_, LV_OBJ_FLAG_CLICKABLE);

    // Theme chip hitbox (176, 0, 64, 40) containing the visible chip (180, 4, 56, 32).
    theme_hit_ = lv_obj_create(header_bar_);
    InitPlainBox(theme_hit_, kThemeHitW, kThemeHitH);
    lv_obj_set_pos(theme_hit_, kThemeHitX, kThemeHitY);
    lv_obj_set_style_bg_opa(theme_hit_, LV_OPA_TRANSP, 0);
    if (callbacks.on_theme_tap != nullptr) {
        lv_obj_add_flag(theme_hit_, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(theme_hit_, ThemeTapCb, LV_EVENT_CLICKED, this);
    }

    theme_chip_ = lv_obj_create(theme_hit_);
    InitPlainBox(theme_chip_, kThemeChipW, kThemeChipH);
    lv_obj_set_pos(theme_chip_, kThemeChipLocalX, kThemeChipLocalY);
    lv_obj_set_style_radius(theme_chip_, kCardRadius, 0);
    lv_obj_set_style_bg_opa(theme_chip_, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(theme_chip_, 1, 0);
    lv_obj_set_style_border_side(theme_chip_, LV_BORDER_SIDE_FULL, 0);
    lv_obj_set_style_clip_corner(theme_chip_, true, 0);

    BuildThemeIcon();

    online_dot_ = lv_obj_create(header_bar_);
    InitPlainBox(online_dot_, kOnlineDotSize, kOnlineDotSize);
    lv_obj_set_pos(online_dot_, kOnlineDotX, kOnlineDotY);
    lv_obj_set_style_radius(online_dot_, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(online_dot_, LV_OPA_COVER, 0);
}

void ScreenUi::BuildThemeIcon() {
    // Monochrome geometric sun/moon inside a 20x20 box centered at screen (208, 20),
    // leaving 6 px vertical clearance inside the 32 px chip (no stray top border, FR-004).
    theme_icon_box_ = lv_obj_create(theme_chip_);
    InitPlainBox(theme_icon_box_, kThemeIconBoxSize, kThemeIconBoxSize);
    lv_obj_set_style_bg_opa(theme_icon_box_, LV_OPA_TRANSP, 0);
    lv_obj_center(theme_icon_box_);

    // Sun icon (shown on light theme): 8x8 disk + 8 detached rays centered in 20x20 box
    // (docs/design/board-screen/SPEC.md:161, FR-004).
    sun_core_ = lv_obj_create(theme_icon_box_);
    InitPlainBox(sun_core_, 8, 8);
    lv_obj_set_style_radius(sun_core_, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(sun_core_, LV_OPA_COVER, 0);
    lv_obj_center(sun_core_);

    struct RaySpec {
        int w;
        int h;
        int dx;
        int dy;
    };
    static constexpr RaySpec kRays[8] = {
        {2, 3, 0, -7},   // north
        {2, 3, 0, 7},    // south
        {3, 2, -7, 0},   // west
        {3, 2, 7, 0},    // east
        {2, 2, -5, -5},  // north-west
        {2, 2, 5, -5},   // north-east
        {2, 2, -5, 5},   // south-west
        {2, 2, 5, 5},    // south-east
    };
    for (int i = 0; i < 8; ++i) {
        sun_rays_[i] = lv_obj_create(theme_icon_box_);
        InitPlainBox(sun_rays_[i], kRays[i].w, kRays[i].h);
        lv_obj_set_style_radius(sun_rays_[i], 1, 0);
        lv_obj_set_style_bg_opa(sun_rays_[i], LV_OPA_COVER, 0);
        lv_obj_align(sun_rays_[i], LV_ALIGN_CENTER, kRays[i].dx, kRays[i].dy);
    }

    // Crescent moon icon: filled circle masked by an offset surface-colored cutout circle.
    moon_body_ = lv_obj_create(theme_icon_box_);
    InitPlainBox(moon_body_, 14, 14);
    lv_obj_set_style_radius(moon_body_, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(moon_body_, LV_OPA_COVER, 0);
    lv_obj_align(moon_body_, LV_ALIGN_CENTER, -1, 0);

    moon_cutout_ = lv_obj_create(theme_icon_box_);
    InitPlainBox(moon_cutout_, 12, 12);
    lv_obj_set_style_radius(moon_cutout_, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(moon_cutout_, LV_OPA_COVER, 0);
    lv_obj_align(moon_cutout_, LV_ALIGN_CENTER, 3, -2);
}

void ScreenUi::BuildLeftCards() {
    // 1. User utterance card ("BẠN"): 10, 44, 194, 50.
    // Uses outline_width=1 instead of border_width=1 so full 50 px inner height remains available
    // for double-diacritic Vietnamese capitals (e.g. Ậ, Ộ).
    user_card_ = lv_obj_create(status_root_);
    InitPlainBox(user_card_, kCardW, kUserCardH);
    lv_obj_set_pos(user_card_, kCardX, kUserCardY);
    lv_obj_set_style_radius(user_card_, kCardRadius, 0);
    lv_obj_set_style_bg_opa(user_card_, LV_OPA_COVER, 0);
    lv_obj_set_style_outline_width(user_card_, 1, 0);
    lv_obj_set_style_outline_opa(user_card_, LV_OPA_COVER, 0);
    lv_obj_set_style_outline_pad(user_card_, 0, 0);
    lv_obj_set_style_clip_corner(user_card_, true, 0);
    lv_obj_add_flag(user_card_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(user_card_, UserCardTapCb, LV_EVENT_PRESSED, this);

    user_stripe_ = lv_obj_create(user_card_);
    InitPlainBox(user_stripe_, kCardStripeW, kUserCardH);
    lv_obj_set_pos(user_stripe_, 0, 0);
    lv_obj_set_style_bg_opa(user_stripe_, LV_OPA_COVER, 0);

    user_role_label_ = lv_label_create(user_card_);
    lv_label_set_text(user_role_label_, "BẠN");
    lv_obj_set_pos(user_role_label_, kCardTextX, kUserRoleY);
    lv_obj_set_style_text_font(user_role_label_, &kViFont20, 0);
    lv_obj_remove_flag(user_role_label_, LV_OBJ_FLAG_CLICKABLE);

    user_page_label_ = lv_label_create(user_card_);
    lv_label_set_text(user_page_label_, "");
    lv_obj_set_style_text_font(user_page_label_, &kViFont20, 0);
    lv_obj_set_style_text_align(user_page_label_, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_align(user_page_label_, LV_ALIGN_TOP_RIGHT, -6, kUserRoleY);
    lv_obj_remove_flag(user_page_label_, LV_OBJ_FLAG_CLICKABLE);

    user_text_label_ = lv_label_create(user_card_);
    lv_obj_set_pos(user_text_label_, kCardTextX, kUserTextY);
    lv_obj_set_size(user_text_label_, kCardTextWidthPx, kUserTextMaxH);
    lv_obj_set_style_text_font(user_text_label_, &kViFont20, 0);
    lv_obj_set_style_text_align(user_text_label_, LV_TEXT_ALIGN_LEFT, 0);
    lv_label_set_long_mode(user_text_label_, LV_LABEL_LONG_MODE_CLIP);
    lv_obj_remove_flag(user_text_label_, LV_OBJ_FLAG_CLICKABLE);

    // 2. Assistant reply card ("LILY" / "LILY · HỎI"): 10, 100, 194, 78.
    assistant_card_ = lv_obj_create(status_root_);
    InitPlainBox(assistant_card_, kCardW, kAssistantCardH);
    lv_obj_set_pos(assistant_card_, kCardX, kAssistantCardY);
    lv_obj_set_style_radius(assistant_card_, kCardRadius, 0);
    lv_obj_set_style_bg_opa(assistant_card_, LV_OPA_COVER, 0);
    lv_obj_set_style_outline_width(assistant_card_, 1, 0);
    lv_obj_set_style_outline_opa(assistant_card_, LV_OPA_COVER, 0);
    lv_obj_set_style_outline_pad(assistant_card_, 0, 0);
    lv_obj_set_style_clip_corner(assistant_card_, true, 0);
    lv_obj_add_flag(assistant_card_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(assistant_card_, AssistantCardTapCb, LV_EVENT_PRESSED, this);

    assistant_stripe_ = lv_obj_create(assistant_card_);
    InitPlainBox(assistant_stripe_, kCardStripeW, kAssistantCardH);
    lv_obj_set_pos(assistant_stripe_, 0, 0);
    lv_obj_set_style_bg_opa(assistant_stripe_, LV_OPA_COVER, 0);

    assistant_role_label_ = lv_label_create(assistant_card_);
    lv_label_set_text(assistant_role_label_, "LILY");
    lv_obj_set_pos(assistant_role_label_, kCardTextX, kAssistantRoleY);
    lv_obj_set_style_text_font(assistant_role_label_, &kViFont20, 0);
    lv_obj_remove_flag(assistant_role_label_, LV_OBJ_FLAG_CLICKABLE);

    assistant_ask_dot_ = lv_obj_create(assistant_card_);
    InitPlainBox(assistant_ask_dot_, kInlineDotSize, kInlineDotSize);
    lv_obj_set_pos(assistant_ask_dot_, kAskDotX, kAskDotY);
    lv_obj_set_style_radius(assistant_ask_dot_, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(assistant_ask_dot_, LV_OPA_COVER, 0);

    assistant_ask_label_ = lv_label_create(assistant_card_);
    lv_label_set_text(assistant_ask_label_, "HỎI");
    lv_obj_set_pos(assistant_ask_label_, kAskLabelX, kAssistantRoleY);
    lv_obj_set_style_text_font(assistant_ask_label_, &kViFont20, 0);
    lv_obj_remove_flag(assistant_ask_label_, LV_OBJ_FLAG_CLICKABLE);

    assistant_page_label_ = lv_label_create(assistant_card_);
    lv_label_set_text(assistant_page_label_, "");
    lv_obj_set_style_text_font(assistant_page_label_, &kViFont20, 0);
    lv_obj_set_style_text_align(assistant_page_label_, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_align(assistant_page_label_, LV_ALIGN_TOP_RIGHT, -6, kAssistantRoleY);
    lv_obj_remove_flag(assistant_page_label_, LV_OBJ_FLAG_CLICKABLE);

    assistant_text_label_ = lv_label_create(assistant_card_);
    lv_obj_set_pos(assistant_text_label_, kCardTextX, kAssistantTextY);
    lv_obj_set_size(assistant_text_label_, kCardTextWidthPx, kAssistantTextMaxH);
    lv_obj_set_style_text_font(assistant_text_label_, &kViFont20, 0);
    lv_obj_set_style_text_line_space(assistant_text_label_, 0, 0);
    lv_obj_set_style_text_align(assistant_text_label_, LV_TEXT_ALIGN_LEFT, 0);
    lv_label_set_long_mode(assistant_text_label_, LV_LABEL_LONG_MODE_CLIP);
    lv_obj_remove_flag(assistant_text_label_, LV_OBJ_FLAG_CLICKABLE);

    // 3. Order status card: 10, 184, 194, 52 (non-clickable in spec 019).
    order_card_ = lv_obj_create(status_root_);
    InitPlainBox(order_card_, kCardW, kOrderCardH);
    lv_obj_set_pos(order_card_, kCardX, kOrderCardY);
    lv_obj_set_style_radius(order_card_, kCardRadius, 0);
    lv_obj_set_style_bg_opa(order_card_, LV_OPA_COVER, 0);
    lv_obj_set_style_outline_width(order_card_, 1, 0);
    lv_obj_set_style_outline_opa(order_card_, LV_OPA_COVER, 0);
    lv_obj_set_style_outline_pad(order_card_, 0, 0);
    lv_obj_set_style_clip_corner(order_card_, true, 0);

    order_primary_label_ = lv_label_create(order_card_);
    lv_obj_set_pos(order_primary_label_, kCardTextX, kOrderTextY);
    lv_obj_set_style_text_font(order_primary_label_, &kViFont20, 0);
    lv_obj_set_style_text_align(order_primary_label_, LV_TEXT_ALIGN_LEFT, 0);
    lv_label_set_long_mode(order_primary_label_, LV_LABEL_LONG_MODE_CLIP);
    lv_obj_remove_flag(order_primary_label_, LV_OBJ_FLAG_CLICKABLE);

    order_dot_ = lv_obj_create(order_card_);
    InitPlainBox(order_dot_, kInlineDotSize, kInlineDotSize);
    lv_obj_set_pos(order_dot_, kOrderDotX, kOrderDotY);
    lv_obj_set_style_radius(order_dot_, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(order_dot_, LV_OPA_COVER, 0);

    order_countdown_label_ = lv_label_create(order_card_);
    lv_obj_set_pos(order_countdown_label_, kOrderCountdownX, kOrderTextY);
    lv_obj_set_style_text_font(order_countdown_label_, &kViFont20, 0);
    lv_obj_set_style_text_align(order_countdown_label_, LV_TEXT_ALIGN_LEFT, 0);
    lv_label_set_long_mode(order_countdown_label_, LV_LABEL_LONG_MODE_CLIP);
    lv_obj_remove_flag(order_countdown_label_, LV_OBJ_FLAG_CLICKABLE);
}

void ScreenUi::BuildRightColumn() {
    // Circular primary action button (220, 76, 88, 88), centered vertically at (264, 120).
    primary_btn_ = lv_obj_create(status_root_);
    InitPlainBox(primary_btn_, kPrimaryBtnSize, kPrimaryBtnSize);
    lv_obj_set_pos(primary_btn_, kPrimaryBtnX, kPrimaryBtnY);
    lv_obj_set_style_radius(primary_btn_, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(primary_btn_, LV_OPA_COVER, 0);
    lv_obj_add_flag(primary_btn_, LV_OBJ_FLAG_CLICKABLE);

    BuildPrimaryIcons();

    primary_label_ = lv_label_create(primary_btn_);
    lv_label_set_text(primary_label_, "GỌI\nLILY");
    lv_obj_set_style_text_font(primary_label_, &kViFont20, 0);
    lv_obj_set_style_text_line_space(primary_label_, -4, 0);
    lv_obj_set_style_text_align(primary_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(primary_label_, LV_ALIGN_TOP_MID, 0, kPrimaryLabelTwoLineY);
    lv_obj_remove_flag(primary_label_, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_add_event_cb(primary_btn_, PrimaryBtnEventCb, LV_EVENT_PRESSED, this);
    lv_obj_add_event_cb(primary_btn_, PrimaryBtnEventCb, LV_EVENT_RELEASED, this);
    lv_obj_add_event_cb(primary_btn_, PrimaryBtnEventCb, LV_EVENT_PRESS_LOST, this);

    // Single disabled secondary slot (234, 178, 84, 50) matching actions/SPEC.md:14.
    // Non-clickable in spec 019; draws a centered 16x3 horizontal bar ("—") and never "OK" (FR-006).
    secondary_btn_ = lv_obj_create(status_root_);
    InitPlainBox(secondary_btn_, kSecondaryBtnW, kSecondaryBtnH);
    lv_obj_set_pos(secondary_btn_, kSecondaryBtnX, kSecondaryBtnY);
    lv_obj_set_style_radius(secondary_btn_, kSecondaryBtnRadius, 0);
    lv_obj_set_style_bg_opa(secondary_btn_, LV_OPA_COVER, 0);

    secondary_dash_ = lv_obj_create(secondary_btn_);
    InitPlainBox(secondary_dash_, kSecondaryDashW, kSecondaryDashH);
    lv_obj_set_style_radius(secondary_dash_, 1, 0);
    lv_obj_set_style_bg_opa(secondary_dash_, LV_OPA_COVER, 0);
    lv_obj_center(secondary_dash_);
}

void ScreenUi::BuildPrimaryIcons() {
    primary_icon_box_ = lv_obj_create(primary_btn_);
    InitPlainBox(primary_icon_box_, kPrimaryIconSize, kPrimaryIconSize);
    lv_obj_set_style_bg_opa(primary_icon_box_, LV_OPA_TRANSP, 0);
    lv_obj_align(primary_icon_box_, LV_ALIGN_TOP_MID, 0, kPrimaryIconTwoLineY);

    // 1. Microphone icon (kMic): capsule + U-cradle + stem + base inside 16x16.
    mic_capsule_ = lv_obj_create(primary_icon_box_);
    InitPlainBox(mic_capsule_, 6, 9);
    lv_obj_set_pos(mic_capsule_, 5, 1);
    lv_obj_set_style_radius(mic_capsule_, 3, 0);
    lv_obj_set_style_bg_opa(mic_capsule_, LV_OPA_COVER, 0);

    mic_arc_ = lv_obj_create(primary_icon_box_);
    InitPlainBox(mic_arc_, 10, 6);
    lv_obj_set_pos(mic_arc_, 3, 6);
    lv_obj_set_style_radius(mic_arc_, 5, 0);
    lv_obj_set_style_bg_opa(mic_arc_, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(mic_arc_, 2, 0);
    lv_obj_set_style_border_side(
        mic_arc_, static_cast<lv_border_side_t>(LV_BORDER_SIDE_BOTTOM | LV_BORDER_SIDE_LEFT | LV_BORDER_SIDE_RIGHT),
        0);

    mic_stem_ = lv_obj_create(primary_icon_box_);
    InitPlainBox(mic_stem_, 2, 3);
    lv_obj_set_pos(mic_stem_, 7, 12);
    lv_obj_set_style_bg_opa(mic_stem_, LV_OPA_COVER, 0);

    mic_base_ = lv_obj_create(primary_icon_box_);
    InitPlainBox(mic_base_, 6, 2);
    lv_obj_set_pos(mic_base_, 5, 14);
    lv_obj_set_style_radius(mic_base_, 1, 0);
    lv_obj_set_style_bg_opa(mic_base_, LV_OPA_COVER, 0);

    // 2. Speaker-mute icon (kSpeakerMute): speaker box + horn + crisp 6x6 'X' inside 16x16.
    spk_body_ = lv_obj_create(primary_icon_box_);
    InitPlainBox(spk_body_, 4, 6);
    lv_obj_set_pos(spk_body_, 1, 5);
    lv_obj_set_style_radius(spk_body_, 1, 0);
    lv_obj_set_style_bg_opa(spk_body_, LV_OPA_COVER, 0);

    spk_cone_ = lv_obj_create(primary_icon_box_);
    InitPlainBox(spk_cone_, 3, 10);
    lv_obj_set_pos(spk_cone_, 5, 3);
    lv_obj_set_style_radius(spk_cone_, 1, 0);
    lv_obj_set_style_bg_opa(spk_cone_, LV_OPA_COVER, 0);

    static constexpr int kSpkXPos[5][2] = {
        {10, 5}, {14, 5}, {12, 7}, {10, 9}, {14, 9},
    };
    for (int i = 0; i < 5; ++i) {
        spk_x_[i] = lv_obj_create(primary_icon_box_);
        InitPlainBox(spk_x_[i], 2, 2);
        lv_obj_set_pos(spk_x_[i], kSpkXPos[i][0], kSpkXPos[i][1]);
        lv_obj_set_style_bg_opa(spk_x_[i], LV_OPA_COVER, 0);
    }

    // 3. Retry circular arrow icon (kRetry): ring + cutout gap + clockwise top-right arrowhead.
    retry_ring_ = lv_obj_create(primary_icon_box_);
    InitPlainBox(retry_ring_, 12, 12);
    lv_obj_set_pos(retry_ring_, 2, 2);
    lv_obj_set_style_radius(retry_ring_, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(retry_ring_, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(retry_ring_, 2, 0);
    lv_obj_set_style_border_side(retry_ring_, LV_BORDER_SIDE_FULL, 0);

    retry_gap_ = lv_obj_create(primary_icon_box_);
    InitPlainBox(retry_gap_, 5, 5);
    lv_obj_set_pos(retry_gap_, 9, 1);
    lv_obj_set_style_bg_opa(retry_gap_, LV_OPA_COVER, 0);

    retry_arrow_h_ = lv_obj_create(primary_icon_box_);
    InitPlainBox(retry_arrow_h_, 5, 2);
    lv_obj_set_pos(retry_arrow_h_, 9, 5);
    lv_obj_set_style_bg_opa(retry_arrow_h_, LV_OPA_COVER, 0);

    retry_arrow_v_ = lv_obj_create(primary_icon_box_);
    InitPlainBox(retry_arrow_v_, 2, 5);
    lv_obj_set_pos(retry_arrow_v_, 12, 2);
    lv_obj_set_style_bg_opa(retry_arrow_v_, LV_OPA_COVER, 0);

    // 4. Processing wait dots (kWaitDots): three 4x4 dots centered horizontally inside 16x16.
    for (int i = 0; i < 3; ++i) {
        wait_dots_[i] = lv_obj_create(primary_icon_box_);
        InitPlainBox(wait_dots_[i], 4, 4);
        lv_obj_set_pos(wait_dots_[i], i * 6, 6);
        lv_obj_set_style_radius(wait_dots_[i], LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_opa(wait_dots_[i], LV_OPA_COVER, 0);
    }
}

void ScreenUi::SetHidden(bool hidden) {
    SetObjVisible(status_root_, !hidden);
}

void ScreenUi::ApplyTheme(ThemeMode mode) {
    theme_mode_ = mode;
    if (status_root_ == nullptr) {
        return;
    }
    const ThemePalette& pal = GetThemePalette(theme_mode_);

    lv_obj_set_style_bg_color(status_root_, lv_color_hex(pal.bg), 0);
    lv_obj_set_style_bg_color(header_bar_, lv_color_hex(pal.bg), 0);
    lv_obj_set_style_border_color(header_bar_, lv_color_hex(pal.line), 0);
    lv_obj_set_style_text_color(agent_label_, lv_color_hex(pal.text), 0);

    lv_obj_set_style_bg_color(mode_chip_, lv_color_hex(pal.shop_chip), 0);
    lv_obj_set_style_text_color(mode_label_, lv_color_hex(pal.on_shop), 0);

    lv_obj_set_style_bg_color(theme_chip_, lv_color_hex(pal.surface), 0);
    lv_obj_set_style_border_color(theme_chip_, lv_color_hex(pal.line), 0);
    RenderThemeIcon();

    lv_obj_set_style_bg_color(user_card_, lv_color_hex(pal.surface), 0);
    lv_obj_set_style_outline_color(user_card_, lv_color_hex(pal.line), 0);
    lv_obj_set_style_bg_color(user_stripe_, lv_color_hex(pal.line), 0);
    lv_obj_set_style_text_color(user_role_label_, lv_color_hex(pal.text_dim), 0);

    lv_obj_set_style_outline_color(assistant_card_, lv_color_hex(pal.line), 0);

    lv_obj_set_style_bg_color(order_card_, lv_color_hex(pal.surface), 0);
    lv_obj_set_style_outline_color(order_card_, lv_color_hex(pal.line), 0);

    lv_obj_set_style_bg_color(secondary_btn_, lv_color_hex(pal.disabled), 0);
    lv_obj_set_style_bg_color(secondary_dash_, lv_color_hex(pal.disabled_text), 0);

    // Re-apply state-dependent colors across all cards and buttons.
    UpdateVisualState(visual_state_);
}

void ScreenUi::RenderThemeIcon() {
    if (sun_core_ == nullptr) {
        return;
    }
    const ThemePalette& pal = GetThemePalette(theme_mode_);
    const bool is_dark = (theme_mode_ == ThemeMode::kDark);

    // Show moon on dark theme and sun on light theme, both monochrome in `pal.text`.
    SetObjVisible(sun_core_, !is_dark);
    lv_obj_set_style_bg_color(sun_core_, lv_color_hex(pal.text), 0);
    for (lv_obj_t* ray : sun_rays_) {
        SetObjVisible(ray, !is_dark);
        lv_obj_set_style_bg_color(ray, lv_color_hex(pal.text), 0);
    }

    SetObjVisible(moon_body_, is_dark);
    SetObjVisible(moon_cutout_, is_dark);
    lv_obj_set_style_bg_color(moon_body_, lv_color_hex(pal.text), 0);
    lv_obj_set_style_bg_color(moon_cutout_, lv_color_hex(pal.surface), 0);
}

bool ScreenUi::SetUserText(std::string_view text) {
    if (!user_pager_.SetText(text)) {
        return false;
    }
    RenderUserCard();
    SyncPagerTimer(user_pager_, user_pager_timer_);
    return true;
}

bool ScreenUi::SetAssistantText(std::string_view text) {
    if (!assistant_pager_.SetText(text)) {
        return false;
    }
    RenderAssistantCard();
    SyncPagerTimer(assistant_pager_, assistant_pager_timer_);
    return true;
}

bool ScreenUi::ClearAssistantTextIfEquals(std::string_view text) {
    if (assistant_pager_.empty()) {
        return false;
    }
    if (NormalizeForCompare(text) != assistant_pager_.full_text()) {
        return false;
    }
    return SetAssistantText("");
}

bool ScreenUi::ClearUserTextIfEquals(std::string_view text) {
    if (user_pager_.empty()) {
        return false;
    }
    if (NormalizeForCompare(text) != user_pager_.full_text()) {
        return false;
    }
    return SetUserText("");
}

void ScreenUi::UpdateVisualState(const ScreenVisualState& state) {
    visual_state_ = state;
    if (status_root_ == nullptr) {
        return;
    }
    const ThemePalette& pal = GetThemePalette(theme_mode_);
    lv_obj_set_style_bg_color(
        online_dot_, lv_color_hex(visual_state_.offline ? pal.ptt_offline : pal.online), 0);

    RenderUserCard();
    RenderAssistantCard();
    RenderOrderCard();
    RenderPrimaryButton();
}

void ScreenUi::UpdateCountdownOnly(int countdown_remaining, bool countdown_active) {
    visual_state_.countdown_remaining = countdown_remaining;
    visual_state_.countdown_active = countdown_active;
    if (status_root_ == nullptr) {
        return;
    }
    RenderOrderCard();
}

void ScreenUi::CancelPrimaryGesture() {
    if (primary_hold_timer_ != nullptr) {
        lv_timer_pause(primary_hold_timer_);
    }
    primary_gesture_.Reset();
    if (visual_state_.ptt_pressed) {
        visual_state_.ptt_pressed = false;
        RenderPrimaryButton();
    }
}

ButtonContextInput ScreenUi::BuildButtonContextInput() const {
    ButtonContextInput in;
    in.offline = visual_state_.offline;
    in.speaking = visual_state_.speaking;
    in.device_listening = visual_state_.device_listening;
    in.ptt_pressed = visual_state_.ptt_pressed || primary_gesture_.is_pressed();
    in.status_state = visual_state_.status_state;
    return in;
}

void ScreenUi::RenderUserCard() {
    if (user_text_label_ == nullptr) {
        return;
    }
    const ThemePalette& pal = GetThemePalette(theme_mode_);
    const TextPage* page = user_pager_.current_page();
    if (page == nullptr) {
        lv_label_set_text(user_text_label_, kUserPlaceholder);
        lv_obj_set_style_text_color(user_text_label_, lv_color_hex(pal.text_dim), 0);
        SetObjVisible(user_page_label_, false);
        return;
    }

    lv_label_set_text(user_text_label_, page->text.c_str());
    lv_obj_set_style_text_color(user_text_label_, lv_color_hex(pal.text), 0);

    if (user_pager_.has_multiple_pages()) {
        const std::string ind = user_pager_.FormatIndicator();
        lv_label_set_text(user_page_label_, ind.c_str());
        lv_obj_set_style_text_color(
            user_page_label_,
            lv_color_hex(user_pager_.is_paused() ? pal.accent : pal.text_dim), 0);
        SetObjVisible(user_page_label_, true);
    } else {
        SetObjVisible(user_page_label_, false);
    }
}

void ScreenUi::RenderAssistantCard() {
    if (assistant_text_label_ == nullptr) {
        return;
    }
    const ThemePalette& pal = GetThemePalette(theme_mode_);
    const bool is_asking =
        !visual_state_.offline && visual_state_.status_state == SessionUiState::kAsking;
    const bool has_reply = !assistant_pager_.empty();
    const bool use_alt_bg =
        !visual_state_.offline && visual_state_.status_state != SessionUiState::kProcessing &&
        (has_reply || is_asking);

    lv_obj_set_style_bg_color(
        assistant_card_, lv_color_hex(use_alt_bg ? pal.surface_alt : pal.surface), 0);
    lv_obj_set_style_bg_color(assistant_stripe_,
                              lv_color_hex(is_asking ? pal.danger : pal.accent), 0);
    lv_obj_set_style_text_color(assistant_role_label_,
                                lv_color_hex(is_asking ? pal.danger : pal.text_dim), 0);

    SetObjVisible(assistant_ask_dot_, is_asking);
    SetObjVisible(assistant_ask_label_, is_asking);
    if (is_asking) {
        lv_obj_set_style_bg_color(assistant_ask_dot_, lv_color_hex(pal.danger), 0);
        lv_obj_set_style_text_color(assistant_ask_label_, lv_color_hex(pal.danger), 0);
    }

    const TextPage* page = assistant_pager_.current_page();
    if (page == nullptr) {
        lv_label_set_text(assistant_text_label_, kAssistantPlaceholder);
        lv_obj_set_style_text_color(assistant_text_label_, lv_color_hex(pal.text_dim), 0);
        SetObjVisible(assistant_page_label_, false);
        return;
    }

    lv_label_set_text(assistant_text_label_, page->text.c_str());
    lv_obj_set_style_text_color(assistant_text_label_, lv_color_hex(pal.text), 0);

    if (assistant_pager_.has_multiple_pages()) {
        const std::string ind = assistant_pager_.FormatIndicator();
        lv_label_set_text(assistant_page_label_, ind.c_str());
        lv_obj_set_style_text_color(
            assistant_page_label_,
            lv_color_hex(assistant_pager_.is_paused() ? pal.accent : pal.text_dim), 0);
        SetObjVisible(assistant_page_label_, true);
    } else {
        SetObjVisible(assistant_page_label_, false);
    }
}

void ScreenUi::RenderOrderCard() {
    if (order_primary_label_ == nullptr) {
        return;
    }
    const ThemePalette& pal = GetThemePalette(theme_mode_);
    const SessionUiState st = visual_state_.status_state;

    if (st == SessionUiState::kOpenOrder || st == SessionUiState::kAwaitingOk) {
        lv_label_set_text(order_primary_label_, "ĐƠN MỞ");
        lv_obj_set_style_text_color(order_primary_label_, lv_color_hex(pal.accent), 0);

        int sec = visual_state_.countdown_remaining;
        if (sec < 0) {
            sec = 0;
        } else if (sec > 120) {
            sec = 120;
        }
        const bool show_countdown =
            !visual_state_.offline && visual_state_.countdown_active && sec > 0;
        SetObjVisible(order_dot_, show_countdown);
        SetObjVisible(order_countdown_label_, show_countdown);
        if (show_countdown) {
            const bool urgent = (sec <= kCountdownUrgentThreshold);
            char buf[20];
            std::snprintf(buf, sizeof(buf), "%d giây", sec);
            lv_label_set_text(order_countdown_label_, buf);
            lv_obj_set_style_bg_color(order_dot_, lv_color_hex(urgent ? pal.warn : pal.text_dim),
                                      0);
            lv_obj_set_style_text_color(order_countdown_label_,
                                        lv_color_hex(urgent ? pal.warn : pal.text), 0);
        }
        return;
    }

    SetObjVisible(order_dot_, false);
    SetObjVisible(order_countdown_label_, false);

    if (!visual_state_.offline && st == SessionUiState::kAsking) {
        lv_label_set_text(order_primary_label_, "CẦN TRẢ LỜI");
        lv_obj_set_style_text_color(order_primary_label_, lv_color_hex(pal.danger), 0);
        return;
    }

    lv_label_set_text(order_primary_label_, "CHƯA CÓ ĐƠN");
    lv_obj_set_style_text_color(order_primary_label_, lv_color_hex(pal.text_dim), 0);
}

void ScreenUi::RenderPrimaryButton() {
    if (primary_btn_ == nullptr || primary_label_ == nullptr) {
        return;
    }
    const ThemePalette& pal = GetThemePalette(theme_mode_);
    const PrimaryButtonSpec spec = ResolvePrimaryButton(BuildButtonContextInput());

    uint32_t bg_hex = pal.ptt_idle;
    uint32_t fg_hex = pal.on_accent;
    switch (spec.color_role) {
        case ButtonColorRole::kOffline:
            bg_hex = pal.ptt_offline;
            fg_hex = pal.on_offline;
            break;
        case ButtonColorRole::kDanger:
            bg_hex = pal.danger;
            fg_hex = pal.on_accent;
            break;
        case ButtonColorRole::kWarn:
            bg_hex = pal.warn;
            fg_hex = pal.on_warn;
            break;
        case ButtonColorRole::kActive:
            bg_hex = pal.ptt_active;
            fg_hex = pal.on_accent;
            break;
        case ButtonColorRole::kIdle:
        default:
            bg_hex = pal.ptt_idle;
            fg_hex = pal.on_accent;
            break;
    }

    const bool two_line = (std::strchr(spec.label, '\n') != nullptr);
    lv_obj_align(primary_icon_box_, LV_ALIGN_TOP_MID, 0,
                 two_line ? kPrimaryIconTwoLineY : kPrimaryIconOneLineY);
    lv_obj_align(primary_label_, LV_ALIGN_TOP_MID, 0,
                 two_line ? kPrimaryLabelTwoLineY : kPrimaryLabelOneLineY);

    lv_obj_set_style_bg_color(primary_btn_, lv_color_hex(bg_hex), 0);
    lv_obj_set_style_text_color(primary_label_, lv_color_hex(fg_hex), 0);
    lv_label_set_text(primary_label_, spec.label);
    RenderPrimaryIcon(spec.icon, fg_hex, bg_hex);
}

void ScreenUi::RenderPrimaryIcon(PrimaryButtonIcon icon, uint32_t fg_hex, uint32_t bg_hex) {
    if (primary_icon_box_ == nullptr) {
        return;
    }
    const lv_color_t fg = lv_color_hex(fg_hex);
    const lv_color_t bg = lv_color_hex(bg_hex);

    const bool show_mic = (icon == PrimaryButtonIcon::kMic);
    SetObjVisible(mic_capsule_, show_mic);
    SetObjVisible(mic_arc_, show_mic);
    SetObjVisible(mic_stem_, show_mic);
    SetObjVisible(mic_base_, show_mic);
    if (show_mic) {
        lv_obj_set_style_bg_color(mic_capsule_, fg, 0);
        lv_obj_set_style_border_color(mic_arc_, fg, 0);
        lv_obj_set_style_bg_color(mic_stem_, fg, 0);
        lv_obj_set_style_bg_color(mic_base_, fg, 0);
    }

    const bool show_spk = (icon == PrimaryButtonIcon::kSpeakerMute);
    SetObjVisible(spk_body_, show_spk);
    SetObjVisible(spk_cone_, show_spk);
    for (lv_obj_t* dot : spk_x_) {
        SetObjVisible(dot, show_spk);
        if (show_spk) {
            lv_obj_set_style_bg_color(dot, fg, 0);
        }
    }
    if (show_spk) {
        lv_obj_set_style_bg_color(spk_body_, fg, 0);
        lv_obj_set_style_bg_color(spk_cone_, fg, 0);
    }

    const bool show_retry = (icon == PrimaryButtonIcon::kRetry);
    SetObjVisible(retry_ring_, show_retry);
    SetObjVisible(retry_gap_, show_retry);
    SetObjVisible(retry_arrow_h_, show_retry);
    SetObjVisible(retry_arrow_v_, show_retry);
    if (show_retry) {
        lv_obj_set_style_border_color(retry_ring_, fg, 0);
        lv_obj_set_style_bg_color(retry_gap_, bg, 0);
        lv_obj_set_style_bg_color(retry_arrow_h_, fg, 0);
        lv_obj_set_style_bg_color(retry_arrow_v_, fg, 0);
    }

    const bool show_wait = (icon == PrimaryButtonIcon::kWaitDots);
    for (lv_obj_t* dot : wait_dots_) {
        SetObjVisible(dot, show_wait);
        if (show_wait) {
            lv_obj_set_style_bg_color(dot, fg, 0);
        }
    }
}

void ScreenUi::SyncPagerTimer(PagedTextBlock& pager, lv_timer_t* timer) {
    if (timer == nullptr) {
        return;
    }
    if (pager.should_run_timer()) {
        lv_timer_set_period(timer, pager.current_duration_ms());
        lv_timer_reset(timer);
        lv_timer_resume(timer);
    } else {
        lv_timer_pause(timer);
    }
}

void ScreenUi::ThemeTapCb(lv_event_t* e) {
    auto* self = static_cast<ScreenUi*>(lv_event_get_user_data(e));
    if (self == nullptr || self->callbacks_.on_theme_tap == nullptr) {
        return;
    }
    if (!AcceptDebouncedTap(self->last_theme_tap_us_)) {
        return;
    }
    self->callbacks_.on_theme_tap(self->callbacks_.theme_user_data);
}

void ScreenUi::UserCardTapCb(lv_event_t* e) {
    auto* self = static_cast<ScreenUi*>(lv_event_get_user_data(e));
    if (self == nullptr || !AcceptDebouncedTap(self->last_user_tap_us_)) {
        return;
    }
    if (self->user_pager_.OnTap()) {
        self->RenderUserCard();
        self->SyncPagerTimer(self->user_pager_, self->user_pager_timer_);
    }
}

void ScreenUi::AssistantCardTapCb(lv_event_t* e) {
    auto* self = static_cast<ScreenUi*>(lv_event_get_user_data(e));
    if (self == nullptr || !AcceptDebouncedTap(self->last_assistant_tap_us_)) {
        return;
    }
    if (self->assistant_pager_.OnTap()) {
        self->RenderAssistantCard();
        self->SyncPagerTimer(self->assistant_pager_, self->assistant_pager_timer_);
    }
}

void ScreenUi::PrimaryBtnEventCb(lv_event_t* e) {
    auto* self = static_cast<ScreenUi*>(lv_event_get_user_data(e));
    if (self == nullptr) {
        return;
    }
    if (self->callbacks_.on_primary_raw_event != nullptr) {
        self->callbacks_.on_primary_raw_event(e);
    }

    const lv_event_code_t code = lv_event_get_code(e);
    const uint32_t now_ms = static_cast<uint32_t>(esp_timer_get_time() / 1000);

    if (code == LV_EVENT_PRESSED) {
        const PrimaryButtonSpec spec = ResolvePrimaryButton(self->BuildButtonContextInput());
        const PrimaryGestureCommand cmd = self->primary_gesture_.OnPress(spec.action, now_ms);
        switch (cmd) {
            case PrimaryGestureCommand::kTriggerRetry:
                if (self->callbacks_.on_primary_retry != nullptr) {
                    self->callbacks_.on_primary_retry(self->callbacks_.primary_user_data);
                }
                break;
            case PrimaryGestureCommand::kTriggerSkipTts:
                if (self->callbacks_.on_primary_skip_tts != nullptr) {
                    self->callbacks_.on_primary_skip_tts(self->callbacks_.primary_user_data);
                }
                break;
            case PrimaryGestureCommand::kArmHoldTimer:
                self->visual_state_.ptt_pressed = true;
                self->RenderPrimaryButton();
                if (self->callbacks_.on_primary_pressed_changed != nullptr) {
                    self->callbacks_.on_primary_pressed_changed(true, self->callbacks_.primary_user_data);
                }
                if (self->primary_hold_timer_ != nullptr) {
                    lv_timer_set_period(self->primary_hold_timer_, kHoldThresholdMs);
                    lv_timer_reset(self->primary_hold_timer_);
                    lv_timer_resume(self->primary_hold_timer_);
                }
                break;
            case PrimaryGestureCommand::kBeginHold:
                self->visual_state_.ptt_pressed = true;
                self->RenderPrimaryButton();
                if (self->callbacks_.on_primary_pressed_changed != nullptr) {
                    self->callbacks_.on_primary_pressed_changed(true, self->callbacks_.primary_user_data);
                }
                if (self->callbacks_.on_primary_hold_start != nullptr) {
                    self->callbacks_.on_primary_hold_start(spec.action, self->callbacks_.primary_user_data);
                }
                break;
            case PrimaryGestureCommand::kNone:
            default:
                break;
        }
        return;
    }

    if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        if (self->primary_hold_timer_ != nullptr) {
            lv_timer_pause(self->primary_hold_timer_);
        }
        const PrimaryButtonAction action = self->primary_gesture_.active_action();
        const PrimaryGestureCommand cmd =
            (code == LV_EVENT_PRESS_LOST) ? self->primary_gesture_.OnPressLost(now_ms)
                                          : self->primary_gesture_.OnRelease(now_ms);
        const bool now_pressed = self->primary_gesture_.is_pressed();
        if (self->visual_state_.ptt_pressed != now_pressed) {
            self->visual_state_.ptt_pressed = now_pressed;
            self->RenderPrimaryButton();
            if (self->callbacks_.on_primary_pressed_changed != nullptr) {
                self->callbacks_.on_primary_pressed_changed(now_pressed,
                                                            self->callbacks_.primary_user_data);
            }
        }
        if (cmd == PrimaryGestureCommand::kTriggerTapCall) {
            if (self->callbacks_.on_primary_tap_call != nullptr) {
                self->callbacks_.on_primary_tap_call(self->callbacks_.primary_user_data);
            }
        } else if (cmd == PrimaryGestureCommand::kEndHold) {
            if (self->callbacks_.on_primary_hold_end != nullptr) {
                self->callbacks_.on_primary_hold_end(action, self->callbacks_.primary_user_data);
            }
        }
    }
}

void ScreenUi::PrimaryHoldTimerCb(lv_timer_t* timer) {
    auto* self = static_cast<ScreenUi*>(lv_timer_get_user_data(timer));
    if (self == nullptr) {
        return;
    }
    lv_timer_pause(timer);
    const uint32_t now_ms = static_cast<uint32_t>(esp_timer_get_time() / 1000);
    const PrimaryGestureCommand cmd = self->primary_gesture_.OnHoldTimer(now_ms);
    if (cmd == PrimaryGestureCommand::kBeginHold && self->callbacks_.on_primary_hold_start != nullptr) {
        self->callbacks_.on_primary_hold_start(self->primary_gesture_.active_action(),
                                               self->callbacks_.primary_user_data);
    }
}

void ScreenUi::UserPagerTimerCb(lv_timer_t* timer) {
    auto* self = static_cast<ScreenUi*>(lv_timer_get_user_data(timer));
    if (self == nullptr) {
        return;
    }
    if (self->user_pager_.OnTimerTick()) {
        self->RenderUserCard();
        self->SyncPagerTimer(self->user_pager_, self->user_pager_timer_);
    }
}

void ScreenUi::AssistantPagerTimerCb(lv_timer_t* timer) {
    auto* self = static_cast<ScreenUi*>(lv_timer_get_user_data(timer));
    if (self == nullptr) {
        return;
    }
    if (self->assistant_pager_.OnTimerTick()) {
        self->RenderAssistantCard();
        self->SyncPagerTimer(self->assistant_pager_, self->assistant_pager_timer_);
    }
}
