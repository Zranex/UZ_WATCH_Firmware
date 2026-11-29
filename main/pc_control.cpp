#include "pc_control.hpp"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include <sys/socket.h>
#include <sys/select.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <errno.h>
#include <unistd.h>
#include <string.h>
#include <stdio.h>

extern "C" {
#include "wifi_manager.h"
#include "ble_manager.h"
}

static const char* TAG = "PC_CTRL";

#define PC_DEFAULT_IP     "192.168.1.193"
#define PC_HTTP_PORT      5000
#define PC_DISCOVER_PORT  5001
#define ESPHOME_SALON_IP  "192.168.1.102"

// Fast non-blocking TCP connect with strict select() timeout!
// CRITICAL on ESP-IDF LwIP: SO_SNDTIMEO does NOT bound blocking connect(), which otherwise hangs >60s
// when PC/ESPHome is powered off (CONFIG_LWIP_TCP_SYNMAXRTX=12) and kills Gemini Live WebSocket!
static int lan_connect_with_timeout(const char* ip, uint16_t port, int connect_timeout_ms, int io_timeout_ms) {
    int sock = socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
    if (sock < 0) return -1;

    struct sockaddr_in dst = {};
    dst.sin_family = AF_INET;
    dst.sin_port = htons(port);
    dst.sin_addr.s_addr = inet_addr(ip);

    int flags = fcntl(sock, F_GETFL, 0);
    if (flags >= 0) {
        fcntl(sock, F_SETFL, flags | O_NONBLOCK);
    }

    int rc = connect(sock, (struct sockaddr*)&dst, sizeof(dst));
    if (rc != 0) {
        if (errno != EINPROGRESS && errno != EALREADY) {
            close(sock);
            return -1;
        }
        fd_set wfds, efds;
        FD_ZERO(&wfds);
        FD_ZERO(&efds);
        FD_SET(sock, &wfds);
        FD_SET(sock, &efds);
        struct timeval tv = {
            .tv_sec = connect_timeout_ms / 1000,
            .tv_usec = (connect_timeout_ms % 1000) * 1000
        };
        int sel = select(sock + 1, nullptr, &wfds, &efds, &tv);
        if (sel <= 0) {
            errno = (sel == 0) ? ETIMEDOUT : errno;
            close(sock);
            return -1;
        }
        int so_err = 0;
        socklen_t err_len = sizeof(so_err);
        if (getsockopt(sock, SOL_SOCKET, SO_ERROR, &so_err, &err_len) != 0 || so_err != 0) {
            errno = so_err ? so_err : ECONNREFUSED;
            close(sock);
            return -1;
        }
    }

    if (flags >= 0) {
        fcntl(sock, F_SETFL, flags & ~O_NONBLOCK);
    }
    int one = 1;
    setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    struct timeval io_tv = {
        .tv_sec = io_timeout_ms / 1000,
        .tv_usec = (io_timeout_ms % 1000) * 1000
    };
    setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &io_tv, sizeof(io_tv));
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &io_tv, sizeof(io_tv));
    return sock;
}

// DESKTOP-948UKTL Ethernet MAC: 50:EB:F6:B9:A5:83
static const uint8_t s_pc_mac[6] = { 0x50, 0xEB, 0xF6, 0xB9, 0xA5, 0x83 };
static char s_cached_pc_ip[32] = PC_DEFAULT_IP;

struct PcAsyncCmd {
    char cmd[256];
};

static QueueHandle_t s_pc_queue = nullptr;
static TaskHandle_t s_pc_task = nullptr;

const char* pc_control_get_cached_ip(void) {
    return s_cached_pc_ip;
}

bool pc_control_esphome(const char* path) {
    if (!path) return false;
    if (!wifi_manager_is_connected()) {
        if (ble_manager_is_connected() && strstr(path, "toggle")) {
            ble_manager_send_media_command("SMART_HOME|LIGHT_1_TOGGLE");
            return true;
        }
        ESP_LOGW(TAG, "ESPHome %s skipped: Wi-Fi not connected", path);
        return false;
    }

    wifi_manager_mark_activity();
    bool ok = false;
    for (int attempt = 0; attempt < 2 && !ok; attempt++) {
        int sock = lan_connect_with_timeout(ESPHOME_SALON_IP, 80, 800, 900);
        if (sock >= 0) {
            char req[192];
            snprintf(req, sizeof(req),
                     "POST %s HTTP/1.1\r\nHost: %s\r\nContent-Length: 0\r\nConnection: close\r\n\r\n",
                     path, ESPHOME_SALON_IP);
            if (send(sock, req, strlen(req), 0) > 0) {
                char rx[96] = {0};
                int r = recv(sock, rx, sizeof(rx) - 1, 0);
                if (r > 0 && (strstr(rx, "200") != nullptr || strstr(rx, "HTTP/1.") != nullptr)) {
                    ok = true;
                    ESP_LOGI(TAG, "ESPHome %s -> OK (attempt %d)", path, attempt + 1);
                } else {
                    ESP_LOGW(TAG, "ESPHome %s bad reply (attempt %d, r=%d, errno=%d)", path, attempt + 1, r, errno);
                }
            }
            close(sock);
        } else {
            ESP_LOGW(TAG, "ESPHome %s connect timeout/failed (attempt %d, errno=%d)", path, attempt + 1, errno);
        }
        if (!ok && attempt == 0) {
            vTaskDelay(pdMS_TO_TICKS(80));
        }
    }
    return ok;
}

