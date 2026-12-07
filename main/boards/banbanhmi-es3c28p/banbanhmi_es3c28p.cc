#include "application.h"
#include "button.h"
#include "codecs/es8311_audio_codec.h"
#include "config.h"
#include "connectivity.h"
#include "device_state.h"
#include "device_tools.h"
#include "display/lcd_display.h"
#include "display/lvgl_display/lvgl_theme.h"
#include "led/led.h"
#include "screen_ui.h"
#include "settings.h"
#include "system_info.h"
#include "theme_palette.h"
#include "vi_font_metrics.h"
#include "vi_lv_font.h"
#include "wifi_board.h"

#include <driver/i2c_master.h>
#include <driver/spi_common.h>
#include <esp_lcd_ili9341.h>
#include <esp_lcd_panel_vendor.h>
#include <esp_lcd_touch_ft5x06.h>
#include <esp_log.h>
#include <esp_lvgl_port.h>
#include <esp_heap_caps.h>
#include <esp_timer.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#define TAG "BanBanhMiEs3c28p"

static constexpr float kMicGainDb = 42.0f;

#ifdef CONFIG_BANBANHMI_PERF_DIAG
// Measurement only (Kconfig BANBANHMI_PERF_DIAG, off in normal builds): every 30 s log the CPU share of each
// task over a 5 s window and the internal-RAM headroom, to compare firmware changes on the real board.
static void PerfDiagTask(void*) {
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(25000));
        ESP_LOGI("PerfDiag", "internal free=%u min=%u largest=%u | psram free=%u",
                 static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)),
                 static_cast<unsigned>(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL)),
                 static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL)),
                 static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)));
        SystemInfo::PrintTaskCpuUsage(pdMS_TO_TICKS(5000));
    }
}
#endif
// Default speaker volume (%). Applied once per board (marker below), after that the volume set through
// `self.audio_speaker.set_volume` stays. 100 was far too loud in the shop, especially the Wi-Fi setup prompts.
static constexpr int kDefaultSpeakerVolume = 50;
static constexpr const char* kVolumeDefaultMarkerKey = "vol_default_v2";

// Latency probe for `pnpm device:latency` (spec 007 T070, research R11). One line when the finger is lifted
// and one when the first frame of the spoken answer is written to the speaker; the server joins them
// with its own `device_turn` log. Only counts turns answered with TTS (state "speaking").
static std::atomic<int> g_turn{0};
static std::atomic<bool> g_wait_first_audio{false};

static void NoteRelease() {
    const int turn = ++g_turn;
    ESP_LOGI(TAG, "VOICE_METRIC turn=%d event=release esp_timer_us=%lld", turn,
             static_cast<long long>(esp_timer_get_time()));
    g_wait_first_audio = true;
}

static void NoteOutput() {
    if (!g_wait_first_audio.load()) {
        return;
    }
    if (Application::GetInstance().GetDeviceState() != kDeviceStateSpeaking) {
        return;
    }
    if (g_wait_first_audio.exchange(false)) {
        ESP_LOGI(TAG, "VOICE_METRIC turn=%d event=first_audio esp_timer_us=%lld", g_turn.load(),
                 static_cast<long long>(esp_timer_get_time()));
    }
}

// ILI9341V vendor-specific initialization sequence (from quandong 2.8" SPI board)
static const ili9341_lcd_init_cmd_t kVendorSpecificInit[] = {
    {0xCF, (uint8_t[]){0x00, 0xC1, 0x30}, 3, 0},
    {0xED, (uint8_t[]){0x64, 0x03, 0x12, 0x81}, 4, 0},
    {0xE8, (uint8_t[]){0x85, 0x00, 0x78}, 3, 0},
    {0xCB, (uint8_t[]){0x39, 0x2C, 0x00, 0x34, 0x02}, 5, 0},
    {0xF7, (uint8_t[]){0x20}, 1, 0},
    {0xEA, (uint8_t[]){0x00, 0x00}, 2, 0},
    {0xC0, (uint8_t[]){0x13}, 1, 0},
    {0xC1, (uint8_t[]){0x13}, 1, 0},
    {0xC5, (uint8_t[]){0x22, 0x35}, 2, 0},
    {0xC7, (uint8_t[]){0xBD}, 1, 0},
    {0, (uint8_t[]){0}, 0x11, 0},
    {0x36, (uint8_t[]){0x08}, 1, 0},
    {0xB6, (uint8_t[]){0x0A, 0xA2}, 2, 0},
    {0x3A, (uint8_t[]){0x55}, 1, 0},
    {0xF6, (uint8_t[]){0x01, 0x30}, 2, 0},
    {0xB1, (uint8_t[]){0x00, 0x1B}, 2, 0},
    {0xF2, (uint8_t[]){0x00}, 1, 0},
    {0x26, (uint8_t[]){0x01}, 1, 0},
    {0xE0,
     (uint8_t[]){0x0F, 0x35, 0x31, 0x0B, 0x0E, 0x06, 0x49, 0xA7, 0x33, 0x07, 0x0F, 0x03, 0x0C,
                 0x0A, 0x00},
     15, 0},
    {0xE1,
     (uint8_t[]){0x00, 0x0A, 0x0F, 0x04, 0x11, 0x08, 0x36, 0x58, 0x4D, 0x07, 0x10, 0x0C, 0x32,
                 0x34, 0x0F},
     15, 0},
    {0, (uint8_t[]){0}, 0x11, 0},
    {0, (uint8_t[]){0}, 0x29, 0},
};

