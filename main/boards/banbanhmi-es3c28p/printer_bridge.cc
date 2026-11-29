#include "printer_bridge.h"

#include <esp_log.h>
#include <esp_timer.h>

#include <errno.h>
#include <fcntl.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <netdb.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <string_view>
#include <utility>

#include "application.h"
#include "board.h"
#include "cjson_utils.h"
#include "mcp_server.h"

namespace {

constexpr char kTag[] = "PrinterBridge";

// Priority strictly below all audio tasks (opus_codec=2, audio_output=4, audio_input=8).
constexpr UBaseType_t kPrinterTaskPriority = tskIDLE_PRIORITY + 1;
constexpr uint32_t kPrinterTaskStackBytes = 8192;
constexpr UBaseType_t kWorkQueueLength = 1;

constexpr size_t kBbp1HeaderBytes = 8;
constexpr size_t kBbp1FrameHeaderBytes = 4;
constexpr size_t kMaxFrameBytes = 4096;
constexpr size_t kTcpWriteChunkBytes = 1024;
constexpr uint8_t kBbp1Version = 1;

constexpr int kHttpTimeoutMs = 10000;
constexpr int kTcpConnectTimeoutMs = 2000;
constexpr int kTcpSendTimeoutMs = 5000;

constexpr size_t kJobHistoryCapacity = 20;
constexpr size_t kMaxJobIdBytes = 64;
constexpr size_t kMaxUrlBytes = 512;
constexpr size_t kMaxHostBytes = 255;

constexpr char kPrintResultMethod[] = "notifications/banbanhmi/print_result";
constexpr char kPrinterCheckMethod[] = "notifications/banbanhmi/printer_check";

enum class WorkKind {
    kPrintJob,
    kCheckPrinter,
};

struct WorkItem {
    WorkKind kind = WorkKind::kPrintJob;
    std::string id;  // job_id for kPrintJob, request_id for kCheckPrinter
    std::string url;
    std::string host;
    int port = 0;
};

struct JobRecord {
    std::string job_id;
    bool printed = false;
    std::string error_code;
};

enum class ReadStatus {
    kOk,
    kIoError,
    kUnexpectedEof,
};

enum class TcpConnectError {
    kNone,
    kDns,
    kTimeout,
    kRefused,
};

struct PrintOutcome {
    bool printed = false;
    const char* error_code = nullptr;
    size_t bytes_written = 0;
    uint32_t elapsed_ms = 0;
};

struct BridgeState {
    std::mutex mutex;
    QueueHandle_t queue = nullptr;
    TaskHandle_t task = nullptr;
    bool busy = false;
    std::string active_job_id;
    uint32_t next_check_seq = 0;
    std::array<JobRecord, kJobHistoryCapacity> history{};
    size_t history_head = 0;
    size_t history_count = 0;
};

BridgeState& GetState() {
    static BridgeState state;
    return state;
}

class SocketGuard {
public:
    explicit SocketGuard(int fd) : fd_(fd) {}
    ~SocketGuard() { Close(); }

    SocketGuard(const SocketGuard&) = delete;
    SocketGuard& operator=(const SocketGuard&) = delete;

    int get() const { return fd_; }

    void Close() {
        if (fd_ >= 0) {
            close(fd_);
            fd_ = -1;
        }
    }

private:
    int fd_ = -1;
};

class HttpGuard {
public:
    explicit HttpGuard(std::unique_ptr<Http> http) : http_(std::move(http)) {}
    ~HttpGuard() { Close(); }

    HttpGuard(const HttpGuard&) = delete;
    HttpGuard& operator=(const HttpGuard&) = delete;

    Http* get() const { return http_.get(); }