bool pc_control_wake_lan(void) {
    if (!wifi_manager_is_connected()) {
        if (ble_manager_is_connected()) {
            ble_manager_send_media_command("SMART_HOME|PC_WAKE");
            return true;
        }
        return false;
    }

    wifi_manager_mark_activity();
    // Build standard 102-byte Wake-on-LAN Magic Packet: 6x 0xFF + 16x MAC
    uint8_t magic[102];
    memset(magic, 0xFF, 6);
    for (int i = 0; i < 16; i++) {
        memcpy(magic + 6 + (i * 6), s_pc_mac, 6);
    }

    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0) return false;

    int broadcast = 1;
    setsockopt(sock, SOL_SOCKET, SO_BROADCAST, &broadcast, sizeof(broadcast));

    const char* targets[3] = { "192.168.1.255", "255.255.255.255", s_cached_pc_ip };
    const uint16_t ports[2] = { 9, 7 };
    bool sent_any = false;
    for (int r = 0; r < 5; r++) {
        for (int t = 0; t < 3; t++) {
            for (int p = 0; p < 2; p++) {
                if (t == 2 && p == 1) continue; // Unicast port 9 is enough
                struct sockaddr_in dst = {};
                dst.sin_family = AF_INET;
                dst.sin_port = htons(ports[p]);
                dst.sin_addr.s_addr = inet_addr(targets[t]);
                if (sendto(sock, magic, sizeof(magic), 0, (struct sockaddr*)&dst, sizeof(dst)) == (ssize_t)sizeof(magic)) {
                    sent_any = true;
                }
            }
        }
        vTaskDelay(pdMS_TO_TICKS(45));
    }
    close(sock);

    // Parallel redundancy: if phone is BLE-connected, also ask Android Companion to broadcast WoL on Wi-Fi!
    if (ble_manager_is_connected()) {
        ble_manager_send_media_command("SMART_HOME|PC_WAKE");
    }

    ESP_LOGI(TAG, "Direct Watch UDP Wake-on-LAN (5x bursts, ports 9+7, bcast+unicast, ble_dup=%d) sent to 50:EB:F6:B9:A5:83 (ok=%d)",
             (int)ble_manager_is_connected(), (int)sent_any);
    return sent_any;
}

static bool pc_discover_ip_udp(void) {
    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0) return false;

    int broadcast = 1;
    setsockopt(sock, SOL_SOCKET, SO_BROADCAST, &broadcast, sizeof(broadcast));
    struct timeval tv = { .tv_sec = 0, .tv_usec = 400000 };
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    const char* probe = "UZ_PC_DISCOVER";
    const char* bcasts[2] = { "192.168.1.255", "255.255.255.255" };
    for (int i = 0; i < 2; i++) {
        struct sockaddr_in dst = {};
        dst.sin_family = AF_INET;
        dst.sin_port = htons(PC_DISCOVER_PORT);
        dst.sin_addr.s_addr = inet_addr(bcasts[i]);
        sendto(sock, probe, strlen(probe), 0, (struct sockaddr*)&dst, sizeof(dst));
    }

    char rx[96] = {0};
    struct sockaddr_in src = {};
    socklen_t srclen = sizeof(src);
    int n = recvfrom(sock, rx, sizeof(rx) - 1, 0, (struct sockaddr*)&src, &srclen);
    close(sock);

    if (n > 11 && strncmp(rx, "UZ_PC_HERE|", 11) == 0) {
        char* p = rx + 11;
        char* sep = strchr(p, '|');
        if (sep) *sep = '\0';
        if (strlen(p) >= 7 && strlen(p) < sizeof(s_cached_pc_ip)) {
            strncpy(s_cached_pc_ip, p, sizeof(s_cached_pc_ip) - 1);
            s_cached_pc_ip[sizeof(s_cached_pc_ip) - 1] = '\0';
            ESP_LOGI(TAG, "Auto-discovered PC Agent IP: %s", s_cached_pc_ip);
            return true;
        }
    }
    ESP_LOGW(TAG, "UDP discovery on port %d got no reply (n=%d, errno=%d)", PC_DISCOVER_PORT, n, errno);
    return false;
}