// ES8311 codec for this board with two changes, both kept inside the board directory:
//  - the first 100 ms after the input is switched on are muted: the ADC start-up produces a large
//    low-frequency step (measured: -25 dBFS, 94% of the energy under 100 Hz, peak -8 dBFS) that the
//    STT model "recognised" as a word when nobody was speaking;
//  - the microphone gain is raised to 42 dB (default 30 dB): speech was only about 10 dB above the
//    noise floor at 30 cm.
class BanBanhMiCodec : public Es8311AudioCodec {
public:
    using Es8311AudioCodec::Es8311AudioCodec;

    void EnableInput(bool enable) override {
        if (enable && !input_enabled()) {
            blank_until_us_ = esp_timer_get_time() + kInputBlankUs;
        }
        Es8311AudioCodec::EnableInput(enable);
    }

    void OutputData(std::vector<int16_t>& data) override {
        NoteOutput();
        Es8311AudioCodec::OutputData(data);
    }

    bool InputData(std::vector<int16_t>& data) override {
        const bool ok = AudioCodec::InputData(data);
        if (ok && esp_timer_get_time() < blank_until_us_) {
            std::fill(data.begin(), data.end(), 0);
        }
        return ok;
    }

private:
    static constexpr int64_t kInputBlankUs = 100 * 1000;
    int64_t blank_until_us_ = 0;
};

class Es3c28pDisplay : public SpiLcdDisplay {
private:
    static constexpr uint32_t kCountdownIntervalMs = 1000;
    static constexpr const char* kUiNvsNamespace = "banbanhmi_ui";
    static constexpr const char* kThemeNvsKey = "screen_theme";

public:
    Es3c28pDisplay(esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_handle_t panel, int width,
                   int height, int offset_x, int offset_y, bool mirror_x, bool mirror_y,
                   bool swap_xy)
        : SpiLcdDisplay(panel_io, panel, width, height, offset_x, offset_y, mirror_x, mirror_y,
                        swap_xy) {}

    ~Es3c28pDisplay() override {
        DisplayLockGuard lock(this);
        StopCountdownTimer();
        StopSkipDrain();
        ui_.Deinit();
    }

