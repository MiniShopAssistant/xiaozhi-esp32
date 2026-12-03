#ifndef BANBANHMI_ES3C28P_SCREEN_UI_H
#define BANBANHMI_ES3C28P_SCREEN_UI_H

#include "button_context.h"
#include "text_pager.h"
#include "theme_palette.h"

#include <lvgl.h>

#include <cstdint>
#include <string>
#include <string_view>

struct ScreenVisualState {
    SessionUiState status_state = SessionUiState::kClosed;
    bool offline = false;
    bool speaking = false;
    bool device_listening = false;
    bool ptt_pressed = false;
    bool countdown_active = false;
    int countdown_remaining = 0;
};

struct ScreenUiCallbacks {
    void (*on_primary_retry)(void* user_data) = nullptr;
    void (*on_primary_skip_tts)(void* user_data) = nullptr;
    void (*on_primary_tap_call)(void* user_data) = nullptr;
    void (*on_primary_hold_start)(PrimaryButtonAction action, void* user_data) = nullptr;
    void (*on_primary_hold_end)(PrimaryButtonAction action, void* user_data) = nullptr;
    void (*on_primary_pressed_changed)(bool pressed, void* user_data) = nullptr;
    lv_event_cb_t on_primary_raw_event = nullptr;
    void* primary_user_data = nullptr;
    void (*on_theme_tap)(void* user_data) = nullptr;
    void* theme_user_data = nullptr;
};

// Fixed LVGL widget tree for the 320x240 landscape Method B Compact layout (spec 019).
// All widgets are allocated once in Init() (<10 KB PSRAM); page turns and theme switches
// only update text and style properties without creating or destroying lv_obj_t instances.
// Caller must hold the LVGL display lock for all public methods.
class ScreenUi {
public:
    static constexpr int kScreenWidth = 320;
    static constexpr int kScreenHeight = 240;
    static constexpr int kCardTextWidthPx = 176;
    static constexpr int kCountdownUrgentThreshold = 3;

    ScreenUi();
    ~ScreenUi();

    ScreenUi(const ScreenUi&) = delete;
    ScreenUi& operator=(const ScreenUi&) = delete;

    void Init(lv_obj_t* parent, const ScreenUiCallbacks& callbacks,
              ThemeMode initial_theme = ThemeMode::kLight);
    void Deinit();

    void SetHidden(bool hidden);
    void ApplyTheme(ThemeMode mode);
    ThemeMode theme_mode() const { return theme_mode_; }

    // Updates the seller ("BẠN") or assistant ("LILY") paged text block.
    // Returns true if the sanitized text changed (resets to page 0 and restarts timer).
    bool SetUserText(std::string_view text);
    bool SetAssistantText(std::string_view text);

    // Removes a matching message (e.g. startup wakeword hint) without clearing newer content.
    bool ClearAssistantTextIfEquals(std::string_view text);
    bool ClearUserTextIfEquals(std::string_view text);

    const std::string& user_full_text() const { return user_pager_.full_text(); }
    const std::string& assistant_full_text() const { return assistant_pager_.full_text(); }

    void UpdateVisualState(const ScreenVisualState& state);
    void UpdateCountdownOnly(int countdown_remaining, bool countdown_active);
    void CancelPrimaryGesture();

    // Read-only accessors (used by optional CONFIG_BANBANHMI_TOUCH_TEST instrumentation).
    lv_obj_t* status_root() const { return status_root_; }
    lv_obj_t* header_bar() const { return header_bar_; }
    lv_obj_t* user_card() const { return user_card_; }
    lv_obj_t* assistant_card() const { return assistant_card_; }
    lv_obj_t* order_card() const { return order_card_; }
    lv_obj_t* primary_btn() const { return primary_btn_; }

private:
    static constexpr const char* kUserPlaceholder = "Bạn nói, tôi nghe";
    static constexpr const char* kAssistantPlaceholder = "Máy sẽ trả lời\nở đây";

    static constexpr int64_t kTouchDebounceUs = static_cast<int64_t>(kTouchDebounceMs) * 1000;

    static void InitPlainBox(lv_obj_t* obj, int w, int h);
    static void SetObjVisible(lv_obj_t* obj, bool visible);
    static bool AcceptDebouncedTap(int64_t& last_tap_us);

    ButtonContextInput BuildButtonContextInput() const;

    void BuildHeader(const ScreenUiCallbacks& callbacks);
    void BuildThemeIcon();
    void BuildLeftCards();
    void BuildRightColumn();
    void BuildPrimaryIcons();

