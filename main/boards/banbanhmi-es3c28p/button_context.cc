#include "button_context.h"

PrimaryButtonSpec ResolvePrimaryButton(const ButtonContextInput& input) {
    // 1. Offline overrides all other states.
    if (input.offline) {
        return {
            PrimaryButtonAction::kTapRetry,
            PrimaryButtonIcon::kRetry,
            ButtonColorRole::kOffline,
            "TH\xE1\xBB\xAC\nL\xE1\xBA\xA0I",  // THỬ\nLẠI
        };
    }

    // 2. Speaking overrides asking / processing / listening / closed.
    if (input.speaking) {
        return {
            PrimaryButtonAction::kTapSkipTts,
            PrimaryButtonIcon::kSpeakerMute,
            ButtonColorRole::kDanger,
            "B\xE1\xBB\x8E\nQUA",  // BỎ\nQUA
        };
    }

    // 3. Asking a clarifying question.
    if (input.status_state == SessionUiState::kAsking) {
        return {
            PrimaryButtonAction::kHoldAnswer,
            PrimaryButtonIcon::kMic,
            input.ptt_pressed ? ButtonColorRole::kActive : ButtonColorRole::kIdle,
            "TR\xE1\xBA\xA2\nL\xE1\xBB\x9CI",  // TRẢ\nLỜI
        };
    }

    // 4. Processing current utterance (disabled wait in spec 019).
    if (input.status_state == SessionUiState::kProcessing) {
        return {
            PrimaryButtonAction::kDisabledWait,
            PrimaryButtonIcon::kWaitDots,
            ButtonColorRole::kWarn,
            "X\xE1\xBB\xAC L\xC3\x9D",  // XỬ LÝ
        };
    }

    // 5. Active listening session or open order.
    if (input.status_state == SessionUiState::kListening ||
        input.status_state == SessionUiState::kOpenOrder ||
        input.status_state == SessionUiState::kAwaitingOk || input.device_listening) {
        return {
            PrimaryButtonAction::kHoldToTalk,
            PrimaryButtonIcon::kMic,
            input.ptt_pressed ? ButtonColorRole::kActive : ButtonColorRole::kIdle,
            "GI\xE1\xBB\xAE \xC4\x90\xE1\xBB\x82\nN\xC3\x93I",  // GIỮ ĐỂ\nNÓI
        };
    }

    // 6. Default: closed session while online.
    return {
        PrimaryButtonAction::kTapCallOrHoldPtt,
        PrimaryButtonIcon::kMic,
        input.ptt_pressed ? ButtonColorRole::kActive : ButtonColorRole::kIdle,
        "G\xE1\xBB\x8CI\nLILY",  // GỌI\nLILY
    };
}

PrimaryGestureCommand PrimaryButtonGesture::OnPress(PrimaryButtonAction action, uint32_t now_ms) {
    if (pressed_) {
        return PrimaryGestureCommand::kNone;
    }
    if (has_last_press_ && (now_ms - last_press_ms_) < kTouchDebounceMs) {
        return PrimaryGestureCommand::kNone;
    }
    if (has_last_release_ && (now_ms - last_release_ms_) < kTouchDebounceMs) {
        return PrimaryGestureCommand::kNone;
    }
    if (action == PrimaryButtonAction::kDisabledWait) {
        return PrimaryGestureCommand::kNone;
    }

    has_last_press_ = true;
    last_press_ms_ = now_ms;

    if (action == PrimaryButtonAction::kTapRetry) {
        return PrimaryGestureCommand::kTriggerRetry;
    }
    if (action == PrimaryButtonAction::kTapSkipTts) {
        return PrimaryGestureCommand::kTriggerSkipTts;
    }

    pressed_ = true;
    active_action_ = action;
    press_start_ms_ = now_ms;

    if (action == PrimaryButtonAction::kTapCallOrHoldPtt) {
        hold_active_ = false;
        return PrimaryGestureCommand::kArmHoldTimer;
    }

    hold_active_ = true;
    return PrimaryGestureCommand::kBeginHold;
}

PrimaryGestureCommand PrimaryButtonGesture::OnHoldTimer(uint32_t now_ms) {
    if (!pressed_ || hold_active_ || active_action_ != PrimaryButtonAction::kTapCallOrHoldPtt) {
        return PrimaryGestureCommand::kNone;
    }
    const uint32_t elapsed_ms = now_ms - press_start_ms_;
    if (!IsHoldDuration(elapsed_ms)) {
        return PrimaryGestureCommand::kNone;
    }
    hold_active_ = true;
    return PrimaryGestureCommand::kBeginHold;
}

PrimaryGestureCommand PrimaryButtonGesture::OnRelease(uint32_t now_ms) {
    return FinishPress(now_ms, false);
}

PrimaryGestureCommand PrimaryButtonGesture::OnPressLost(uint32_t now_ms) {
    return FinishPress(now_ms, true);
}

PrimaryGestureCommand PrimaryButtonGesture::FinishPress(uint32_t now_ms, bool press_lost) {
    if (!pressed_) {
        return PrimaryGestureCommand::kNone;
    }

    const uint32_t duration_ms = now_ms - press_start_ms_;
    const PrimaryButtonAction action = active_action_;
    const bool was_hold_active = hold_active_;

    pressed_ = false;
    hold_active_ = false;
    has_last_release_ = true;
    last_release_ms_ = now_ms;

    if (was_hold_active) {
        return PrimaryGestureCommand::kEndHold;
    }

    if (action == PrimaryButtonAction::kTapCallOrHoldPtt) {
        if (!press_lost && !IsHoldDuration(duration_ms)) {
            return PrimaryGestureCommand::kTriggerTapCall;
        }
        return PrimaryGestureCommand::kCancelPendingHold;
    }

    return PrimaryGestureCommand::kNone;
}

void PrimaryButtonGesture::Reset() {
    pressed_ = false;
    hold_active_ = false;
}
