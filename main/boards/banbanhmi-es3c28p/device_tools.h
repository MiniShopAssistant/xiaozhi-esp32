#ifndef BANBANHMI_ES3C28P_DEVICE_TOOLS_H
#define BANBANHMI_ES3C28P_DEVICE_TOOLS_H

#include "theme_palette.h"

#include <functional>
#include <string>

class Display;

using StatusCallback =
    std::function<void(const std::string& state, const std::string& text, int countdown_s)>;
using ThemeActionCallback = std::function<ThemeMode(ThemeAction action)>;

// Play one of the embedded phrases (listening, not_heard, offline, quota, too_long, not_ready, tts_fail).
// Returns false for an unknown id. Safe to call from any task.
bool PlayBoardPhrase(const char* id);

void RegisterBanBanhMiDeviceTools(Display* display, StatusCallback on_status = nullptr);

// Replaces upstream `self.screen.set_theme` (registered by McpServer::AddCommonTools) with
// the board implementation supporting light|dark|toggle and strict validation (spec 019 R2).
void RegisterBanBanhMiThemeTool(ThemeActionCallback on_theme_action);

#endif  // BANBANHMI_ES3C28P_DEVICE_TOOLS_H