    void Close() {
        if (http_) {
            http_->Close();
            http_.reset();
        }
    }

private:
    std::unique_ptr<Http> http_;
};

uint16_t ReadLe16(const uint8_t* data) {
    return static_cast<uint16_t>(data[0]) | (static_cast<uint16_t>(data[1]) << 8);
}

bool IsValidHost(std::string_view host) {
    if (host.empty() || host.size() > kMaxHostBytes) {
        return false;
    }
    return std::none_of(host.begin(), host.end(), [](unsigned char c) {
        return std::isspace(c) || std::iscntrl(c);
    });
}

bool IsValidHttpUrl(std::string_view url) {
    if (url.size() > kMaxUrlBytes) {
        return false;
    }
    size_t scheme_len = 0;
    if (url.starts_with("http://")) {
        scheme_len = 7;
    } else if (url.starts_with("https://")) {
        scheme_len = 8;
    } else {
        return false;
    }
    if (url.size() <= scheme_len || url[scheme_len] == '/' || url[scheme_len] == '?' ||
        url[scheme_len] == '#') {
        return false;
    }
    return std::none_of(url.begin(), url.end(), [](unsigned char c) {
        return std::isspace(c) || std::iscntrl(c);
    });
}

void DelayAtLeastMs(uint16_t pause_ms) {
    if (pause_ms == 0) {
        return;
    }
    TickType_t ticks = pdMS_TO_TICKS(pause_ms);
    if (ticks == 0 || static_cast<uint32_t>(ticks) * portTICK_PERIOD_MS < pause_ms) {
        ++ticks;
    }
    vTaskDelay(ticks);
}

const char* TcpConnectErrorCode(TcpConnectError err) {
    switch (err) {
        case TcpConnectError::kDns:
            return "dns";
        case TcpConnectError::kTimeout:
            return "timeout";
        case TcpConnectError::kRefused:
        case TcpConnectError::kNone:
            return "connect_refused";
    }
    return "timeout";
}

TcpConnectError ClassifyConnectErrno(int err) {
    if (err == ETIMEDOUT || err == EHOSTUNREACH || err == ENETUNREACH) {
        return TcpConnectError::kTimeout;
    }
    return TcpConnectError::kRefused;
}

int TcpConnectWithTimeout(const std::string& host, int port, int timeout_ms,
                          TcpConnectError& out_error) {
    out_error = TcpConnectError::kNone;

    char port_buf[8];
    snprintf(port_buf, sizeof(port_buf), "%d", port);

    struct addrinfo hints {};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;

    struct addrinfo* res = nullptr;
    if (getaddrinfo(host.c_str(), port_buf, &hints, &res) != 0 || res == nullptr) {
        out_error = TcpConnectError::kDns;
        return -1;
    }

    const int64_t deadline_us =
        esp_timer_get_time() + static_cast<int64_t>(timeout_ms) * 1000;
    TcpConnectError last_error = TcpConnectError::kRefused;

    for (struct addrinfo* ai = res; ai != nullptr; ai = ai->ai_next) {
        const int64_t remaining_us = deadline_us - esp_timer_get_time();
        if (remaining_us <= 0) {
            last_error = TcpConnectError::kTimeout;
            break;
        }

        int fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) {
            last_error = TcpConnectError::kRefused;
            continue;
        }
        if (fd >= FD_SETSIZE) {
            close(fd);
            last_error = TcpConnectError::kRefused;
            continue;
        }

        const int orig_flags = fcntl(fd, F_GETFL, 0);
        if (orig_flags < 0 || fcntl(fd, F_SETFL, orig_flags | O_NONBLOCK) < 0) {
            close(fd);
            last_error = TcpConnectError::kRefused;
            continue;
        }

        int rc = connect(fd, ai->ai_addr, ai->ai_addrlen);
        bool connected = (rc == 0);
        if (!connected && errno == EINPROGRESS) {
            while (true) {
                const int64_t left_us = deadline_us - esp_timer_get_time();
                if (left_us <= 0) {
                    last_error = TcpConnectError::kTimeout;
                    break;
                }

                fd_set write_fds;
                fd_set err_fds;
                FD_ZERO(&write_fds);
                FD_ZERO(&err_fds);
                FD_SET(fd, &write_fds);
                FD_SET(fd, &err_fds);

                struct timeval tv {};
                tv.tv_sec = static_cast<time_t>(left_us / 1000000);
                tv.tv_usec = static_cast<suseconds_t>(left_us % 1000000);

                const int sel = select(fd + 1, nullptr, &write_fds, &err_fds, &tv);
                if (sel < 0) {
                    if (errno == EINTR) {
                        continue;
                    }
                    last_error = ClassifyConnectErrno(errno);
                    break;
                }
                if (sel == 0) {
                    last_error = TcpConnectError::kTimeout;
                    break;
                }

                int so_error = 0;
                socklen_t so_len = sizeof(so_error);
                if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_error, &so_len) < 0) {
                    last_error = ClassifyConnectErrno(errno);
                    break;
                }
                if (so_error != 0) {
                    last_error = ClassifyConnectErrno(so_error);
                    break;
                }
                connected = true;
                break;
            }
        } else if (!connected) {
            last_error = ClassifyConnectErrno(errno);
        }

        if (!connected) {
            close(fd);
            continue;
        }

        if (fcntl(fd, F_SETFL, orig_flags) < 0) {
            close(fd);
            last_error = TcpConnectError::kRefused;
            continue;
        }

        struct timeval snd_tv {};
        snd_tv.tv_sec = kTcpSendTimeoutMs / 1000;
        snd_tv.tv_usec = (kTcpSendTimeoutMs % 1000) * 1000;
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &snd_tv, sizeof(snd_tv));
#ifdef TCP_NODELAY
        int nodelay = 1;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));