    void SetupUI() override {
        SpiLcdDisplay::SetupUI();

        // Load persisted board theme (defaults to light if missing or invalid, FR-010).
        {
            Settings ui_settings(kUiNvsNamespace, false);
            theme_mode_ = ParseStoredThemeMode(ui_settings.GetString(kThemeNvsKey, ""));
        }
        SyncBaseThemePointer(theme_mode_);

        DisplayLockGuard lock(this);
        lv_obj_t* screen = lv_screen_active();

        ScreenUiCallbacks callbacks;
        callbacks.on_primary_retry = PrimaryRetryCb;
        callbacks.on_primary_skip_tts = PrimarySkipTtsCb;
        callbacks.on_primary_tap_call = PrimaryTapCallCb;
        callbacks.on_primary_hold_start = PrimaryHoldStartCb;
        callbacks.on_primary_hold_end = PrimaryHoldEndCb;
        callbacks.on_primary_pressed_changed = PrimaryPressedChangedCb;
#ifdef CONFIG_BANBANHMI_TOUCH_TEST
        callbacks.on_primary_raw_event = PrimaryRawEventCb;
#endif
        callbacks.primary_user_data = this;
        callbacks.on_theme_tap = ThemeTapCb;
        callbacks.theme_user_data = this;
        ui_.Init(screen, callbacks, theme_mode_);
        ApplyVisualState();

#ifdef CONFIG_BANBANHMI_TOUCH_TEST
        // Bubble press events from non-interactive containers so taps anywhere on screen are logged
        lv_obj_add_flag(ui_.status_root(), LV_OBJ_FLAG_EVENT_BUBBLE);
        lv_obj_add_flag(ui_.header_bar(), LV_OBJ_FLAG_EVENT_BUBBLE);
        lv_obj_add_flag(ui_.order_card(), LV_OBJ_FLAG_EVENT_BUBBLE);
        lv_obj_add_event_cb(screen, ScreenTouchTestCb, LV_EVENT_PRESSED, this);

        // Five target dots (4 corners 10 px from the edges + centre) on the top layer.
        // Not clickable, so they never swallow a touch. Each press logs the distance to the nearest dot.
        for (const auto& t : kTouchTargets) {
            lv_obj_t* dot = lv_obj_create(lv_layer_top());
            lv_obj_set_size(dot, 8, 8);
            lv_obj_set_pos(dot, t.x - 4, t.y - 4);
            lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
            lv_obj_set_style_border_width(dot, 0, 0);
            lv_obj_set_style_pad_all(dot, 0, 0);
            lv_obj_set_style_bg_color(dot, lv_color_hex(0xFFEB3B), 0);
            lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
            lv_obj_remove_flag(dot, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_remove_flag(dot, LV_OBJ_FLAG_SCROLLABLE);
        }
#endif
    }

    // Called from MCP tool `self.screen.show_status {state, text, countdown_s?}` on the main task.
    void ShowStatus(const std::string& state, const std::string& text, int countdown_s = 0) {
        DisplayLockGuard lock(this);
        StopCountdownTimer();

        SessionUiState mapped = SessionUiState::kListening;
        if (state == "closed") {
            mapped = SessionUiState::kClosed;
        } else if (state == "listening") {
            mapped = SessionUiState::kListening;
        } else if (state == "processing") {
            mapped = SessionUiState::kProcessing;
        } else if (state == "open_order") {
            mapped = SessionUiState::kOpenOrder;
        } else if (state == "asking") {
            mapped = SessionUiState::kAsking;
        } else if (state == "awaiting_ok") {
            mapped = SessionUiState::kAwaitingOk;
        }

        status_state_ = mapped;
        server_status_active_ = (mapped != SessionUiState::kClosed);

        if (mapped == SessionUiState::kClosed) {
            ui_.SetUserText("");
            ui_.SetAssistantText("");
        } else if (mapped == SessionUiState::kAsking) {
            if (!IsFallbackStatusText(text)) {
                ui_.SetAssistantText(text);
            }
        } else if (!IsFallbackStatusText(text)) {
            const bool user_changed = ui_.SetUserText(text);
            // Clear the previous reply only when a new non-empty seller utterance starts processing
            // (contracts/device-protocol.md §1.2).
            if (mapped == SessionUiState::kProcessing && user_changed &&
                !ui_.user_full_text().empty()) {
                ui_.SetAssistantText("");
            }
        }
        // When state != "closed" and IsFallbackStatusText(text), preserve both user and assistant pagers.

        if ((mapped == SessionUiState::kOpenOrder ||
             mapped == SessionUiState::kAwaitingOk) &&
            countdown_s > 0) {
            countdown_remaining_ = countdown_s;
            countdown_active_ = true;
            countdown_timer_ = lv_timer_create(CountdownTimerCb, kCountdownIntervalMs, this);
        } else {
            countdown_remaining_ = 0;
            countdown_active_ = false;
        }

        ApplyVisualState();
    }

    // Called from the printer bridge task (connectivity.h reports): show or clear offline status.
    void SetOffline(bool offline) {
        DisplayLockGuard lock(this);
        offline_ = offline;
        if (offline_) {
            StopCountdownTimer();
            countdown_active_ = false;
            countdown_remaining_ = 0;
            ptt_pressed_ = false;
            // A held push-to-talk turned the mic on; the release that would turn it off never comes now.
            if (hold_mode_ == HoldMode::kManualPtt) {
                Application::GetInstance().StopListening();
            }
            hold_mode_ = HoldMode::kNone;
            tap_call_pending_ = false;
            ui_.CancelPrimaryGesture();
        }
        ApplyVisualState();
    }

    // Called on the main task via ScreenStateIndicator when the device state changes.
    // Hides the conversation overlay during Wi-Fi/activation/OTA setup (FR-019) and mirrors
    // local listening/speaking states onto the screen (even while server_status_active_ is true).
    void OnDeviceStateChanged(DeviceState state) {
        DisplayLockGuard lock(this);
        const bool show_setup_ui = (state == kDeviceStateWifiConfiguring ||
                                    state == kDeviceStateActivating ||
                                    state == kDeviceStateUpgrading);
        ui_.SetHidden(show_setup_ui);

        // A tap on GỌI LILY waits for the mic to be on before asking the server for a session
        // (it may first pass through connecting); any other state means the tap did not take.
        if (tap_call_pending_ && state != kDeviceStateConnecting) {
            tap_call_pending_ = false;
            if (state == kDeviceStateListening) {
                Application::GetInstance().SendMcpMessage(
                    "{\"jsonrpc\":\"2.0\",\"method\":\"notifications/banbanhmi/tap_call\"}");
            }
        }

        const bool now_speaking = (state == kDeviceStateSpeaking);
        const bool speaking_changed = (now_speaking != speaking_);
        speaking_ = now_speaking;
        if (!now_speaking) {
            StopSkipDrain();
        }

        const bool now_listening = (state == kDeviceStateListening);
        if (now_listening) {
            // The LED hook calls this on every VAD edge while listening (application.cc), many times per sentence.
            // Re-render only when something on screen actually changes.
            bool changed = !device_listening_ || speaking_changed;
            device_listening_ = true;
            if (!server_status_active_) {
                StopCountdownTimer();
                changed = changed || countdown_active_ || status_state_ != SessionUiState::kListening;
                countdown_active_ = false;
                status_state_ = SessionUiState::kListening;
            }
            if (changed) {
                ApplyVisualState();
            }
            return;
        }

        const bool listening_changed = device_listening_;
        device_listening_ = false;
        if (state == kDeviceStateIdle && !server_status_active_ && !ptt_pressed_) {
            StopCountdownTimer();
            countdown_active_ = false;
            status_state_ = SessionUiState::kClosed;
            ApplyVisualState();
            return;
        }

        if (speaking_changed || listening_changed) {
            ApplyVisualState();
        }
    }

    // Receives full seller transcripts (`stt`, role="user") and assistant sentences
    // (`tts sentence_start` / `self.screen.show_text`, role="assistant").
    void SetChatMessage(const char* role, const char* content) override {
        SpiLcdDisplay::SetChatMessage(role, content);
        if (role == nullptr) {
            return;
        }
        DisplayLockGuard lock(this);
        const std::string_view text = (content != nullptr) ? std::string_view(content)
                                                           : std::string_view();
        if (std::strcmp(role, "user") == 0) {
            ui_.SetUserText(text);
        } else if (std::strcmp(role, "assistant") == 0) {
            if (ui_.SetAssistantText(text)) {
                ApplyVisualState();
            }
        }
    }

    // Overrides Display::SetTheme so callers through Display* update the board theme and NVS
    // `banbanhmi_ui/screen_theme`.
    // The upstream call MUST run first: LvglDisplay::SetTextFont (assets partition at boot) swaps the
    // theme font and then calls SetTheme() to rebind every LVGL style to it. Skipping the base left the
    // screen style on the freed old font, and the first upstream label (Wi-Fi config alert) crashed with
    // InstrFetchProhibited in lv_font_get_glyph_width -> boot loop (found with JTAG on 2026-12-07).
    void SetTheme(Theme* theme) override {
        if (theme == nullptr) {
            return;
        }
        SpiLcdDisplay::SetTheme(theme);
        const auto action = ParseThemeAction(theme->name());
        if (!action.has_value()) {
            return;
        }
        ApplyScreenThemeAction(*action);
    }

    // Thread-safe theme switch (called by MCP `self.screen.set_theme` or `SetTheme`).
    // Persists to NVS only when the mode actually changes (FR-010).
    ThemeMode ApplyScreenThemeAction(ThemeAction action) {
        ThemeApplyResult res{theme_mode_, false};
        {
            DisplayLockGuard lock(this);
            res = ApplyThemeLocked(action);
        }
        if (res.changed) {
            PersistCurrentThemeMode();
        }
        return res.mode;
    }

    // Removes matching startup wakeword hints cleanly without clearing newer replies.
    void RemoveChatMessage(const char* role, const char* content) override {
        SpiLcdDisplay::RemoveChatMessage(role, content);
        if (role == nullptr || content == nullptr) {
            return;
        }
        DisplayLockGuard lock(this);
        if (std::strcmp(role, "assistant") == 0) {
            if (ui_.ClearAssistantTextIfEquals(content)) {
                ApplyVisualState();
            }
        } else if (std::strcmp(role, "user") == 0) {
            ui_.ClearUserTextIfEquals(content);
        }
    }

private:
    enum class HoldMode : uint8_t {
        kNone = 0,
        kManualPtt,
        kHandsFreeFlush,
    };

    // After BỎ QUA: drain every 20 ms until the board leaves the speaking state, at most 3 s.
    static constexpr uint32_t kSkipDrainIntervalMs = 20;
    static constexpr int kSkipDrainMaxTicks = 150;

    ScreenUi ui_;
    lv_timer_t* countdown_timer_ = nullptr;
    lv_timer_t* skip_drain_timer_ = nullptr;
    int skip_drain_ticks_ = 0;
    // GỌI LILY was tapped; send `tap_call` once the device reaches the listening state.
    bool tap_call_pending_ = false;
    ThemeMode theme_mode_ = ThemeMode::kLight;
    SessionUiState status_state_ = SessionUiState::kClosed;
    int countdown_remaining_ = 0;
    bool countdown_active_ = false;
    bool server_status_active_ = false;
    bool offline_ = false;
    bool speaking_ = false;
    bool device_listening_ = false;
    // true while finger is pressed/held on the primary button
    bool ptt_pressed_ = false;
    HoldMode hold_mode_ = HoldMode::kNone;

    // Server sends these fixed placeholder texts in `show_status` before any transcript exists.
    static bool IsFallbackStatusText(const std::string& text) {
        if (text.empty()) {
            return true;
        }
        static constexpr const char* kFallbackTexts[] = {
            "Đang nghe…",
            "Đang xử lý…",
            "Đang nhận đơn…",
            "Hỏi lại…",
            "Chờ xác nhận…",
            "Đã đóng phiên",
            "Đang nghe...",
            "Đang xử lý...",
            "Đang nhận đơn...",
            "Hỏi lại...",
            "Chờ xác nhận...",
        };
        for (const char* fallback : kFallbackTexts) {
            if (text == fallback) {
                return true;
            }
        }
        return false;
    }

    void SyncBaseThemePointer(ThemeMode mode) {
        Theme* matched = LvglThemeManager::GetInstance().GetTheme(ThemeModeToString(mode));
        if (matched != nullptr) {
            current_theme_ = matched;
        }
    }

    static void PersistThemeMode(ThemeMode mode) {
        Settings ui_settings(kUiNvsNamespace, true);
        ui_settings.SetString(kThemeNvsKey, ThemeModeToString(mode));
    }

    // Caller must hold the display lock.
    ThemeApplyResult ApplyThemeLocked(ThemeAction action) {
        const ThemeApplyResult res = ::ApplyThemeAction(theme_mode_, action);
        if (!res.changed) {
            return res;
        }
        theme_mode_ = res.mode;
        SyncBaseThemePointer(theme_mode_);
        ui_.ApplyTheme(theme_mode_);
        return res;
    }

    // Writes the theme shown now, not the one captured when the change was made, so a tap and an
    // MCP `set_theme` close together cannot leave NVS holding the older one.
    void PersistCurrentThemeMode() {
        ThemeMode mode = ThemeMode::kLight;
        {
            DisplayLockGuard lock(this);
            mode = theme_mode_;
        }
        PersistThemeMode(mode);
    }

    // LVGL callback already runs with the display lock held; schedule NVS write off the LVGL task.
    static void ThemeTapCb(void* user_data) {
        auto* self = static_cast<Es3c28pDisplay*>(user_data);
        if (self == nullptr) {
            return;
        }
        const ThemeApplyResult res = self->ApplyThemeLocked(ThemeAction::kToggle);
        if (res.changed) {
            ESP_LOGI(TAG, "Screen theme toggled by tap -> %s", ThemeModeToString(res.mode));
            Application::GetInstance().Schedule([self]() { self->PersistCurrentThemeMode(); });
        }
    }

    // Caller must hold the display lock.
    void StartSkipDrain() {
        StopSkipDrain();
        skip_drain_ticks_ = 0;
        skip_drain_timer_ = lv_timer_create(SkipDrainTimerCb, kSkipDrainIntervalMs, this);
    }

    // Caller must hold the display lock.
    void StopSkipDrain() {
        if (skip_drain_timer_ != nullptr) {
            lv_timer_delete(skip_drain_timer_);
            skip_drain_timer_ = nullptr;
        }
    }

    static void SkipDrainTimerCb(lv_timer_t* timer) {
        auto* self = static_cast<Es3c28pDisplay*>(lv_timer_get_user_data(timer));
        if (self == nullptr) {
            return;
        }
        auto& app = Application::GetInstance();
        if (app.GetDeviceState() != kDeviceStateSpeaking ||
            ++self->skip_drain_ticks_ > kSkipDrainMaxTicks) {
            self->StopSkipDrain();
            return;
        }
        app.GetAudioService().ResetDecoder();
    }

    // Caller must hold the display lock.
    void StopCountdownTimer() {
        if (countdown_timer_ != nullptr) {
            lv_timer_delete(countdown_timer_);
            countdown_timer_ = nullptr;
        }
    }

    // Caller must hold the display lock.
    void ApplyVisualState() {
        ScreenVisualState state;
        state.status_state = status_state_;
        state.offline = offline_;
        state.speaking = speaking_;
        state.device_listening = device_listening_;
        state.ptt_pressed = ptt_pressed_;
        state.countdown_active = countdown_active_;
        state.countdown_remaining = countdown_remaining_;
        ui_.UpdateVisualState(state);
    }

    static void CountdownTimerCb(lv_timer_t* timer) {
        auto* self = static_cast<Es3c28pDisplay*>(lv_timer_get_user_data(timer));
        if (self == nullptr) {
            return;
        }
        if (self->countdown_remaining_ > 0) {
            --self->countdown_remaining_;
        }
        if (self->countdown_remaining_ <= 0) {
            self->countdown_active_ = false;
            self->StopCountdownTimer();
        }
        self->ui_.UpdateCountdownOnly(self->countdown_remaining_, self->countdown_active_);
    }

    // LVGL callbacks already run with the display lock held; do not take DisplayLockGuard.
    static void PrimaryRetryCb(void* /*user_data*/) {
        // Trigger an immediate non-blocking connectivity probe without starting recording (FR-017(1), R5).
        TriggerConnectivityProbeNow();
    }

    static void PrimarySkipTtsCb(void* user_data) {
        // Drain local Opus decode queue immediately (<60 ms, SC-004), then enqueue skip_tts before
        // fallback abort onto Application::main_tasks_ FIFO (contracts/device-protocol.md §3.3).
        auto& app = Application::GetInstance();
        app.GetAudioService().ResetDecoder();
        app.SendMcpMessage("{\"jsonrpc\":\"2.0\",\"method\":\"notifications/banbanhmi/skip_tts\"}");
        app.Schedule([]() { Application::GetInstance().AbortSpeaking(kAbortReasonNone); });
        // The board stays in the speaking state until the server's `tts stop`, and audio already in
        // flight is still queued while speaking: keep draining so it never plays after the skip.
        auto* self = static_cast<Es3c28pDisplay*>(user_data);
        if (self != nullptr) {
            self->StartSkipDrain();
        }
    }

    static void PrimaryTapCallCb(void* user_data) {
        auto* self = static_cast<Es3c28pDisplay*>(user_data);
        if (self == nullptr || IsServerOffline()) {
            return;
        }
        auto& app = Application::GetInstance();
        if (app.GetDeviceState() != kDeviceStateIdle) {
            return;
        }
        // Short tap (<250 ms) on GỌI LILY turns the hands-free mic on (listen start auto), then asks the
        // server for a session with `tap_call` once listening (R3, ADR-0058). The server never opens a
        // session from `listen start auto` alone: the board also sends it after every TTS reply.
        self->tap_call_pending_ = true;
        app.ToggleChatState();
    }

    static void PrimaryPressedChangedCb(bool pressed, void* user_data) {
        auto* self = static_cast<Es3c28pDisplay*>(user_data);
        if (self != nullptr) {
            self->ptt_pressed_ = pressed;
        }
    }

    static void PrimaryHoldStartCb(PrimaryButtonAction action, void* user_data) {
        auto* self = static_cast<Es3c28pDisplay*>(user_data);
        if (self == nullptr || IsServerOffline()) {
            return;
        }
        self->ptt_pressed_ = true;
        auto& app = Application::GetInstance();
        if ((action == PrimaryButtonAction::kHoldToTalk ||
             action == PrimaryButtonAction::kHoldAnswer) &&
            app.GetDeviceState() == kDeviceStateListening) {
            // Mic is already streaming hands-free: show ptt_active and flush VAD on release (R3).
            self->hold_mode_ = HoldMode::kHandsFreeFlush;
            self->ApplyVisualState();
            return;
        }
        // Closed hold (>=250 ms) or idle-state hold: keep ADR-0046 & assistant (spec 011) manual PTT.
        self->hold_mode_ = HoldMode::kManualPtt;
        self->StopCountdownTimer();
        self->countdown_active_ = false;
        self->ApplyVisualState();
        app.StartListening();
    }

    static void PrimaryHoldEndCb(PrimaryButtonAction /*action*/, void* user_data) {
        auto* self = static_cast<Es3c28pDisplay*>(user_data);
        if (self == nullptr) {
            return;
        }
        self->ptt_pressed_ = false;
        const HoldMode mode = self->hold_mode_;
        self->hold_mode_ = HoldMode::kNone;
        if (mode == HoldMode::kHandsFreeFlush) {
            self->ApplyVisualState();
            NoteRelease();
            Application::GetInstance().SendMcpMessage(
                "{\"jsonrpc\":\"2.0\",\"method\":\"notifications/banbanhmi/vad_flush\"}");
            return;
        }
        if (mode == HoldMode::kManualPtt) {
            if (!self->server_status_active_) {
                self->status_state_ = SessionUiState::kClosed;
            }
            self->ApplyVisualState();
            NoteRelease();
            Application::GetInstance().StopListening();
        }
    }

#ifdef CONFIG_BANBANHMI_TOUCH_TEST
    static void PrimaryRawEventCb(lv_event_t* e) {
        lv_event_code_t code = lv_event_get_code(e);
        lv_indev_t* indev = lv_indev_active();
        lv_point_t p = {0, 0};
        if (indev != nullptr) {
            lv_indev_get_point(indev, &p);
        }
        const char* event_name = "press_lost";
        if (code == LV_EVENT_PRESSED) {
            event_name = "press";
        } else if (code == LV_EVENT_RELEASED) {
            event_name = "release";
        }
        ESP_LOGI(TAG, "Touch PTT %s at (%d, %d) t=%lld ms", event_name, static_cast<int>(p.x),
                 static_cast<int>(p.y), static_cast<long long>(esp_timer_get_time() / 1000));
        if (code == LV_EVENT_PRESSED) {
            LogNearestTarget(p);
        }
    }
#endif

#ifdef CONFIG_BANBANHMI_TOUCH_TEST
    static void ScreenTouchTestCb(lv_event_t* e) {
        (void)e;
        lv_indev_t* indev = lv_indev_active();
        lv_point_t p = {0, 0};
        if (indev != nullptr) {
            lv_indev_get_point(indev, &p);
        }
        ESP_LOGI(TAG, "Touch screen press at (%d, %d) t=%lld ms", static_cast<int>(p.x),
                 static_cast<int>(p.y), static_cast<long long>(esp_timer_get_time() / 1000));
        LogNearestTarget(p);
    }

    struct TouchTarget {
        int x;
        int y;
        const char* name;
    };
    static constexpr TouchTarget kTouchTargets[5] = {
        {10, 10, "top-left"},
        {DISPLAY_WIDTH - 10, 10, "top-right"},
        {10, DISPLAY_HEIGHT - 10, "bottom-left"},
        {DISPLAY_WIDTH - 10, DISPLAY_HEIGHT - 10, "bottom-right"},
        {DISPLAY_WIDTH / 2, DISPLAY_HEIGHT / 2, "centre"},
    };

    static void LogNearestTarget(const lv_point_t& p) {
        const TouchTarget* best = &kTouchTargets[0];
        int best_d2 = INT32_MAX;
        for (const auto& t : kTouchTargets) {
            int dx = p.x - t.x;
            int dy = p.y - t.y;
            int d2 = dx * dx + dy * dy;
            if (d2 < best_d2) {
                best_d2 = d2;
                best = &t;
            }
        }
        // Report per-axis error and the Euclidean distance (integer sqrt is enough here)
        int dx = p.x - best->x;
        int dy = p.y - best->y;
        int dist = 0;
        while ((dist + 1) * (dist + 1) <= best_d2) {
            dist++;
        }
        ESP_LOGI(TAG, "Touch target %s dx=%d dy=%d dist=%d px", best->name, dx, dy, dist);
    }
#endif
};

// This board has no physical LED; hook Application's Led::OnStateChanged() path to drive
// a silent on-screen listening cue without touching upstream core code.
class ScreenStateIndicator : public Led {
public:
    explicit ScreenStateIndicator(Es3c28pDisplay* display) : display_(display) {}