static bool pc_http_post_cmd(const char* ip, const char* cmd) {
    char* req = (char*)heap_caps_malloc(640, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    char* rx = (char*)heap_caps_malloc(256, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!req) req = (char*)malloc(640);
    if (!rx) rx = (char*)malloc(256);
    if (!req || !rx) {
        free(req);
        free(rx);
        return false;
    }

    bool ok = false;
    int sock = lan_connect_with_timeout(ip, PC_HTTP_PORT, 850, 1800);
    if (sock >= 0) {
        int req_len = snprintf(req, 640,
                               "POST /command HTTP/1.1\r\n"
                               "Host: %s:%d\r\n"
                               "Content-Type: text/plain; charset=utf-8\r\n"
                               "Content-Length: %u\r\n"
                               "Connection: close\r\n\r\n%s",
                               ip, PC_HTTP_PORT, (unsigned)strlen(cmd), cmd);
        if (req_len > 0 && req_len < 640 && send(sock, req, req_len, 0) > 0) {
            memset(rx, 0, 256);
            int r = recv(sock, rx, 255, 0);
            if (r > 0 && strstr(rx, "200") != nullptr) {
                ok = true;
            } else {
                ESP_LOGW(TAG, "PC HTTP POST [%s] bad reply (r=%d, errno=%d, rx='%.60s')", cmd, r, errno, rx);
            }
        } else {
            ESP_LOGW(TAG, "PC HTTP POST [%s] send failed errno=%d", cmd, errno);
        }
        close(sock);
    } else {
        ESP_LOGW(TAG, "PC TCP connect %s:%d timeout/failed errno=%d (fast <850ms)", ip, PC_HTTP_PORT, errno);
    }
    free(req);
    free(rx);
    return ok;
}

static bool pc_http_get_stats_from_ip(const char* ip, char* out_summary, size_t max_len) {
    char* req = (char*)heap_caps_malloc(160, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    char* rx = (char*)heap_caps_malloc(768, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!req) req = (char*)malloc(160);
    if (!rx) rx = (char*)malloc(768);
    if (!req || !rx) {
        free(req);
        free(rx);
        return false;
    }

    bool ok = false;
    int sock = lan_connect_with_timeout(ip, PC_HTTP_PORT, 850, 1800);
    if (sock >= 0) {
        int req_len = snprintf(req, 160,
                               "GET /stats HTTP/1.1\r\nHost: %s:%d\r\nConnection: close\r\n\r\n",
                               ip, PC_HTTP_PORT);
        if (req_len > 0 && send(sock, req, req_len, 0) > 0) {
            memset(rx, 0, 768);
            size_t total = 0;
            while (total + 1 < 768) {
                int r = recv(sock, rx + total, 767 - total, 0);
                if (r <= 0) break;
                total += (size_t)r;
            }
            rx[total] = '\0';
            const char* key = strstr(rx, "\"summary\"");
            if (key) {
                const char* colon = strchr(key + 9, ':');
                const char* q1 = colon ? strchr(colon, '"') : nullptr;
                const char* q2 = q1 ? strchr(q1 + 1, '"') : nullptr;
                if (q1 && q2 && q2 > q1 + 1) {
                    size_t slen = (size_t)(q2 - (q1 + 1));
                    if (slen >= max_len) slen = max_len - 1;
                    memcpy(out_summary, q1 + 1, slen);
                    out_summary[slen] = '\0';
                    ok = true;
                }
            }
        }
        close(sock);
    }
    free(req);
    free(rx);
    return ok;
}

bool pc_control_get_stats(char* out_summary, size_t max_len) {
    if (!out_summary || max_len < 16) return false;
    out_summary[0] = '\0';
    if (!wifi_manager_is_connected()) return false;
    wifi_manager_mark_activity();
    if (pc_http_get_stats_from_ip(s_cached_pc_ip, out_summary, max_len)) {
        ESP_LOGI(TAG, "PC Stats @ %s: %s", s_cached_pc_ip, out_summary);
        return true;
    }
    // Only retry TCP if UDP broadcast discovery proves the PC is actually awake!
    if (pc_discover_ip_udp() && pc_http_get_stats_from_ip(s_cached_pc_ip, out_summary, max_len)) {
        ESP_LOGI(TAG, "PC Stats @ %s (discovered): %s", s_cached_pc_ip, out_summary);
        return true;
    }
    ESP_LOGW(TAG, "PC Stats unreachable on %s:%d (PC offline/agent stopped)", s_cached_pc_ip, PC_HTTP_PORT);
    return false;
}

bool pc_control_send(const char* cmd) {
    if (!cmd || strlen(cmd) == 0) return false;

    if (strcmp(cmd, "PC_WAKE") == 0) {
        return pc_control_wake_lan();
    }

    if (!wifi_manager_is_connected()) {
        ESP_LOGW(TAG, "PC [%s] skipped: Wi-Fi not connected", cmd);
        return false;
    }

    wifi_manager_mark_activity();
    if (pc_http_post_cmd(s_cached_pc_ip, cmd)) {
        ESP_LOGI(TAG, "Direct Watch -> PC [%s] @ %s OK!", cmd, s_cached_pc_ip);
        return true;
    }

    // Fast-fail when PC is off: probe UDP discovery (400ms), ONLY retry TCP if PC actually replied!
    if (pc_discover_ip_udp() && pc_http_post_cmd(s_cached_pc_ip, cmd)) {
        ESP_LOGI(TAG, "Direct Watch -> PC [%s] @ %s (discovered) OK!", cmd, s_cached_pc_ip);
        return true;
    }

    ESP_LOGW(TAG, "Direct Watch -> PC [%s] UNREACHABLE on %s:%d (PC offline/agent stopped)", cmd, s_cached_pc_ip, PC_HTTP_PORT);
    return false;
}

static void pc_async_worker(void* arg) {
    PcAsyncCmd item;
    while (true) {
        if (xQueueReceive(s_pc_queue, &item, portMAX_DELAY) == pdTRUE) {
            // Special composite modes executed directly from UI buttons
            if (strcmp(item.cmd, "COMBO_BREAK") == 0) {
                if (!wifi_manager_is_connected() && !wifi_manager_is_ap_active()) {
                    if (!wifi_manager_is_active()) wifi_manager_start();
                    for (int i = 0; i < 35 && !wifi_manager_is_connected(); i++) vTaskDelay(pdMS_TO_TICKS(200));
                }
                pc_control_send("PC_MODE_BREAK");
                pc_control_esphome("/switch/salon_isigi/turn_on");
                continue;
            }
            if (strcmp(item.cmd, "COMBO_MOVIE") == 0) {
                if (!wifi_manager_is_connected() && !wifi_manager_is_ap_active()) {
                    if (!wifi_manager_is_active()) wifi_manager_start();
                    for (int i = 0; i < 35 && !wifi_manager_is_connected(); i++) vTaskDelay(pdMS_TO_TICKS(200));
                }
                pc_control_send("PC_MODE_MOVIE");
                pc_control_esphome("/switch/salon_isigi/turn_off");
                continue;
            }
            if (strcmp(item.cmd, "LIGHT_TOGGLE") == 0) {
                if (!wifi_manager_is_connected() && !wifi_manager_is_ap_active()) {
                    if (!wifi_manager_is_active()) wifi_manager_start();
                    for (int i = 0; i < 35 && !wifi_manager_is_connected(); i++) vTaskDelay(pdMS_TO_TICKS(200));
                }
                pc_control_esphome("/switch/salon_isigi/toggle");
                continue;
            }

            // Standard PC command: ALWAYS bring up Watch Wi-Fi first for direct LAN control!
            // (Android Companion BLE does not execute PC_* commands; BLE is only a fallback if Wi-Fi fails.)
            if (!wifi_manager_is_connected() && !wifi_manager_is_ap_active()) {
                if (!wifi_manager_is_active()) wifi_manager_start();
                for (int i = 0; i < 35 && !wifi_manager_is_connected(); i++) vTaskDelay(pdMS_TO_TICKS(200));
            }
            pc_control_send(item.cmd);
        }
    }
}

void pc_control_send_async(const char* cmd) {
    if (!cmd || strlen(cmd) == 0) return;
    if (s_pc_queue == nullptr) {
        s_pc_queue = xQueueCreate(8, sizeof(PcAsyncCmd));
    }
    if (s_pc_task == nullptr && s_pc_queue != nullptr) {
        xTaskCreatePinnedToCoreWithCaps(
            pc_async_worker,
            "pc_ctrl_wrk",
            6144,
            nullptr,
            4,
            &s_pc_task,
            1,
            MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT
        );
    }
    if (s_pc_queue != nullptr) {
        PcAsyncCmd item = {};
        strncpy(item.cmd, cmd, sizeof(item.cmd) - 1);
        xQueueSend(s_pc_queue, &item, 0);
    }
}