#endif

        freeaddrinfo(res);
        out_error = TcpConnectError::kNone;
        return fd;
    }

    freeaddrinfo(res);
    out_error = last_error;
    return -1;
}

bool TcpWriteChunked(int fd, const uint8_t* data, size_t len) {
    size_t offset = 0;
    while (offset < len) {
        const size_t chunk = std::min(len - offset, kTcpWriteChunkBytes);
        const ssize_t sent = send(fd, data + offset, chunk, 0);
        if (sent < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (sent == 0) {
            return false;
        }
        offset += static_cast<size_t>(sent);
    }
    return true;
}

ReadStatus ReadHttpExact(Http* http, uint8_t* dst, size_t len) {
    size_t offset = 0;
    while (offset < len) {
        auto ret = http->Read(reinterpret_cast<char*>(dst + offset), len - offset);
        if (!ret) {
            return ReadStatus::kIoError;
        }
        if (*ret <= 0) {
            return ReadStatus::kUnexpectedEof;
        }
        offset += static_cast<size_t>(*ret);
    }
    return ReadStatus::kOk;
}

JobRecord* FindHistoryLocked(BridgeState& state, std::string_view job_id) {
    for (size_t i = 0; i < state.history_count; ++i) {
        if (state.history[i].job_id == job_id) {
            return &state.history[i];
        }
    }
    return nullptr;
}

void RecordHistoryLocked(BridgeState& state, const std::string& job_id, bool printed,
                         const char* error_code) {
    if (JobRecord* existing = FindHistoryLocked(state, job_id); existing != nullptr) {
        existing->printed = printed;
        existing->error_code = (error_code != nullptr) ? error_code : "";
        return;
    }
    JobRecord& slot = state.history[state.history_head];
    slot.job_id = job_id;
    slot.printed = printed;
    slot.error_code = (error_code != nullptr) ? error_code : "";
    state.history_head = (state.history_head + 1) % kJobHistoryCapacity;
    if (state.history_count < kJobHistoryCapacity) {
        ++state.history_count;
    }
}

void SendNotification(const char* method, CJsonUniquePtr params) {
    CJsonUniquePtr root(cJSON_CreateObject());
    if (root == nullptr || params == nullptr) {
        ESP_LOGE(kTag, "Failed to allocate JSON notification");
        return;
    }
    cJSON_AddStringToObject(root.get(), "jsonrpc", "2.0");
    cJSON_AddStringToObject(root.get(), "method", method);
    if (!cJSON_AddItemToObject(root.get(), "params", params.get())) {
        ESP_LOGE(kTag, "Failed to attach notification params");
        return;
    }
    params.release();

    CJsonStringUniquePtr encoded(cJSON_PrintUnformatted(root.get()));
    if (encoded == nullptr) {
        ESP_LOGE(kTag, "Failed to serialize notification");
        return;
    }
    Application::GetInstance().SendMcpMessage(std::string(encoded.get()));
}

void SendPrintResultNotification(const std::string& job_id, const PrintOutcome& outcome) {
    CJsonUniquePtr params(cJSON_CreateObject());
    if (params == nullptr) {
        return;
    }
    cJSON_AddStringToObject(params.get(), "job_id", job_id.c_str());
    cJSON_AddStringToObject(params.get(), "result", outcome.printed ? "printed" : "failed");
    if (!outcome.printed && outcome.error_code != nullptr) {
        cJSON_AddStringToObject(params.get(), "code", outcome.error_code);
    }
    cJSON_AddNumberToObject(params.get(), "bytes", static_cast<double>(outcome.bytes_written));
    cJSON_AddNumberToObject(params.get(), "ms", static_cast<double>(outcome.elapsed_ms));
    SendNotification(kPrintResultMethod, std::move(params));
}

void SendPrinterCheckNotification(const std::string& request_id, bool ok, uint32_t ms,
                                  const char* error_code) {
    CJsonUniquePtr params(cJSON_CreateObject());
    if (params == nullptr) {
        return;
    }
    cJSON_AddStringToObject(params.get(), "request_id", request_id.c_str());
    cJSON_AddBoolToObject(params.get(), "ok", ok);
    cJSON_AddNumberToObject(params.get(), "ms", static_cast<double>(ms));
    if (!ok && error_code != nullptr) {
        cJSON_AddStringToObject(params.get(), "code", error_code);
    }
    SendNotification(kPrinterCheckMethod, std::move(params));
}

PrintOutcome ExecutePrintJob(const WorkItem& job, uint8_t* frame_buf) {
    const int64_t start_us = esp_timer_get_time();
    auto finish = [start_us](bool printed, const char* code, size_t bytes) -> PrintOutcome {
        const int64_t elapsed_us = esp_timer_get_time() - start_us;
        const uint32_t elapsed_ms =
            elapsed_us > 0 ? static_cast<uint32_t>(elapsed_us / 1000) : 0;
        return PrintOutcome{printed, code, bytes, elapsed_ms};
    };

    if (frame_buf == nullptr) {
        ESP_LOGE(kTag, "job=%s missing frame buffer", job.id.c_str());
        return finish(false, "download_failed", 0);
    }

    // Connect to the printer first: an unreachable printer (the common failure) then costs no
    // download and no server-side render.
    TcpConnectError connect_err = TcpConnectError::kNone;
    SocketGuard sock(
        TcpConnectWithTimeout(job.host, job.port, kTcpConnectTimeoutMs, connect_err));
    if (sock.get() < 0) {
        ESP_LOGW(kTag, "job=%s TCP connect failed host=%s port=%d err=%s", job.id.c_str(),
                 job.host.c_str(), job.port, TcpConnectErrorCode(connect_err));
        return finish(false, "connect_failed", 0);
    }

    auto* network = Board::GetInstance().GetNetwork();
    if (network == nullptr) {
        ESP_LOGW(kTag, "job=%s network unavailable", job.id.c_str());
        return finish(false, "download_failed", 0);
    }

    HttpGuard http(network->CreateHttp(0));
    if (http.get() == nullptr) {
        ESP_LOGE(kTag, "job=%s failed to create HTTP client", job.id.c_str());
        return finish(false, "download_failed", 0);
    }

    http.get()->SetTimeout(kHttpTimeoutMs);
    http.get()->SetHeader("Accept", "application/vnd.banbanhmi.print-stream");
    http.get()->SetHeader("Accept-Encoding", "identity");

    // Never log job.url (contains single-use download token).
    if (auto opened = http.get()->Open("GET", job.url); !opened) {
        ESP_LOGW(kTag, "job=%s HTTP open failed", job.id.c_str());
        return finish(false, "download_failed", 0);
    }

    auto status_code = http.get()->GetStatusCode();
    if (!status_code || *status_code != 200) {
        ESP_LOGW(kTag, "job=%s HTTP status=%d", job.id.c_str(), status_code ? *status_code : -1);
        return finish(false, "download_failed", 0);
    }

    uint8_t header[kBbp1HeaderBytes];
    const ReadStatus hdr_read = ReadHttpExact(http.get(), header, sizeof(header));
    if (hdr_read == ReadStatus::kIoError) {
        ESP_LOGW(kTag, "job=%s HTTP header read failed", job.id.c_str());
        return finish(false, "download_failed", 0);
    }
    if (hdr_read == ReadStatus::kUnexpectedEof || header[0] != 'B' || header[1] != 'B' ||
        header[2] != 'P' || header[3] != '1' || header[4] != kBbp1Version || header[5] != 0) {
        ESP_LOGW(kTag, "job=%s invalid BBP1 header", job.id.c_str());
        return finish(false, "bad_stream", 0);
    }

    const uint16_t frame_count = ReadLe16(header + 6);
    if (frame_count == 0) {
        ESP_LOGW(kTag, "job=%s empty BBP1 stream", job.id.c_str());
        return finish(false, "bad_stream", 0);
    }

    size_t total_bytes = 0;
    for (uint16_t i = 0; i < frame_count; ++i) {
        uint8_t frame_hdr[kBbp1FrameHeaderBytes];
        const ReadStatus fh_read = ReadHttpExact(http.get(), frame_hdr, sizeof(frame_hdr));
        if (fh_read == ReadStatus::kIoError) {
            ESP_LOGW(kTag, "job=%s HTTP frame header read failed idx=%u", job.id.c_str(),
                     static_cast<unsigned>(i));
            return finish(false, "download_failed", total_bytes);
        }
        if (fh_read == ReadStatus::kUnexpectedEof) {
            ESP_LOGW(kTag, "job=%s truncated frame header idx=%u", job.id.c_str(),
                     static_cast<unsigned>(i));
            return finish(false, "bad_stream", total_bytes);
        }

        const uint16_t frame_len = ReadLe16(frame_hdr);
        const uint16_t pause_ms = ReadLe16(frame_hdr + 2);
        if (frame_len < 1 || frame_len > kMaxFrameBytes) {
            ESP_LOGW(kTag, "job=%s invalid frame length=%u idx=%u", job.id.c_str(),
                     static_cast<unsigned>(frame_len), static_cast<unsigned>(i));
            return finish(false, "bad_stream", total_bytes);
        }

        const ReadStatus body_read = ReadHttpExact(http.get(), frame_buf, frame_len);
        if (body_read == ReadStatus::kIoError) {
            ESP_LOGW(kTag, "job=%s HTTP frame body read failed idx=%u", job.id.c_str(),
                     static_cast<unsigned>(i));
            return finish(false, "download_failed", total_bytes);
        }
        if (body_read == ReadStatus::kUnexpectedEof) {
            ESP_LOGW(kTag, "job=%s truncated frame body idx=%u", job.id.c_str(),
                     static_cast<unsigned>(i));
            return finish(false, "bad_stream", total_bytes);
        }

        if (!TcpWriteChunked(sock.get(), frame_buf, frame_len)) {
            ESP_LOGW(kTag, "job=%s TCP write failed idx=%u errno=%d", job.id.c_str(),
                     static_cast<unsigned>(i), errno);
            return finish(false, "write_failed", total_bytes);
        }
        total_bytes += frame_len;

        DelayAtLeastMs(pause_ms);
    }

    sock.Close();
    http.Close();
    return finish(true, nullptr, total_bytes);
}

void ExecutePrinterCheck(const WorkItem& item) {
    const int64_t start_us = esp_timer_get_time();
    TcpConnectError connect_err = TcpConnectError::kNone;
    SocketGuard sock(
        TcpConnectWithTimeout(item.host, item.port, kTcpConnectTimeoutMs, connect_err));
    const bool ok = (sock.get() >= 0);
    sock.Close();

    const int64_t elapsed_us = esp_timer_get_time() - start_us;
    const uint32_t elapsed_ms = elapsed_us > 0 ? static_cast<uint32_t>(elapsed_us / 1000) : 0;
    const char* code = ok ? nullptr : TcpConnectErrorCode(connect_err);

    ESP_LOGI(kTag, "check id=%s host=%s port=%d ok=%d ms=%lu code=%s", item.id.c_str(),
             item.host.c_str(), item.port, ok ? 1 : 0, static_cast<unsigned long>(elapsed_ms),
             code != nullptr ? code : "none");

    {
        auto& state = GetState();
        std::lock_guard<std::mutex> lock(state.mutex);
        state.busy = false;
    }

    SendPrinterCheckNotification(item.id, ok, elapsed_ms, code);
}

void WorkerTaskEntry(void*) {
    auto& state = GetState();
    std::unique_ptr<uint8_t[]> frame_buf(new (std::nothrow) uint8_t[kMaxFrameBytes]);
    if (!frame_buf) {
        ESP_LOGE(kTag, "Failed to allocate 4 KB BBP1 frame buffer");
    }

    for (;;) {
        WorkItem* raw_item = nullptr;
        if (xQueueReceive(state.queue, &raw_item, portMAX_DELAY) != pdTRUE ||
            raw_item == nullptr) {
            continue;
        }
        std::unique_ptr<WorkItem> item(raw_item);

        if (item->kind == WorkKind::kPrintJob) {
            ESP_LOGI(kTag, "print start job=%s host=%s port=%d", item->id.c_str(),
                     item->host.c_str(), item->port);
            const PrintOutcome outcome = ExecutePrintJob(*item, frame_buf.get());
            ESP_LOGI(kTag, "print done job=%s result=%s code=%s bytes=%lu ms=%lu",
                     item->id.c_str(), outcome.printed ? "printed" : "failed",
                     outcome.error_code != nullptr ? outcome.error_code : "none",
                     static_cast<unsigned long>(outcome.bytes_written),
                     static_cast<unsigned long>(outcome.elapsed_ms));

            {
                std::lock_guard<std::mutex> lock(state.mutex);
                RecordHistoryLocked(state, item->id, outcome.printed, outcome.error_code);
                state.active_job_id.clear();
                state.busy = false;
            }

            SendPrintResultNotification(item->id, outcome);
        } else if (item->kind == WorkKind::kCheckPrinter) {
            ExecutePrinterCheck(*item);
        }
    }
}

ToolResult HandlePrintJob(const PropertyList& properties) {
    const auto& job_id = properties["job_id"].value<std::string>();
    const auto& url = properties["url"].value<std::string>();
    const auto& host = properties["host"].value<std::string>();
    const int port = properties["port"].value<int>();

    if (job_id.empty() || job_id.size() > kMaxJobIdBytes) {
        return std::unexpected("invalid job_id");
    }
    if (!IsValidHttpUrl(url)) {
        return std::unexpected("invalid url");
    }
    if (!IsValidHost(host)) {
        return std::unexpected("invalid host");
    }
    if (port < 1 || port > 65535) {
        return std::unexpected("invalid port");
    }

    auto& state = GetState();
    std::lock_guard<std::mutex> lock(state.mutex);

    if (state.queue == nullptr) {
        return std::unexpected("printer bridge not ready");
    }

    // Never print the same job twice once printed (FR-014, SC-007).
    // A previously failed job_id is allowed to retry (server R9 retries up to 3 times with
    // the same print_jobs.id and a fresh download token), while job_status still reports its
    // last failure until the retry starts.
    if (const JobRecord* prior = FindHistoryLocked(state, job_id);
        prior != nullptr && prior->printed) {
        return ReturnValue(std::string("duplicate:printed"));
    }

    if (state.busy) {
        if (state.active_job_id == job_id) {
            return ReturnValue(std::string("accepted"));
        }
        return ReturnValue(std::string("busy"));
    }

    auto* item = new (std::nothrow) WorkItem{
        WorkKind::kPrintJob,
        job_id,
        url,
        host,
        port,
    };
    if (item == nullptr) {
        return ReturnValue(std::string("busy"));
    }

    if (xQueueSend(state.queue, &item, 0) != pdTRUE) {
        delete item;
        return ReturnValue(std::string("busy"));
    }

    state.busy = true;
    state.active_job_id = job_id;
    return ReturnValue(std::string("accepted"));
}

ToolResult HandleJobStatus(const PropertyList& properties) {
    const auto& job_id = properties["job_id"].value<std::string>();
    if (job_id.empty() || job_id.size() > kMaxJobIdBytes) {
        return std::unexpected("invalid job_id");
    }

    auto& state = GetState();
    std::lock_guard<std::mutex> lock(state.mutex);

    if (state.busy && state.active_job_id == job_id) {
        return ReturnValue(std::string("printing"));
    }
    if (const JobRecord* prior = FindHistoryLocked(state, job_id); prior != nullptr) {
        if (prior->printed) {
            return ReturnValue(std::string("printed"));
        }
        return ReturnValue(std::string("failed:") +
                           (prior->error_code.empty() ? "write_failed" : prior->error_code));
    }
    return ReturnValue(std::string("unknown"));
}

ToolResult HandlePrinterCheck(const PropertyList& properties) {
    const auto& host = properties["host"].value<std::string>();
    const int port = properties["port"].value<int>();

    if (!IsValidHost(host)) {
        return std::unexpected("invalid host");
    }
    if (port < 1 || port > 65535) {
        return std::unexpected("invalid port");
    }

    auto& state = GetState();
    std::lock_guard<std::mutex> lock(state.mutex);

    if (state.queue == nullptr) {
        return std::unexpected("printer bridge not ready");
    }
    if (state.busy) {
        return ReturnValue(std::string("busy"));
    }

    const std::string request_id = "chk-" + std::to_string(++state.next_check_seq);
    auto* item = new (std::nothrow) WorkItem{
        WorkKind::kCheckPrinter,
        request_id,
        {},
        host,
        port,
    };
    if (item == nullptr) {
        return ReturnValue(std::string("busy"));
    }

    if (xQueueSend(state.queue, &item, 0) != pdTRUE) {
        delete item;
        return ReturnValue(std::string("busy"));
    }

    state.busy = true;
    return ReturnValue(std::string("accepted:") + request_id);
}

}  // namespace

