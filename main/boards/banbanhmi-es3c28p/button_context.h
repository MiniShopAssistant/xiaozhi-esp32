#ifndef BANBANHMI_ES3C28P_BUTTON_CONTEXT_H
#define BANBANHMI_ES3C28P_BUTTON_CONTEXT_H

#include <cstdint>

inline constexpr uint32_t kHoldThresholdMs = 250;
inline constexpr uint32_t kTouchDebounceMs = 30;

enum class SessionUiState : uint8_t {
    kClosed = 0,
    kListening,
    kProcessing,
    kOpenOrder,
    kAsking,
    kAwaitingOk,
};

struct ButtonContextInput {
    bool offline = false;
    bool speaking = false;            // Application::GetDeviceState() == kDeviceStateSpeaking
    bool device_listening = false;    // Application::GetDeviceState() == kDeviceStateListening
    bool ptt_pressed = false;         // Finger currently pressed/held on primary button
    SessionUiState status_state = SessionUiState::kClosed;
};

enum class PrimaryButtonAction : uint8_t {
    kTapRetry,          // 1 tap: TriggerConnectivityProbeNow()
    kTapSkipTts,        // 1 tap: ResetDecoder() + skip_tts + AbortSpeaking
    kHoldAnswer,        // Hold/release: answer pending question (keep hands-free session)
    kDisabledWait,      // Processing ("XỬ LÝ"): ignore new touches (spec 020 upgrades to DỪNG)
    kHoldToTalk,        // Hold/release: backup flush/PTT inside active listening session
    kTapCallOrHoldPtt,  // Closed: short tap (<250 ms) opens hands-free; hold (>=250 ms) runs PTT
};

enum class PrimaryButtonIcon : uint8_t {
    kRetry,
    kSpeakerMute,
    kMic,
    kWaitDots,
};

enum class ButtonColorRole : uint8_t {
    kOffline,
    kDanger,
    kWarn,
    kIdle,
    kActive,
};

struct PrimaryButtonSpec {
    PrimaryButtonAction action;
    PrimaryButtonIcon icon;
    ButtonColorRole color_role;
    const char* label;  // Pre-wrapped to fit the 88 px circular button chords
};

enum class PrimaryGestureCommand : uint8_t {
    kNone = 0,
    kTriggerRetry,
    kTriggerSkipTts,
    kArmHoldTimer,
    kTriggerTapCall,
    kBeginHold,
    kEndHold,
    kCancelPendingHold,
};

// Deterministic 6-tier priority mapping for the large circular primary button (FR-017).
PrimaryButtonSpec ResolvePrimaryButton(const ButtonContextInput& input);

// Returns true when a press duration meets or exceeds the hold threshold (250 ms).
inline constexpr bool IsHoldDuration(uint32_t duration_ms) {
    return duration_ms >= kHoldThresholdMs;
}

// Pure touch-gesture and debounce state machine for the primary circular button (FR-017, FR-018).
// Handles 30 ms edge debouncing, <250 ms tap vs >=250 ms hold on kTapCallOrHoldPtt,
// ignoring touches in kDisabledWait, and clean PRESS_LOST release without sticking.
class PrimaryButtonGesture {
public:
    PrimaryGestureCommand OnPress(PrimaryButtonAction action, uint32_t now_ms);
    PrimaryGestureCommand OnHoldTimer(uint32_t now_ms);
    PrimaryGestureCommand OnRelease(uint32_t now_ms);
    PrimaryGestureCommand OnPressLost(uint32_t now_ms);
    void Reset();

    bool is_pressed() const { return pressed_; }
    bool is_hold_active() const { return hold_active_; }
    PrimaryButtonAction active_action() const { return active_action_; }

private:
    PrimaryGestureCommand FinishPress(uint32_t now_ms, bool press_lost);

    bool pressed_ = false;
    bool hold_active_ = false;
    PrimaryButtonAction active_action_ = PrimaryButtonAction::kTapCallOrHoldPtt;
    uint32_t press_start_ms_ = 0;

    bool has_last_press_ = false;
    uint32_t last_press_ms_ = 0;
    bool has_last_release_ = false;
    uint32_t last_release_ms_ = 0;
};

#endif  // BANBANHMI_ES3C28P_BUTTON_CONTEXT_H