    void OnStateChanged() override {
        if (display_ == nullptr) {
            return;
        }
        display_->OnDeviceStateChanged(Application::GetInstance().GetDeviceState());
    }

private:
    Es3c28pDisplay* display_;
};

class BanBanhMiEs3c28pBoard : public WifiBoard {
private:
    enum class BootHoldMode : uint8_t {
        kNone = 0,
        kManualPtt,
        kHandsFreeFlush,
    };

    i2c_master_bus_handle_t i2c_bus_ = nullptr;
    Button boot_button_;
    BootHoldMode boot_hold_mode_ = BootHoldMode::kNone;
    Es3c28pDisplay* display_ = nullptr;

    void InitializeI2c() {
        i2c_master_bus_config_t i2c_bus_cfg = {
            .i2c_port = I2C_NUM_0,
            .sda_io_num = AUDIO_CODEC_I2C_SDA_PIN,
            .scl_io_num = AUDIO_CODEC_I2C_SCL_PIN,
            .clk_source = I2C_CLK_SRC_DEFAULT,
            .glitch_ignore_cnt = 7,
            .intr_priority = 0,
            .trans_queue_depth = 0,
            .flags =
                {
                    .enable_internal_pullup = 1,
                },
        };
        ESP_ERROR_CHECK(i2c_new_master_bus(&i2c_bus_cfg, &i2c_bus_));
    }