    void RenderUserCard();
    void RenderAssistantCard();
    void RenderOrderCard();
    void RenderPrimaryButton();
    void RenderPrimaryIcon(PrimaryButtonIcon icon, uint32_t fg_hex, uint32_t bg_hex);
    void RenderThemeIcon();

    void SyncPagerTimer(PagedTextBlock& pager, lv_timer_t* timer);

    static void ThemeTapCb(lv_event_t* e);
    static void UserCardTapCb(lv_event_t* e);
    static void AssistantCardTapCb(lv_event_t* e);
    static void PrimaryBtnEventCb(lv_event_t* e);
    static void PrimaryHoldTimerCb(lv_timer_t* timer);
    static void UserPagerTimerCb(lv_timer_t* timer);
    static void AssistantPagerTimerCb(lv_timer_t* timer);

    ScreenUiCallbacks callbacks_{};
    lv_obj_t* status_root_ = nullptr;

    // Header (0, 0, 320, 40)
    lv_obj_t* header_bar_ = nullptr;
    lv_obj_t* agent_label_ = nullptr;
    lv_obj_t* mode_chip_ = nullptr;
    lv_obj_t* mode_label_ = nullptr;
    lv_obj_t* theme_hit_ = nullptr;
    lv_obj_t* theme_chip_ = nullptr;
    lv_obj_t* theme_icon_box_ = nullptr;
    lv_obj_t* sun_core_ = nullptr;
    lv_obj_t* sun_rays_[8] = {nullptr, nullptr, nullptr, nullptr,
                              nullptr, nullptr, nullptr, nullptr};
    lv_obj_t* moon_body_ = nullptr;
    lv_obj_t* moon_cutout_ = nullptr;
    lv_obj_t* online_dot_ = nullptr;

    // User card (10, 44, 194, 50)
    lv_obj_t* user_card_ = nullptr;
    lv_obj_t* user_stripe_ = nullptr;
    lv_obj_t* user_role_label_ = nullptr;
    lv_obj_t* user_page_label_ = nullptr;
    lv_obj_t* user_text_label_ = nullptr;

    // Assistant card (10, 100, 194, 78)
    lv_obj_t* assistant_card_ = nullptr;
    lv_obj_t* assistant_stripe_ = nullptr;
    lv_obj_t* assistant_role_label_ = nullptr;
    lv_obj_t* assistant_ask_dot_ = nullptr;
    lv_obj_t* assistant_ask_label_ = nullptr;
    lv_obj_t* assistant_page_label_ = nullptr;
    lv_obj_t* assistant_text_label_ = nullptr;

    // Order status card (10, 184, 194, 52)
    lv_obj_t* order_card_ = nullptr;
    lv_obj_t* order_primary_label_ = nullptr;
    lv_obj_t* order_dot_ = nullptr;
    lv_obj_t* order_countdown_label_ = nullptr;

    // Right column: circular primary button (220, 76, 88, 88) & disabled secondary slot (234, 178, 84, 50)
    lv_obj_t* primary_btn_ = nullptr;
    lv_obj_t* primary_icon_box_ = nullptr;
    lv_obj_t* mic_capsule_ = nullptr;
    lv_obj_t* mic_arc_ = nullptr;
    lv_obj_t* mic_stem_ = nullptr;
    lv_obj_t* mic_base_ = nullptr;
    lv_obj_t* spk_body_ = nullptr;
    lv_obj_t* spk_cone_ = nullptr;
    lv_obj_t* spk_x_[5] = {nullptr, nullptr, nullptr, nullptr, nullptr};
    lv_obj_t* retry_ring_ = nullptr;
    lv_obj_t* retry_gap_ = nullptr;
    lv_obj_t* retry_arrow_h_ = nullptr;
    lv_obj_t* retry_arrow_v_ = nullptr;
    lv_obj_t* wait_dots_[3] = {nullptr, nullptr, nullptr};
    lv_obj_t* primary_label_ = nullptr;
    lv_obj_t* secondary_btn_ = nullptr;
    lv_obj_t* secondary_dash_ = nullptr;

    lv_timer_t* user_pager_timer_ = nullptr;
    lv_timer_t* assistant_pager_timer_ = nullptr;
    lv_timer_t* primary_hold_timer_ = nullptr;

    PagedTextBlock user_pager_;
    PagedTextBlock assistant_pager_;
    PrimaryButtonGesture primary_gesture_;
    ThemeMode theme_mode_ = ThemeMode::kLight;
    ScreenVisualState visual_state_;
    int64_t last_theme_tap_us_ = 0;
    int64_t last_user_tap_us_ = 0;
    int64_t last_assistant_tap_us_ = 0;
};

#endif  // BANBANHMI_ES3C28P_SCREEN_UI_H