void RegisterPrinterBridgeTools() {
    static bool registered = false;
    if (registered) {
        return;
    }
    registered = true;

    auto& state = GetState();
    state.queue = xQueueCreate(kWorkQueueLength, sizeof(WorkItem*));
    if (state.queue == nullptr) {
        ESP_LOGE(kTag, "Failed to create printer bridge queue");
        return;
    }

    const BaseType_t created =
        xTaskCreate(WorkerTaskEntry, "printer_bridge", kPrinterTaskStackBytes, nullptr,
                    kPrinterTaskPriority, &state.task);
    if (created != pdPASS) {
        ESP_LOGE(kTag, "Failed to create printer_bridge task");
        vQueueDelete(state.queue);
        state.queue = nullptr;
        return;
    }

    auto& mcp_server = McpServer::GetInstance();

    mcp_server.AddTool(
        "self.printer.print_job",
        "Download a BBP1 paced thermal print stream from url and send it to host:port in a "
        "background task. Returns accepted, duplicate:printed, or busy; completion is reported "
        "via notifications/banbanhmi/print_result.",
        PropertyList({Property("job_id", kPropertyTypeString).SetMaxLength(kMaxJobIdBytes),
                      Property("url", kPropertyTypeString).SetMaxLength(kMaxUrlBytes),
                      Property("host", kPropertyTypeString).SetMaxLength(kMaxHostBytes),
                      Property("port", kPropertyTypeInteger, 1, 65535)}),
        HandlePrintJob);

    mcp_server.AddTool(
        "self.printer.job_status",
        "Query the status of a recent print job on the board. "
        "Returns printing, printed, failed:<code>, or unknown.",
        PropertyList({Property("job_id", kPropertyTypeString).SetMaxLength(kMaxJobIdBytes)}),
        HandleJobStatus);

    mcp_server.AddTool(
        "self.printer.check",
        "Test TCP connectivity to a LAN printer at host:port (2 s timeout) in a background task. "
        "Returns accepted:<request_id> (or busy); result is reported via "
        "notifications/banbanhmi/printer_check.",
        PropertyList({Property("host", kPropertyTypeString).SetMaxLength(kMaxHostBytes),
                      Property("port", kPropertyTypeInteger, 1, 65535)}),
        HandlePrinterCheck);

    ESP_LOGI(kTag, "Registered printer bridge tools (prio=%u, stack=%lu)",
             static_cast<unsigned>(kPrinterTaskPriority),
             static_cast<unsigned long>(kPrinterTaskStackBytes));
}