    void InitializeSpi() {
        spi_bus_config_t buscfg = {};
        buscfg.mosi_io_num = DISPLAY_SPI_MOSI_PIN;
        buscfg.miso_io_num = GPIO_NUM_NC;
        buscfg.sclk_io_num = DISPLAY_SPI_SCK_PIN;
        buscfg.quadwp_io_num = GPIO_NUM_NC;
        buscfg.quadhd_io_num = GPIO_NUM_NC;
        buscfg.max_transfer_sz = DISPLAY_WIDTH * DISPLAY_HEIGHT * sizeof(uint16_t);
        ESP_ERROR_CHECK(spi_bus_initialize(SPI2_HOST, &buscfg, SPI_DMA_CH_AUTO));
    }

    // Start with the FM8002E amplifier OFF (GPIO1 HIGH); the codec driver turns it on with the output
    void InitializeAudioPaEnable() {
        gpio_config_t io_conf = {};
        io_conf.pin_bit_mask = (1ULL << AUDIO_PA_ENABLE_PIN);
        io_conf.mode = GPIO_MODE_OUTPUT;
        io_conf.pull_up_en = GPIO_PULLUP_DISABLE;
        io_conf.pull_down_en = GPIO_PULLDOWN_DISABLE;
        io_conf.intr_type = GPIO_INTR_DISABLE;
        gpio_config(&io_conf);
        gpio_set_level(AUDIO_PA_ENABLE_PIN, 1);
    }

