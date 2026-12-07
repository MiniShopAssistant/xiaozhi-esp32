#include "connectivity.h"

#include <esp_log.h>
#include <esp_timer.h>

#include <atomic>
#include <cstdint>
#include <mutex>

namespace {

constexpr char kTag[] = "BanBanhMiLink";
constexpr int kFailuresForOffline = 2;
constexpr int64_t kManualProbeMinIntervalUs = 1000 * 1000;

std::atomic<bool> g_offline{false};
std::atomic<int> g_consecutive_failures{0};
std::atomic<int64_t> g_last_manual_probe_us{0};
std::mutex g_mutex;  // guards the two callbacks below
std::function<void(bool)> g_on_change;
std::function<void()> g_waker;

void SetOffline(bool offline) {
    if (g_offline.exchange(offline) == offline) {
        return;
    }
    ESP_LOGW(kTag, "server %s", offline ? "unreachable" : "reachable again");
    std::function<void(bool)> cb;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        cb = g_on_change;
    }
    if (cb) {
        cb(offline);
    }
}

}  // namespace

bool IsServerOffline() { return g_offline.load(); }

void ReportServerContact(bool reached) {
    if (reached) {
        g_consecutive_failures.store(0);
        SetOffline(false);
        return;
    }
    if (g_consecutive_failures.fetch_add(1) + 1 >= kFailuresForOffline) {
        SetOffline(true);
    }
}

void SetConnectivityWaker(std::function<void()> waker) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_waker = std::move(waker);
}

void TriggerConnectivityProbeNow() {
    const int64_t now_us = esp_timer_get_time();
    int64_t last_us = g_last_manual_probe_us.load();
    if (last_us > 0 && (now_us - last_us) < kManualProbeMinIntervalUs) {
        return;
    }
    if (!g_last_manual_probe_us.compare_exchange_strong(last_us, now_us)) {
        return;
    }
    std::function<void()> waker;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        waker = g_waker;
    }
    if (waker) {
        waker();
    }
}

void StartConnectivityMonitor(std::function<void(bool offline)> on_change) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_on_change = std::move(on_change);
}
