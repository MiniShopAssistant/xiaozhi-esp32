#include "connectivity.h"

#include "application.h"
#include "board.h"
#include "settings.h"

#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>

namespace {

constexpr char kTag[] = "BanBanhMiLink";
constexpr int kProbeTimeoutMs = 2000;
constexpr int kIdleProbeIntervalMs = 4000;
constexpr int kRetryAfterFailureMs = 1000;
constexpr int kOfflineProbeIntervalMs = 5000;
constexpr int64_t kManualProbeMinIntervalUs = 1000 * 1000;

std::atomic<bool> g_offline{false};
std::atomic<TaskHandle_t> g_monitor_task{nullptr};
std::atomic<int64_t> g_last_manual_probe_us{0};
std::function<void(bool)> g_on_change;

std::string ProbeUrl() {
    Settings settings("wifi", false);
    std::string url = settings.GetString("ota_url");
    if (url.empty()) {
        url = CONFIG_OTA_URL;
    }
    return url;
}

// One GET to the OTA URL. Never logs the URL or the body.
bool ProbeServer() {
    auto network = Board::GetInstance().GetNetwork();
    if (network == nullptr) {
        return false;
    }
    auto http = network->CreateHttp(0);
    http->SetTimeout(kProbeTimeoutMs);
    if (!http->Open("GET", ProbeUrl())) {
        return false;
    }
    auto status = http->GetStatusCode();
    const bool ok = status && *status == 200;
    http->Close();
    return ok;
}

void SetOffline(bool offline) {
    if (g_offline.exchange(offline) == offline) {
        return;
    }
    ESP_LOGW(kTag, "server %s", offline ? "unreachable" : "reachable again");
    if (g_on_change) {
        g_on_change(offline);
    }
}

void MonitorTask(void*) {
    g_monitor_task.store(xTaskGetCurrentTaskHandle());
    for (;;) {
        ulTaskNotifyTake(
            pdTRUE, pdMS_TO_TICKS(g_offline.load() ? kOfflineProbeIntervalMs : kIdleProbeIntervalMs));

        // Only judge while idle: a conversation, Wi-Fi setup or an upgrade has its own traffic.
        if (Application::GetInstance().GetDeviceState() != kDeviceStateIdle) {
            continue;
        }

        bool ok = ProbeServer();
        if (!ok && !g_offline.load()) {
            vTaskDelay(pdMS_TO_TICKS(kRetryAfterFailureMs));
            ok = ProbeServer();
        }
        SetOffline(!ok);
    }
}

}  // namespace

bool IsServerOffline() { return g_offline.load(); }

void TriggerConnectivityProbeNow() {
    TaskHandle_t task = g_monitor_task.load();
    if (task == nullptr) {
        return;
    }
    const int64_t now_us = esp_timer_get_time();
    int64_t last_us = g_last_manual_probe_us.load();
    if (last_us > 0 && (now_us - last_us) < kManualProbeMinIntervalUs) {
        return;
    }
    if (!g_last_manual_probe_us.compare_exchange_strong(last_us, now_us)) {
        return;
    }
    xTaskNotifyGive(task);
}

void StartConnectivityMonitor(std::function<void(bool offline)> on_change) {
    static bool started = false;
    if (started) {
        return;
    }
    started = true;
    g_on_change = std::move(on_change);
    TaskHandle_t task = nullptr;
    if (xTaskCreate(MonitorTask, "link_monitor", 6144, nullptr, 3, &task) == pdPASS) {
        g_monitor_task.store(task);
    }
}
