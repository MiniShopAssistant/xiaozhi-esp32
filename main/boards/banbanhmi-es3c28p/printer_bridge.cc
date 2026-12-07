#include "printer_bridge.h"

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <esp_wifi.h>

#include <errno.h>
#include <fcntl.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <netdb.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#include <wifi_manager.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "board.h"
#include "cjson_utils.h"
#include "connectivity.h"
#include "settings.h"
#include "system_info.h"

namespace {

constexpr char kTag[] = "PrinterBridge";

// Priority strictly below all audio tasks (opus_codec=2, audio_output=4, audio_input=8).
constexpr UBaseType_t kPrinterTaskPriority = tskIDLE_PRIORITY + 1;
constexpr uint32_t kPrinterTaskStackBytes = 8192;

constexpr uint32_t kPollIntervalMs = 1000;
constexpr uint32_t kErrorBackoffMs = 5000;
constexpr uint32_t kAuthBackoffMs = 30000;

constexpr int kPollHttpTimeoutMs = 5000;
constexpr int kDownloadHttpTimeoutMs = 10000;
constexpr int kTcpConnectTimeoutMs = 2000;
constexpr int kTcpSendTimeoutMs = 5000;

constexpr size_t kMaxPollResponseBytes = 2048;
constexpr size_t kBbp1HeaderBytes = 8;
constexpr size_t kBbp1FrameHeaderBytes = 4;
constexpr size_t kMaxFrameBytes = 4096;
constexpr size_t kTcpWriteChunkBytes = 1024;
constexpr uint8_t kBbp1Version = 1;

constexpr size_t kPrintedHistoryCapacity = 20;
constexpr size_t kMaxIdBytes = 64;
constexpr size_t kMaxUrlBytes = 512;
constexpr size_t kMaxHostBytes = 255;

enum class WorkKind {
    kPrintJob,
    kCheckPrinter,
};

struct PollJob {
    WorkKind kind = WorkKind::kPrintJob;
    std::string id;   // jobId for kPrintJob, requestId for kCheckPrinter
    std::string url;  // download URL for kPrintJob (contains single-use token; never log)
    std::string host;
    int port = 0;
};

struct ServerConfig {
    std::string http_base;
    std::string auth_header;  // contains Bearer token; never log
    std::string device_id;
    std::string client_id;
};

struct PendingResult {
    std::string path;   // e.g. /xiaozhi/print/<jobId>/result
    std::string body;   // JSON payload
    std::string label;  // safe log identifier (no url/token)
};

struct PrintedRecord {
    std::string job_id;
    size_t bytes_written = 0;
    uint32_t elapsed_ms = 0;
};

class PrintedHistory {
public:
    const PrintedRecord* Find(std::string_view job_id) const {
        for (size_t i = 0; i < count_; ++i) {
            if (records_[i].job_id == job_id) {
                return &records_[i];
            }
        }
        return nullptr;
    }

    void Record(const std::string& job_id, size_t bytes_written, uint32_t elapsed_ms) {
        for (size_t i = 0; i < count_; ++i) {
            if (records_[i].job_id == job_id) {
                records_[i].bytes_written = bytes_written;
                records_[i].elapsed_ms = elapsed_ms;
                return;
            }
        }
        PrintedRecord& slot = records_[head_];
        slot.job_id = job_id;
        slot.bytes_written = bytes_written;
        slot.elapsed_ms = elapsed_ms;
        head_ = (head_ + 1) % kPrintedHistoryCapacity;
        if (count_ < kPrintedHistoryCapacity) {
            ++count_;
        }
    }

private:
    std::array<PrintedRecord, kPrintedHistoryCapacity> records_{};
    size_t head_ = 0;
    size_t count_ = 0;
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

enum class PollStatus {
    kJob,
    kNoWork,
    kUnauthorized,
    kError,
};

enum class PostStatus {
    kOk,
    kUnauthorized,
    kRejected,
    kError,
};

struct PrintOutcome {
    bool printed = false;
    const char* error_code = nullptr;
    size_t bytes_written = 0;
    uint32_t elapsed_ms = 0;
};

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

bool StartsWithIgnoreCase(std::string_view text, std::string_view prefix) {
    if (text.size() < prefix.size()) {
        return false;
    }
    for (size_t i = 0; i < prefix.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(text[i])) !=
            std::tolower(static_cast<unsigned char>(prefix[i]))) {
            return false;
        }
    }
    return true;
}