    void InitializeDisplay() {
        esp_lcd_panel_io_handle_t panel_io = nullptr;
        esp_lcd_panel_handle_t panel = nullptr;

        ESP_LOGD(TAG, "Install panel IO");
        esp_lcd_panel_io_spi_config_t io_config = {};
        io_config.cs_gpio_num = DISPLAY_SPI_CS_PIN;
        io_config.dc_gpio_num = DISPLAY_DC_PIN;
        io_config.spi_mode = 0;
        io_config.pclk_hz = 40 * 1000 * 1000;
        io_config.trans_queue_depth = 10;
        io_config.lcd_cmd_bits = 8;
        io_config.lcd_param_bits = 8;
        ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(SPI2_HOST, &io_config, &panel_io));

        ESP_LOGD(TAG, "Install ILI9341 LCD driver");
        const ili9341_vendor_config_t vendor_config = {
            .init_cmds = &kVendorSpecificInit[0],
            .init_cmds_size = sizeof(kVendorSpecificInit) / sizeof(ili9341_lcd_init_cmd_t),
        };

        esp_lcd_panel_dev_config_t panel_config = {};
        panel_config.reset_gpio_num = GPIO_NUM_NC;
        panel_config.flags.reset_active_high = 1;
        panel_config.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB;
        panel_config.bits_per_pixel = 16;
        panel_config.vendor_config = const_cast<ili9341_vendor_config_t*>(&vendor_config);
        ESP_ERROR_CHECK(esp_lcd_new_panel_ili9341(panel_io, &panel_config, &panel));

        esp_lcd_panel_reset(panel);
        esp_lcd_panel_init(panel);
        esp_lcd_panel_invert_color(panel, true);
        esp_lcd_panel_swap_xy(panel, DISPLAY_SWAP_XY);
        esp_lcd_panel_mirror(panel, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y);
        esp_lcd_panel_disp_on_off(panel, true);

        display_ = new Es3c28pDisplay(panel_io, panel, DISPLAY_WIDTH, DISPLAY_HEIGHT,
                                      DISPLAY_OFFSET_X, DISPLAY_OFFSET_Y, DISPLAY_MIRROR_X,
                                      DISPLAY_MIRROR_Y, DISPLAY_SWAP_XY);
    }

    void InitializeTouch() {
        esp_lcd_touch_handle_t tp = nullptr;
        // FT6336G reports native portrait coordinates (240x320). esp_lcd_touch applies mirror_x
        // and mirror_y BEFORE swap_xy using x_max/y_max, so x_max/y_max must be the native portrait
        // range and the flags mirror the display's ILI9341 MADCTL rotation flags.
        esp_lcd_touch_config_t tp_cfg = {
            .x_max = DISPLAY_SWAP_XY ? DISPLAY_HEIGHT : DISPLAY_WIDTH,
            .y_max = DISPLAY_SWAP_XY ? DISPLAY_WIDTH : DISPLAY_HEIGHT,
            .rst_gpio_num = TOUCH_RST_PIN,
            .int_gpio_num = TOUCH_INT_PIN,
            .levels =
                {
                    .reset = 0,
                    .interrupt = 0,
                },
            .flags =
                {
                    .swap_xy = DISPLAY_SWAP_XY ? 1u : 0u,
                    .mirror_x = DISPLAY_MIRROR_X ? 1u : 0u,
                    .mirror_y = DISPLAY_MIRROR_Y ? 1u : 0u,
                },
        };
        esp_lcd_panel_io_handle_t tp_io_handle = nullptr;
        esp_lcd_panel_io_i2c_config_t tp_io_config = ESP_LCD_TOUCH_IO_I2C_FT5x06_CONFIG();
        tp_io_config.scl_speed_hz = 400 * 1000;
        ESP_ERROR_CHECK(esp_lcd_new_panel_io_i2c(i2c_bus_, &tp_io_config, &tp_io_handle));
        ESP_LOGI(TAG, "Initialize touch controller FT6336G");
        ESP_ERROR_CHECK(esp_lcd_touch_new_i2c_ft5x06(tp_io_handle, &tp_cfg, &tp));

        const lvgl_port_touch_cfg_t touch_cfg = {
            .disp = lv_display_get_default(),
            .handle = tp,
        };
        lvgl_port_add_touch(&touch_cfg);
    }