bool IsValidId(std::string_view id) {
    if (id.empty() || id.size() > kMaxIdBytes) {
        return false;
    }
    return std::all_of(id.begin(), id.end(), [](unsigned char c) {
        return std::isalnum(c) || c == '-' || c == '_' || c == '.';
    });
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
    if (StartsWithIgnoreCase(url, "http://")) {
        scheme_len = 7;
    } else if (StartsWithIgnoreCase(url, "https://")) {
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

bool ExtractPort(const cJSON* item, int& out_port) {
    if (!cJSON_IsNumber(item)) {
        return false;
    }
    const double val = item->valuedouble;
    if (val < 1.0 || val > 65535.0) {
        return false;
    }
    const int port = static_cast<int>(val);
    if (static_cast<double>(port) != val) {
        return false;
    }
    out_port = port;
    return true;
}

// Derive HTTP_BASE from the saved WebSocket URL: ws->http, wss->https, path/query stripped.
std::string DeriveHttpBase(std::string_view ws_url) {
    if (ws_url.empty() || ws_url.size() > kMaxUrlBytes) {
        return {};
    }
    std::string base;
    size_t authority_start = 0;
    if (StartsWithIgnoreCase(ws_url, "wss://")) {
        base = "https://";
        authority_start = 6;
    } else if (StartsWithIgnoreCase(ws_url, "ws://")) {
        base = "http://";
        authority_start = 5;
    } else {
        return {};
    }

    const size_t authority_end = ws_url.find_first_of("/?#", authority_start);
    const std::string_view authority =
        authority_end == std::string_view::npos
            ? ws_url.substr(authority_start)
            : ws_url.substr(authority_start, authority_end - authority_start);
    if (authority.empty()) {
        return {};
    }
    const bool has_bad_char = std::any_of(authority.begin(), authority.end(), [](unsigned char c) {
        return std::isspace(c) || std::iscntrl(c);
    });
    if (has_bad_char) {
        return {};
    }

    base.append(authority.data(), authority.size());
    return base;
}

bool LoadServerConfig(ServerConfig& out) {
    // Same NVS namespace/keys and Authorization/Device-Id/Client-Id headers as websocket_protocol.cc.
    Settings settings("websocket", false);
    const std::string ws_url = settings.GetString("url");
    std::string token = settings.GetString("token");
    if (ws_url.empty() || token.empty()) {
        return false;
    }

    std::string http_base = DeriveHttpBase(ws_url);
    if (http_base.empty()) {
        return false;
    }

    if (token.find(' ') == std::string::npos) {
        token = "Bearer " + token;
    }

    out.http_base = std::move(http_base);
    out.auth_header = std::move(token);
    out.device_id = SystemInfo::GetMacAddress();
    out.client_id = Board::GetInstance().GetUuid();
    return !out.device_id.empty() && !out.client_id.empty();
}

void SetDeviceHeaders(Http* http, const ServerConfig& config) {
    http->SetHeader("Authorization", config.auth_header);
    http->SetHeader("Device-Id", config.device_id);
    http->SetHeader("Client-Id", config.client_id);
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

bool ReadHttpBodyBounded(Http* http, std::string& out, size_t max_bytes) {
    out.clear();
    char chunk[256];
    while (true) {
        auto ret = http->Read(chunk, sizeof(chunk));
        if (!ret) {
            return false;
        }
        if (*ret <= 0) {
            return true;
        }
        const size_t n = static_cast<size_t>(*ret);
        if (out.size() + n > max_bytes) {
            return false;
        }
        out.append(chunk, n);
    }
}

bool ParsePollResponse(const std::string& body, PollJob& out_job) {
    CJsonUniquePtr root(cJSON_ParseWithLength(body.data(), body.size()));
    if (root == nullptr || !cJSON_IsObject(root.get())) {
        return false;
    }

    const cJSON* kind_item = cJSON_GetObjectItemCaseSensitive(root.get(), "kind");
    if (!cJSON_IsString(kind_item) || kind_item->valuestring == nullptr) {
        return false;
    }

    const cJSON* host_item = cJSON_GetObjectItemCaseSensitive(root.get(), "host");
    const cJSON* port_item = cJSON_GetObjectItemCaseSensitive(root.get(), "port");
    if (!cJSON_IsString(host_item) || host_item->valuestring == nullptr) {
        return false;
    }
    int port = 0;
    if (!ExtractPort(port_item, port)) {
        return false;
    }
    const std::string_view host(host_item->valuestring);
    if (!IsValidHost(host)) {
        return false;
    }

    if (std::strcmp(kind_item->valuestring, "check") == 0) {
        const cJSON* req_item = cJSON_GetObjectItemCaseSensitive(root.get(), "requestId");
        if (!cJSON_IsString(req_item) || req_item->valuestring == nullptr ||
            !IsValidId(req_item->valuestring)) {
            return false;
        }
        out_job.kind = WorkKind::kCheckPrinter;
        out_job.id = req_item->valuestring;
        out_job.url.clear();
        out_job.host.assign(host.data(), host.size());
        out_job.port = port;
        return true;
    }

    if (std::strcmp(kind_item->valuestring, "print") == 0) {
        const cJSON* job_item = cJSON_GetObjectItemCaseSensitive(root.get(), "jobId");
        const cJSON* url_item = cJSON_GetObjectItemCaseSensitive(root.get(), "url");
        if (!cJSON_IsString(job_item) || job_item->valuestring == nullptr ||
            !IsValidId(job_item->valuestring)) {
            return false;
        }
        if (!cJSON_IsString(url_item) || url_item->valuestring == nullptr ||
            !IsValidHttpUrl(url_item->valuestring)) {
            return false;
        }
        out_job.kind = WorkKind::kPrintJob;
        out_job.id = job_item->valuestring;
        out_job.url = url_item->valuestring;
        out_job.host.assign(host.data(), host.size());
        out_job.port = port;
        return true;
    }

    return false;
}

// One keep-alive client for poll and result requests: polling every second must not open a new
// TCP/TLS connection each time (CPU and heap churn while audio runs). HttpClient reuses the
// connection only when the previous response was fully read; otherwise it reconnects itself.
Http* ApiClient(NetworkInterface* network, std::unique_ptr<Http>& client) {
    if (!client) {
        client = network->CreateHttp(0);
        if (client) {
            client->SetKeepAlive(true);
        }
    }
    return client.get();
}

void ResetApiClient(std::unique_ptr<Http>& client) {
    if (client) {
        client->Close();
        client.reset();
    }
}

// `reached` is set when the server answered with any HTTP status (the board's liveness signal, connectivity.h).
PollStatus PollOnce(NetworkInterface* network, std::unique_ptr<Http>& client,
                    const ServerConfig& config, PollJob& out_job, bool& reached) {
    reached = false;
    Http* http = ApiClient(network, client);
    if (http == nullptr) {
        ESP_LOGE(kTag, "poll: failed to create HTTP client");
        return PollStatus::kError;
    }

    http->SetTimeout(kPollHttpTimeoutMs);
    SetDeviceHeaders(http, config);
    http->SetHeader("Accept", "application/json");
    http->SetHeader("Accept-Encoding", "identity");

    const std::string poll_url = config.http_base + "/xiaozhi/print/poll";
    const int64_t poll_t0_us = esp_timer_get_time();
    auto log_slow_poll = [&](const char* what) {
        const int ms = static_cast<int>((esp_timer_get_time() - poll_t0_us) / 1000);
        if (ms >= 400) {
            ESP_LOGW(kTag, "poll slow: %s after %d ms", what, ms);
        }
    };
    if (auto opened = http->Open("GET", poll_url); !opened) {
        log_slow_poll("open failed");
        ResetApiClient(client);
        ESP_LOGW(kTag, "poll: HTTP open failed");
        return PollStatus::kError;
    }

    auto status_code = http->GetStatusCode();
    log_slow_poll(status_code ? "ok" : "status read failed");
    if (!status_code) {
        ResetApiClient(client);
        ESP_LOGW(kTag, "poll: HTTP status read failed");
        return PollStatus::kError;
    }
    reached = true;

    if (*status_code == 204) {
        return PollStatus::kNoWork;  // keep the connection for the next poll
    }
    if (*status_code == 401) {
        ResetApiClient(client);
        ESP_LOGW(kTag, "poll: HTTP 401 unauthorized");
        return PollStatus::kUnauthorized;
    }
    if (*status_code != 200) {
        ResetApiClient(client);
        ESP_LOGW(kTag, "poll: HTTP status=%d", *status_code);
        return PollStatus::kError;
    }

    std::string body;
    const bool read_ok = ReadHttpBodyBounded(http, body, kMaxPollResponseBytes);
    if (!read_ok) {
        ResetApiClient(client);
        ESP_LOGW(kTag, "poll: HTTP body read failed or exceeded limit");
        return PollStatus::kError;
    }

    // Never log body (print jobs contain a single-use download URL with token).
    if (!ParsePollResponse(body, out_job)) {
        ESP_LOGW(kTag, "poll: invalid JSON job payload");
        return PollStatus::kError;
    }

    return PollStatus::kJob;
}

std::string BuildPrintResultJson(const PrintOutcome& outcome) {
    CJsonUniquePtr root(cJSON_CreateObject());
    if (root == nullptr) {
        return {};
    }
    cJSON_AddStringToObject(root.get(), "result", outcome.printed ? "printed" : "failed");
    if (!outcome.printed && outcome.error_code != nullptr) {
        cJSON_AddStringToObject(root.get(), "code", outcome.error_code);
    }
    cJSON_AddNumberToObject(root.get(), "bytes", static_cast<double>(outcome.bytes_written));
    cJSON_AddNumberToObject(root.get(), "ms", static_cast<double>(outcome.elapsed_ms));

    CJsonStringUniquePtr encoded(cJSON_PrintUnformatted(root.get()));
    if (encoded == nullptr) {
        return {};
    }
    return std::string(encoded.get());
}

std::string BuildCheckResultJson(bool ok, uint32_t elapsed_ms, const char* error_code) {
    CJsonUniquePtr root(cJSON_CreateObject());
    if (root == nullptr) {
        return {};
    }
    cJSON_AddBoolToObject(root.get(), "ok", ok);
    cJSON_AddNumberToObject(root.get(), "ms", static_cast<double>(elapsed_ms));
    if (!ok && error_code != nullptr) {
        cJSON_AddStringToObject(root.get(), "code", error_code);
    }

    CJsonStringUniquePtr encoded(cJSON_PrintUnformatted(root.get()));
    if (encoded == nullptr) {
        return {};
    }
    return std::string(encoded.get());
}

PostStatus PostResultOnce(NetworkInterface* network, std::unique_ptr<Http>& client,
                          const ServerConfig& config, const PendingResult& result) {
    Http* http = ApiClient(network, client);
    if (http == nullptr) {
        ESP_LOGE(kTag, "post %s: failed to create HTTP client", result.label.c_str());
        return PostStatus::kError;
    }

    http->SetTimeout(kPollHttpTimeoutMs);
    SetDeviceHeaders(http, config);
    http->SetHeader("Content-Type", "application/json");
    http->SetContent(std::string(result.body));

    const std::string post_url = config.http_base + result.path;
    if (auto opened = http->Open("POST", post_url); !opened) {
        ResetApiClient(client);
        ESP_LOGW(kTag, "post %s: HTTP open failed", result.label.c_str());
        return PostStatus::kError;
    }

    auto status_code = http->GetStatusCode();
    if (!status_code || *status_code != 204) {
        // Only an empty 204 leaves the connection reusable; anything else starts fresh.
        ResetApiClient(client);
    }
    if (!status_code) {
        ESP_LOGW(kTag, "post %s: HTTP status read failed", result.label.c_str());
        return PostStatus::kError;
    }
    if (*status_code >= 200 && *status_code < 300) {
        return PostStatus::kOk;
    }
    if (*status_code == 401) {
        ESP_LOGW(kTag, "post %s: HTTP 401 unauthorized", result.label.c_str());
        return PostStatus::kUnauthorized;
    }
    if (*status_code == 400) {
        ESP_LOGE(kTag, "post %s: HTTP 400 bad request (dropping result)", result.label.c_str());
        return PostStatus::kRejected;
    }
    ESP_LOGW(kTag, "post %s: HTTP status=%d", result.label.c_str(), *status_code);
    return PostStatus::kError;
}

PostStatus PostResultWithRetries(NetworkInterface* network, std::unique_ptr<Http>& client,
                                 const ServerConfig& config, const PendingResult& result) {
    static constexpr uint32_t kRetryDelaysMs[] = {1000, 3000};
    constexpr size_t kMaxAttempts = 3;

    for (size_t attempt = 0; attempt < kMaxAttempts; ++attempt) {
        if (attempt > 0) {
            vTaskDelay(pdMS_TO_TICKS(kRetryDelaysMs[attempt - 1]));
            if (!WifiManager::GetInstance().IsConnected()) {
                return PostStatus::kError;
            }
        }
        const PostStatus status = PostResultOnce(network, client, config, result);
        if (status != PostStatus::kError) {
            return status;
        }
    }
    return PostStatus::kError;
}

constexpr size_t kMaxStreamBytes = 256 * 1024;

/** A whole BBP1 stream held in RAM (PSRAM when present), grown while it downloads. */
struct StreamBuffer {
    uint8_t* data = nullptr;
    size_t len = 0;
    size_t cap = 0;
    ~StreamBuffer() { heap_caps_free(data); }
    bool Reserve(size_t want) {
        if (want <= cap) {
            return true;
        }
        size_t next = cap == 0 ? 32 * 1024 : cap * 2;
        while (next < want) {
            next *= 2;
        }
        auto* grown = static_cast<uint8_t*>(
            heap_caps_realloc(data, next, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (grown == nullptr) {
            grown = static_cast<uint8_t*>(heap_caps_realloc(data, next, MALLOC_CAP_8BIT));
        }
        if (grown == nullptr) {
            return false;
        }
        data = grown;
        cap = next;
        return true;
    }
};

bool DownloadAll(Http* http, StreamBuffer& out) {
    for (;;) {
        if (!out.Reserve(out.len + 4096)) {
            return false;
        }
        auto ret = http->Read(reinterpret_cast<char*>(out.data + out.len), out.cap - out.len);
        if (!ret) {
            return false;
        }
        if (*ret <= 0) {
            return out.len > 0;  // clean end of body
        }
        out.len += static_cast<size_t>(*ret);
        if (out.len > kMaxStreamBytes) {
            return false;
        }
    }
}

PrintOutcome ExecutePrintJob(NetworkInterface* network, std::unique_ptr<Http>& api_client,
                             const ServerConfig& config, const PollJob& job, uint8_t* frame_buf) {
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

    // Reuse the keep-alive connection the poll already holds: a fresh HTTPS connection costs a TLS handshake
    // (seconds on the ESP32) before the first byte of the label. A reused connection the server already closed
    // fails at Open, before the request is sent, so one retry on a fresh connection is safe.
    const int64_t open_start_us = esp_timer_get_time();
    Http* http = nullptr;
    bool opened_ok = false;
    for (int attempt = 0; attempt < 2 && !opened_ok; ++attempt) {
        http = ApiClient(network, api_client);
        if (http == nullptr) {
            ESP_LOGE(kTag, "job=%s failed to create HTTP client", job.id.c_str());
            return finish(false, "download_failed", 0);
        }
        http->SetTimeout(kDownloadHttpTimeoutMs);
        SetDeviceHeaders(http, config);
        http->SetHeader("Accept", "application/vnd.banbanhmi.print-stream");
        http->SetHeader("Accept-Encoding", "identity");
        // Never log job.url (contains single-use download token).
        const int64_t attempt_t0_us = esp_timer_get_time();
        if (auto opened = http->Open("GET", job.url); opened) {
            opened_ok = true;
        } else {
            ResetApiClient(api_client);
        }
        ESP_LOGI(kTag, "job=%s open attempt=%d ok=%d in %d ms", job.id.c_str(), attempt,
                 opened_ok ? 1 : 0, static_cast<int>((esp_timer_get_time() - attempt_t0_us) / 1000));
    }
    if (!opened_ok) {
        ESP_LOGW(kTag, "job=%s HTTP open failed", job.id.c_str());
        return finish(false, "download_failed", 0);
    }

    auto status_code = http->GetStatusCode();
    if (!status_code || *status_code != 200) {
        ESP_LOGW(kTag, "job=%s HTTP status=%d", job.id.c_str(), status_code ? *status_code : -1);
        ResetApiClient(api_client);
        return finish(false, "download_failed", 0);
    }
    ESP_LOGI(kTag, "job=%s open+status in %d ms", job.id.c_str(),
             static_cast<int>((esp_timer_get_time() - open_start_us) / 1000));

    // The board never uses Wi-Fi modem sleep (BanBanhMiEs3c28pBoard::SetPowerSaveLevel), so there is nothing to
    // switch here. The old save/force-NONE/restore raced with the app's own power-save changes and could put
    // MAX_MODEM back under a live voice WebSocket.

    // Phase 1: download the whole BBP1 stream into RAM, so the printer is never waiting on the network
    // and nothing interleaves with the paced writes of phase 2.
    StreamBuffer stream;
    const int64_t dl_start_us = esp_timer_get_time();
    if (!DownloadAll(http, stream)) {
        ESP_LOGW(kTag, "job=%s download failed after %u bytes", job.id.c_str(),
                 static_cast<unsigned>(stream.len));
        ResetApiClient(api_client);
        return finish(false, "download_failed", 0);
    }
    ESP_LOGI(kTag, "job=%s downloaded %u bytes in %d ms", job.id.c_str(),
             static_cast<unsigned>(stream.len),
             static_cast<int>((esp_timer_get_time() - dl_start_us) / 1000));

    const uint8_t* p = stream.data;
    size_t left = stream.len;
    if (left < kBbp1HeaderBytes || p[0] != 'B' || p[1] != 'B' || p[2] != 'P' || p[3] != '1' ||
        p[4] != kBbp1Version || p[5] != 0) {
        ESP_LOGW(kTag, "job=%s invalid BBP1 header", job.id.c_str());
        return finish(false, "bad_stream", 0);
    }
    const uint16_t frame_count = ReadLe16(p + 6);
    p += kBbp1HeaderBytes;
    left -= kBbp1HeaderBytes;
    if (frame_count == 0) {
        ESP_LOGW(kTag, "job=%s empty BBP1 stream", job.id.c_str());
        return finish(false, "bad_stream", 0);
    }

    // Validate every frame before the first byte reaches the printer: a bad stream must not leave the
    // printer half way through a raster command.
    {
        const uint8_t* q = p;
        size_t rest = left;
        for (uint16_t i = 0; i < frame_count; ++i) {
            if (rest < kBbp1FrameHeaderBytes) {
                ESP_LOGW(kTag, "job=%s truncated frame header idx=%u", job.id.c_str(),
                         static_cast<unsigned>(i));
                return finish(false, "bad_stream", 0);
            }
            const uint16_t len = ReadLe16(q);
            if (len < 1 || len > kMaxFrameBytes || rest < kBbp1FrameHeaderBytes + len) {
                ESP_LOGW(kTag, "job=%s invalid or truncated frame idx=%u len=%u", job.id.c_str(),
                         static_cast<unsigned>(i), static_cast<unsigned>(len));
                return finish(false, "bad_stream", 0);
            }
            q += kBbp1FrameHeaderBytes + len;
            rest -= kBbp1FrameHeaderBytes + len;
        }
    }

    // Phase 2: paced writes straight from RAM.
    size_t total_bytes = 0;
    for (uint16_t i = 0; i < frame_count; ++i) {
        const uint16_t frame_len = ReadLe16(p);
        const uint16_t pause_ms = ReadLe16(p + 2);
        const uint8_t* body = p + kBbp1FrameHeaderBytes;

        const int64_t write_start_us = esp_timer_get_time();
        if (!TcpWriteChunked(sock.get(), body, frame_len)) {
            ESP_LOGW(kTag, "job=%s TCP write failed idx=%u errno=%d", job.id.c_str(),
                     static_cast<unsigned>(i), errno);
            return finish(false, "write_failed", total_bytes);
        }
        total_bytes += frame_len;
        ESP_LOGI(kTag, "job=%s frame idx=%u/%u len=%u pause=%u write_ms=%d", job.id.c_str(),
                 static_cast<unsigned>(i), static_cast<unsigned>(frame_count),
                 static_cast<unsigned>(frame_len), static_cast<unsigned>(pause_ms),
                 static_cast<int>((esp_timer_get_time() - write_start_us) / 1000));

        DelayAtLeastMs(pause_ms);
        p += kBbp1FrameHeaderBytes + frame_len;
    }

    sock.Close();
    { return finish(true, nullptr, total_bytes); }
}

PendingResult ExecutePrinterCheck(const PollJob& job) {
    const int64_t start_us = esp_timer_get_time();
    TcpConnectError connect_err = TcpConnectError::kNone;
    SocketGuard sock(
        TcpConnectWithTimeout(job.host, job.port, kTcpConnectTimeoutMs, connect_err));
    const bool ok = (sock.get() >= 0);
    sock.Close();

    const int64_t elapsed_us = esp_timer_get_time() - start_us;
    const uint32_t elapsed_ms = elapsed_us > 0 ? static_cast<uint32_t>(elapsed_us / 1000) : 0;
    const char* code = ok ? nullptr : TcpConnectErrorCode(connect_err);

    ESP_LOGI(kTag, "check id=%s host=%s port=%d ok=%d ms=%lu code=%s", job.id.c_str(),
             job.host.c_str(), job.port, ok ? 1 : 0, static_cast<unsigned long>(elapsed_ms),
             code != nullptr ? code : "none");

    PendingResult result;
    result.path = "/xiaozhi/print/check/" + job.id + "/result";
    result.body = BuildCheckResultJson(ok, elapsed_ms, code);
    result.label = "check id=" + job.id;
    return result;
}

// Waits up to `ms`, returning early when TriggerConnectivityProbeNow() (the THỬ LẠI button) wakes this task.
void WaitOrWake(uint32_t ms) { ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(ms)); }

void WorkerTaskEntry(void*) {
    const TaskHandle_t self_task = xTaskGetCurrentTaskHandle();
    SetConnectivityWaker([self_task]() { xTaskNotifyGive(self_task); });

    std::unique_ptr<uint8_t[]> frame_buf(new (std::nothrow) uint8_t[kMaxFrameBytes]);
    if (!frame_buf) {
        ESP_LOGE(kTag, "Failed to allocate 4 KB BBP1 frame buffer");
    }

    static PrintedHistory printed_history;
    std::optional<PendingResult> pending_result;
    std::unique_ptr<Http> api_client;  // keep-alive connection for poll + results

    // Read from NVS once and again only after a 401 or a failed poll (flash reads stall both cores' caches;
    // this loop runs every second). The token and URL change only on activation.
    std::optional<ServerConfig> cached_config;
    bool wifi_was_connected = false;

    for (;;) {
        if (!WifiManager::GetInstance().IsConnected()) {
            ResetApiClient(api_client);
            // Before the first connection the board is still booting or in Wi-Fi setup, which has its own screen;
            // only a later loss of Wi-Fi counts as "offline".
            if (wifi_was_connected) {
                ReportServerContact(false);
            }
            WaitOrWake(kPollIntervalMs);
            continue;
        }
        wifi_was_connected = true;

        if (!cached_config.has_value()) {
            ServerConfig loaded;
            if (!LoadServerConfig(loaded)) {
                WaitOrWake(kPollIntervalMs);
                continue;
            }
            cached_config = std::move(loaded);
        }
        const ServerConfig& config = *cached_config;

        auto* network = Board::GetInstance().GetNetwork();
        if (network == nullptr) {
            vTaskDelay(pdMS_TO_TICKS(kPollIntervalMs));
            continue;
        }

        if (pending_result.has_value()) {
            const PostStatus post_status = PostResultWithRetries(network, api_client, config, *pending_result);
            if (post_status == PostStatus::kOk || post_status == PostStatus::kRejected) {
                pending_result.reset();
            } else if (post_status == PostStatus::kUnauthorized) {
                cached_config.reset();
                WaitOrWake(kAuthBackoffMs);
                continue;
            } else {
                WaitOrWake(kErrorBackoffMs);
                continue;
            }
        }

        PollJob job;
        bool reached = false;
        PollStatus poll_status = PollOnce(network, api_client, config, job, reached);
        if (poll_status == PollStatus::kError) {
            // A reused keep-alive connection that the server side already closed fails the request; PollOnce
            // dropped it, so one immediate retry opens a fresh connection instead of waiting out the backoff.
            poll_status = PollOnce(network, api_client, config, job, reached);
        }
        ReportServerContact(reached);
        if (poll_status == PollStatus::kNoWork) {
            WaitOrWake(kPollIntervalMs);
            continue;
        }
        if (poll_status == PollStatus::kUnauthorized) {
            cached_config.reset();
            WaitOrWake(kAuthBackoffMs);
            continue;
        }
        if (poll_status != PollStatus::kJob) {
            if (!reached) {
                cached_config.reset();
            }
            WaitOrWake(kErrorBackoffMs);
            continue;
        }

        PendingResult result;
        if (job.kind == WorkKind::kCheckPrinter) {
            result = ExecutePrinterCheck(job);
        } else {
            PrintOutcome outcome;
            if (const PrintedRecord* prior = printed_history.Find(job.id); prior != nullptr) {
                ESP_LOGI(kTag, "print duplicate job=%s (skipping reprint)", job.id.c_str());
                outcome = PrintOutcome{true, nullptr, prior->bytes_written, prior->elapsed_ms};
            } else {
                ESP_LOGI(kTag, "print start job=%s host=%s port=%d", job.id.c_str(),
                         job.host.c_str(), job.port);
                outcome = ExecutePrintJob(network, api_client, config, job, frame_buf.get());
                ESP_LOGI(kTag, "print done job=%s result=%s code=%s bytes=%lu ms=%lu",
                         job.id.c_str(), outcome.printed ? "printed" : "failed",
                         outcome.error_code != nullptr ? outcome.error_code : "none",
                         static_cast<unsigned long>(outcome.bytes_written),
                         static_cast<unsigned long>(outcome.elapsed_ms));
                if (outcome.printed) {
                    printed_history.Record(job.id, outcome.bytes_written, outcome.elapsed_ms);
                }
            }
            result.path = "/xiaozhi/print/" + job.id + "/result";
            result.body = BuildPrintResultJson(outcome);
            result.label = "print job=" + job.id;
        }

        if (result.body.empty()) {
            ESP_LOGE(kTag, "post %s: failed to serialize result JSON", result.label.c_str());
            vTaskDelay(pdMS_TO_TICKS(kErrorBackoffMs));
            continue;
        }

        const PostStatus post_status = PostResultWithRetries(network, api_client, config, result);
        if (post_status == PostStatus::kUnauthorized) {
            pending_result = std::move(result);
            cached_config.reset();
            WaitOrWake(kAuthBackoffMs);
        } else if (post_status == PostStatus::kError) {
            pending_result = std::move(result);
            WaitOrWake(kErrorBackoffMs);
        }
    }
}

}  // namespace

void StartPrinterBridge() {
    static bool started = false;
    if (started) {
        return;
    }
    started = true;

    const BaseType_t created =
        xTaskCreate(WorkerTaskEntry, "printer_bridge", kPrinterTaskStackBytes, nullptr,
                    kPrinterTaskPriority, nullptr);
    if (created != pdPASS) {
        started = false;
        ESP_LOGE(kTag, "Failed to create printer_bridge task");
        return;
    }

    // The shared HTTP client logs every reused connection at INFO; with a 1 s poll that floods
    // the serial log. Keep its warnings and errors.
    esp_log_level_set("HttpClient", ESP_LOG_WARN);

    ESP_LOGI(kTag, "Started printer_bridge polling task (prio=%u, stack=%lu)",
             static_cast<unsigned>(kPrinterTaskPriority),
             static_cast<unsigned long>(kPrinterTaskStackBytes));
}