    void InitializeButtons() {
        boot_button_.OnClick([this]() {
            auto& app = Application::GetInstance();
            if (app.GetDeviceState() == kDeviceStateStarting) {
                EnterWifiConfigMode();
            }
        });
        boot_button_.OnPressDown([this]() {
            auto& app = Application::GetInstance();
            auto state = app.GetDeviceState();
            if (state == kDeviceStateStarting || state == kDeviceStateWifiConfiguring) {
                return;
            }
            if (IsServerOffline()) {
                PlayBoardPhrase("offline");
                return;
            }
            if (state == kDeviceStateListening) {
                // Hands-free mic is already active; flush VAD on release without turning mic off (R3, FR-018).
                boot_hold_mode_ = BootHoldMode::kHandsFreeFlush;
                return;
            }
            boot_hold_mode_ = BootHoldMode::kManualPtt;
            app.StartListening();
        });
        boot_button_.OnPressUp([this]() {
            if (boot_hold_mode_ == BootHoldMode::kNone) {
                return;
            }
            const BootHoldMode mode = boot_hold_mode_;
            boot_hold_mode_ = BootHoldMode::kNone;
            NoteRelease();
            if (mode == BootHoldMode::kHandsFreeFlush) {
                Application::GetInstance().SendMcpMessage(
                    "{\"jsonrpc\":\"2.0\",\"method\":\"notifications/banbanhmi/vad_flush\"}");
            } else {
                Application::GetInstance().StopListening();
            }
        });
    }

public:
    BanBanhMiEs3c28pBoard() : boot_button_(BOOT_BUTTON_GPIO) {
        InitializeI2c();
        InitializeSpi();
        InitializeAudioPaEnable();
        InitializeDisplay();
        InitializeTouch();
        InitializeButtons();
        GetBacklight()->SetBrightness(100);
        RegisterBanBanhMiDeviceTools(
            display_,
            [this](const std::string& state, const std::string& text, int countdown_s) {
                if (display_ != nullptr) {
                    display_->ShowStatus(state, text, countdown_s);
                }
            });
        StartConnectivityMonitor([this](bool offline) { display_->SetOffline(offline); });
#ifdef CONFIG_BANBANHMI_PERF_DIAG
        xTaskCreate(PerfDiagTask, "perf_diag", 4096, nullptr, 1, nullptr);
#endif
    }

    // Mains-powered shop board: never use Wi-Fi modem sleep. Upstream switches to MAX_MODEM (listen interval 10)
    // whenever the device is idle, which made every idle request wait for the AP's beacon (print polls took
    // 1-4 s) and added wake latency to the first words after "Lily". Revisit if the board ever runs on battery.
    void SetPowerSaveLevel(PowerSaveLevel /*level*/) override {
        WifiBoard::SetPowerSaveLevel(PowerSaveLevel::PERFORMANCE);
    }

    void StartNetwork() override {
        // Runs after McpServer::AddCommonTools() (application.cc:120,189), so replacing
        // self.screen.set_theme here overrides the upstream tool cleanly (spec 019 R2).
        RegisterBanBanhMiThemeTool([this](ThemeAction action) -> ThemeMode {
            return display_ != nullptr ? display_->ApplyScreenThemeAction(action)
                                       : ThemeMode::kLight;
        });
        WifiBoard::StartNetwork();
    }

    virtual Led* GetLed() override {
        static ScreenStateIndicator indicator(display_);
        return &indicator;
    }

    virtual AudioCodec* GetAudioCodec() override {
        static BanBanhMiCodec audio_codec(
            i2c_bus_, I2C_NUM_0, AUDIO_INPUT_SAMPLE_RATE, AUDIO_OUTPUT_SAMPLE_RATE,
            AUDIO_I2S_GPIO_MCLK, AUDIO_I2S_GPIO_BCLK, AUDIO_I2S_GPIO_WS, AUDIO_I2S_GPIO_DOUT,
            AUDIO_I2S_GPIO_DIN, AUDIO_CODEC_PA_PIN, AUDIO_CODEC_ES8311_ADDR, true, true);
        static const bool gain_set = (audio_codec.SetInputGain(kMicGainDb), true);
        (void)gain_set;
        // First boot with this firmware (or after NVS was erased): set the default volume once and remember that,
        // so a later `set_volume` is kept across reboots instead of being reset to the default every boot.
        static const bool vol_set = [] {
            Settings ui_settings("banbanhmi_ui", true);
            if (ui_settings.GetInt(kVolumeDefaultMarkerKey, 0) == 0) {
                audio_codec.SetOutputVolume(kDefaultSpeakerVolume);
                ui_settings.SetInt(kVolumeDefaultMarkerKey, 1);
            }
            return true;
        }();
        (void)vol_set;
        return &audio_codec;
    }

    virtual Display* GetDisplay() override { return display_; }

    virtual Backlight* GetBacklight() override {
        static PwmBacklight backlight(DISPLAY_BACKLIGHT_PIN, DISPLAY_BACKLIGHT_OUTPUT_INVERT);
        return &backlight;
    }
};

DECLARE_BOARD(BanBanhMiEs3c28pBoard);
