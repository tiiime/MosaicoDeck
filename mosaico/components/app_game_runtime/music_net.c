// SPDX-License-Identifier: Apache-2.0

#include "private/music_net.h"
#include "../app_game/include/music_protocol.h"

#include <errno.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_sleep.h"
#include "esp_wifi.h"
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/inet.h"
#include "lwip/netdb.h"
#include "lwip/sockets.h"
#include "mbedtls/platform_util.h"
#include "mdns.h"
#include "nvs.h"

static const char *TAG = "music_net";
static const char *NVS_NAMESPACE = "music_net";

#define WIFI_AP_CACHE_MAGIC 0x57415031u /* "WAP1" */

typedef struct {
    uint32_t magic;
    uint32_t ssid_hash;
    uint8_t bssid[6];
    uint8_t channel;
    uint8_t reserved;
} wifi_ap_cache_t;

enum {
    NET_TASK_STACK = 8192,
    NET_TASK_PRIO = 3,
    ASSET_TASK_STACK = 8192,
    ASSET_TASK_PRIO = 3,
    NET_CMD_QUEUE_LEN = 16,
    NET_WS_RX_CAP = 8192,
    NET_HTTP_TIMEOUT_MS = 3500,
    NET_FAST_CONNECT_MS = 1200,
    NET_WS_CONNECT_MS = 2500,
    NET_MDNS_TIMEOUT_MS = 1500,
    NET_WS_SELECT_US = 20000,
    WIFI_BIT_CONNECTED = BIT0,
    ASSET_SLOT_COUNT = 3,
};

typedef struct {
    music_asset_kind_t kind;
    const char *path_prefix;
} asset_slot_desc_t;

/* Latency-priority order: CoreText CJK glyph pack -> 120x120 JPEG preview -> 480x480 HD JPEG. */
static const asset_slot_desc_t k_asset_slots[ASSET_SLOT_COUNT] = {
    {MUSIC_ASSET_GLYPHS, "glyphs"},
    {MUSIC_ASSET_COVER_PREVIEW, "artwork"},
    {MUSIC_ASSET_COVER_HD, "artwork"},
};

typedef struct {
    int16_t queue_index;
    char hash[MUSIC_STR_HASH_MAX];
} wall_manifest_entry_t;

struct music_net_t {
    music_net_config_t config;
    SemaphoreHandle_t mutex;
    SemaphoreHandle_t wifi_lock;
    EventGroupHandle_t wifi_events;
    QueueHandle_t cmd_queue;
    TaskHandle_t task;
    TaskHandle_t asset_task;
    SemaphoreHandle_t resume_sem;
    esp_netif_t *sta_netif;
    esp_event_handler_instance_t wifi_handler;
    esp_event_handler_instance_t ip_handler;
    atomic_bool stop_requested;
    atomic_bool reconnect_requested;
    atomic_bool suspend_requested;
    atomic_bool suspended_ack;
    atomic_bool resume_hold;
    atomic_bool wifi_init_done;
    atomic_bool using_fast_ap_hint;
    uint64_t resume_hold_since_ms;
    bool wifi_configured;
    bool wifi_started;
    bool mdns_ready;
    uint32_t wifi_ssid_hash;
    wifi_ap_cache_t cached_ap;
    bool has_cached_ap;
    char pending_ssid[33];
    char pending_pass[65];

    music_snapshot_t snapshot;
    music_snapshot_t rx_snapshot;

    /* Shared wanted-asset state (guarded by mutex) */
    char asset_host[64];
    uint16_t asset_port;
    char wanted_hashes[ASSET_SLOT_COUNT][MUSIC_STR_HASH_MAX];

    /* Owned solely by music_asset_task */
    char applied_hashes[ASSET_SLOT_COUNT][MUSIC_STR_HASH_MAX];
    atomic_bool wall_active;
    wall_manifest_entry_t wall_manifest[MUSIC_WALL_MANIFEST_MAX];
    uint8_t wall_manifest_count;
    uint16_t wall_last_queue_total;
    uint64_t wall_last_manifest_ms;
    uint64_t wall_last_swap_ms;
    char wall_slot_hash[MUSIC_WALL_TILE_COUNT][MUSIC_STR_HASH_MAX];
    int8_t wall_prev_slot_a;
    int8_t wall_prev_slot_b;
    uint32_t wall_rng;

    /* Owned solely by music_net_task */
    char ws_rx_buf[NET_WS_RX_CAP];
    char static_host[64];
    char resolved_host[64];
    uint16_t resolved_port;
    char cached_host[64];
    uint16_t cached_port;
    char pair_token[40];
    char device_id[36];
    bool host_clock_valid;
    int64_t host_clock_offset_ms;
};

static uint32_t fnv1a_32(const char *s)
{
    uint32_t h = 2166136261u;
    if (!s) return h;
    while (*s) {
        h ^= (uint8_t)(*s++);
        h *= 16777619u;
    }
    return h;
}

static uint64_t monotonic_ms(void)
{
    return (uint64_t)(esp_timer_get_time() / 1000LL);
}

static void notify_state_changed(music_net_handle_t net)
{
    if (net->config.state_cb) {
        net->config.state_cb(net->config.state_ctx);
    }
}

static void set_conn_status(music_net_handle_t net,
                            music_conn_state_t state,
                            const char *status_text)
{
    if (atomic_load(&net->resume_hold) && state != MUSIC_CONN_CONNECTED) {
        return;
    }
    xSemaphoreTake(net->mutex, portMAX_DELAY);
    net->snapshot.conn_state = state;
    if (status_text) {
        snprintf(net->snapshot.status_text, sizeof(net->snapshot.status_text), "%s", status_text);
    }
    if (state == MUSIC_CONN_CONNECTED) {
        atomic_store(&net->resume_hold, false);
    }
    xSemaphoreGive(net->mutex);
    notify_state_changed(net);
}

static void load_cached_host(music_net_handle_t net)
{
    uint8_t mac[6] = {0};
    if (esp_read_mac(mac, ESP_MAC_WIFI_STA) == ESP_OK) {
        snprintf(net->device_id, sizeof(net->device_id),
                 "mosaico-%02x%02x%02x%02x%02x%02x",
                 mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    } else {
        snprintf(net->device_id, sizeof(net->device_id), "mosaico-unknown");
    }
    net->cached_port = net->config.port ? net->config.port : 19780u;

    nvs_handle_t nvs = 0;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &nvs) != ESP_OK) {
        return;
    }
    size_t len = sizeof(net->cached_host);
    if (nvs_get_str(nvs, "host", net->cached_host, &len) != ESP_OK) {
        net->cached_host[0] = '\0';
    }
    uint16_t port = 0;
    if (nvs_get_u16(nvs, "port", &port) == ESP_OK && port > 0) {
        net->cached_port = port;
    }
    len = sizeof(net->pair_token);
    if (nvs_get_str(nvs, "pair_token", net->pair_token, &len) != ESP_OK) {
        net->pair_token[0] = '\0';
    }
    wifi_ap_cache_t ap = {0};
    size_t ap_len = sizeof(ap);
    if (nvs_get_blob(nvs, "wifi_ap", &ap, &ap_len) == ESP_OK &&
        ap_len == sizeof(ap) && ap.magic == WIFI_AP_CACHE_MAGIC &&
        ap.channel >= 1u && ap.channel <= 14u) {
        net->cached_ap = ap;
        net->has_cached_ap = true;
    }
    nvs_close(nvs);
    if (net->cached_host[0]) {
        ESP_LOGI(TAG, "Loaded cached Mac Core %s:%u from NVS",
                 net->cached_host, (unsigned)net->cached_port);
    }
}

static void save_cached_ap(music_net_handle_t net, const uint8_t bssid[6], uint8_t channel)
{
    if (!bssid || channel < 1u || channel > 14u) {
        return;
    }
    if (net->has_cached_ap &&
        net->cached_ap.ssid_hash == net->wifi_ssid_hash &&
        net->cached_ap.channel == channel &&
        memcmp(net->cached_ap.bssid, bssid, 6) == 0) {
        return;
    }
    wifi_ap_cache_t ap = {
        .magic = WIFI_AP_CACHE_MAGIC,
        .ssid_hash = net->wifi_ssid_hash,
        .channel = channel,
        .reserved = 0,
    };
    memcpy(ap.bssid, bssid, 6);
    nvs_handle_t nvs = 0;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs) != ESP_OK) {
        return;
    }
    if (nvs_set_blob(nvs, "wifi_ap", &ap, sizeof(ap)) == ESP_OK) {
        (void)nvs_commit(nvs);
        net->cached_ap = ap;
        net->has_cached_ap = true;
        ESP_LOGI(TAG, "Cached Wi-Fi AP ch=%u bssid=%02x:%02x:%02x:%02x:%02x:%02x",
                 (unsigned)channel,
                 bssid[0], bssid[1], bssid[2], bssid[3], bssid[4], bssid[5]);
    }
    nvs_close(nvs);
}

static void save_cached_host(music_net_handle_t net, const char *host, uint16_t port)
{
    if (!host || !host[0] || port == 0) {
        return;
    }
    if (strcmp(net->cached_host, host) == 0 && net->cached_port == port) {
        return;
    }
    nvs_handle_t nvs = 0;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs) != ESP_OK) {
        return;
    }
    esp_err_t e1 = nvs_set_str(nvs, "host", host);
    esp_err_t e2 = nvs_set_u16(nvs, "port", port);
    if (e1 == ESP_OK && e2 == ESP_OK) {
        (void)nvs_commit(nvs);
        snprintf(net->cached_host, sizeof(net->cached_host), "%s", host);
        net->cached_port = port;
        ESP_LOGI(TAG, "Saved Mac Core %s:%u to NVS", host, (unsigned)port);
    }
    nvs_close(nvs);
}

static void save_pair_token(music_net_handle_t net, const char *token)
{
    if (!token || !token[0]) {
        return;
    }
    if (strcmp(net->pair_token, token) == 0) {
        return;
    }
    nvs_handle_t nvs = 0;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs) != ESP_OK) {
        return;
    }
    if (nvs_set_str(nvs, "pair_token", token) == ESP_OK) {
        (void)nvs_commit(nvs);
        snprintf(net->pair_token, sizeof(net->pair_token), "%s", token);
        ESP_LOGI(TAG, "Saved Mac pairing token");
    }
    nvs_close(nvs);
}

static bool json_extract_string(const char *json, const char *key, char *out, size_t out_cap)
{
    if (!json || !key || !out || out_cap == 0) {
        return false;
    }
    out[0] = '\0';
    char pat[48];
    snprintf(pat, sizeof(pat), "\"%s\":\"", key);
    const char *p = strstr(json, pat);
    if (!p) {
        return false;
    }
    p += strlen(pat);
    size_t i = 0;
    while (*p && *p != '"' && *p != '\\' && i + 1 < out_cap) {
        out[i++] = *p++;
    }
    out[i] = '\0';
    return i > 0;
}

static void on_wifi_event(void *ctx, esp_event_base_t base, int32_t id, void *data)
{
    music_net_handle_t net = ctx;
    if (atomic_load(&net->suspend_requested)) {
        return;
    }
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        set_conn_status(net, MUSIC_CONN_WIFI_CONNECTING, "Wi-Fi connecting...");
        (void)esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_CONNECTED) {
        const wifi_event_sta_connected_t *ev = data;
        atomic_store(&net->using_fast_ap_hint, false);
        if (ev) {
            save_cached_ap(net, ev->bssid, ev->channel);
        }
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        xEventGroupClearBits(net->wifi_events, WIFI_BIT_CONNECTED);
        set_conn_status(net, MUSIC_CONN_WIFI_CONNECTING, "Wi-Fi reconnecting...");
        if (!atomic_load(&net->stop_requested)) {
            if (atomic_exchange(&net->using_fast_ap_hint, false)) {
                ESP_LOGW(TAG, "Fast Wi-Fi AP hint missed; falling back to full scan");
                wifi_config_t cfg = {0};
                if (esp_wifi_get_config(WIFI_IF_STA, &cfg) == ESP_OK) {
                    cfg.sta.channel = 0;
                    cfg.sta.bssid_set = false;
                    memset(cfg.sta.bssid, 0, sizeof(cfg.sta.bssid));
                    (void)esp_wifi_set_config(WIFI_IF_STA, &cfg);
                }
            }
            (void)esp_wifi_connect();
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *ev = data;
        ESP_LOGI(TAG, "Wi-Fi got IP: " IPSTR, IP2STR(&ev->ip_info.ip));
        xEventGroupSetBits(net->wifi_events, WIFI_BIT_CONNECTED);
    }
}

static bool send_all(int sock, const void *buf, size_t len)
{
    const uint8_t *p = buf;
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = send(sock, p + sent, len - sent, 0);
        if (n <= 0) {
            return false;
        }
        sent += (size_t)n;
    }
    return true;
}

static bool recv_exact(int sock, void *buf, size_t len)
{
    uint8_t *p = buf;
    size_t got = 0;
    while (got < len) {
        ssize_t n = recv(sock, p + got, len - got, 0);
        if (n <= 0) {
            return false;
        }
        got += (size_t)n;
    }
    return true;
}

static bool ws_send_masked_frame(int sock, uint8_t opcode, const void *payload, size_t len)
{
    uint8_t header[14];
    size_t hlen = 0;
    header[hlen++] = (uint8_t)(0x80u | (opcode & 0x0Fu));
    if (len < 126u) {
        header[hlen++] = (uint8_t)(0x80u | len);
    } else if (len < 65536u) {
        header[hlen++] = (uint8_t)(0x80u | 126u);
        header[hlen++] = (uint8_t)((len >> 8) & 0xFFu);
        header[hlen++] = (uint8_t)(len & 0xFFu);
    } else {
        return false;
    }
    uint32_t rnd = esp_random();
    uint8_t mask[4] = {
        (uint8_t)(rnd & 0xFFu),
        (uint8_t)((rnd >> 8) & 0xFFu),
        (uint8_t)((rnd >> 16) & 0xFFu),
        (uint8_t)((rnd >> 24) & 0xFFu),
    };
    memcpy(header + hlen, mask, 4);
    hlen += 4;
    if (!send_all(sock, header, hlen)) {
        return false;
    }
    if (len == 0) {
        return true;
    }
    uint8_t masked_chunk[128];
    const uint8_t *src = payload;
    size_t off = 0;
    while (off < len) {
        size_t n = len - off;
        if (n > sizeof(masked_chunk)) {
            n = sizeof(masked_chunk);
        }
        for (size_t i = 0; i < n; ++i) {
            masked_chunk[i] = src[off + i] ^ mask[(off + i) & 3u];
        }
        if (!send_all(sock, masked_chunk, n)) {
            return false;
        }
        off += n;
    }
    return true;
}

static bool discover_mac_host_mdns(music_net_handle_t net)
{
    if (!net->config.enable_mdns || !net->mdns_ready) {
        return false;
    }
    mdns_result_t *results = NULL;
    esp_err_t err = mdns_query_ptr("_mosaico-deck", "_tcp", NET_MDNS_TIMEOUT_MS, 4, &results);
    if (err == ESP_OK && results) {
        for (mdns_result_t *r = results; r != NULL; r = r->next) {
            for (mdns_ip_addr_t *a = r->addr; a != NULL; a = a->next) {
                if (a->addr.type == ESP_IPADDR_TYPE_V4) {
                    snprintf(net->resolved_host, sizeof(net->resolved_host), IPSTR,
                             IP2STR(&a->addr.u_addr.ip4));
                    net->resolved_port =
                        r->port ? r->port : (net->config.port ? net->config.port : 19780u);
                    mdns_query_results_free(results);
                    ESP_LOGI(TAG, "mDNS discovered Mac Core at %s:%u",
                             net->resolved_host, (unsigned)net->resolved_port);
                    return true;
                }
            }
            if (r->hostname && r->hostname[0]) {
                esp_ip4_addr_t ip4 = {0};
                if (mdns_query_a(r->hostname, 1000, &ip4) == ESP_OK && ip4.addr != 0) {
                    snprintf(net->resolved_host, sizeof(net->resolved_host), IPSTR, IP2STR(&ip4));
                    net->resolved_port =
                        r->port ? r->port : (net->config.port ? net->config.port : 19780u);
                    ESP_LOGI(TAG, "mDNS resolved %s.local -> %s:%u",
                             r->hostname, net->resolved_host, (unsigned)net->resolved_port);
                    mdns_query_results_free(results);
                    return true;
                }
            }
        }
        ESP_LOGW(TAG, "mDNS returned service records without IPv4 address");
        mdns_query_results_free(results);
    } else {
        ESP_LOGW(TAG, "mDNS query _mosaico-deck._tcp found no results (err=%s)",
                 esp_err_to_name(err));
    }
    return false;
}

static bool connect_socket_timeout(int sock,
                                   const struct sockaddr *addr,
                                   socklen_t addrlen,
                                   uint32_t timeout_ms)
{
    int flags = fcntl(sock, F_GETFL, 0);
    if (flags >= 0) {
        (void)fcntl(sock, F_SETFL, flags | O_NONBLOCK);
    }

    int rc = connect(sock, addr, addrlen);
    if (rc != 0) {
        if (errno != EINPROGRESS) {
            return false;
        }
        fd_set wfds;
        FD_ZERO(&wfds);
        FD_SET(sock, &wfds);
        struct timeval tv = {
            .tv_sec = (time_t)(timeout_ms / 1000u),
            .tv_usec = (suseconds_t)((timeout_ms % 1000u) * 1000u),
        };
        if (select(sock + 1, NULL, &wfds, NULL, &tv) <= 0) {
            return false;
        }
        int so_err = 0;
        socklen_t slen = sizeof(so_err);
        if (getsockopt(sock, SOL_SOCKET, SO_ERROR, &so_err, &slen) != 0 || so_err != 0) {
            return false;
        }
    }

    if (flags >= 0) {
        (void)fcntl(sock, F_SETFL, flags);
    }
    return true;
}

static int connect_ws(music_net_handle_t net, uint32_t connect_timeout_ms)
{
    struct addrinfo hints = {
        .ai_family = AF_INET,
        .ai_socktype = SOCK_STREAM,
    };
    struct addrinfo *res = NULL;
    char port_str[8];
    snprintf(port_str, sizeof(port_str), "%u", (unsigned)net->resolved_port);
    if (getaddrinfo(net->resolved_host, port_str, &hints, &res) != 0 || !res) {
        return -1;
    }

    int sock = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (sock < 0) {
        freeaddrinfo(res);
        return -1;
    }

    if (!connect_socket_timeout(sock, res->ai_addr, res->ai_addrlen, connect_timeout_ms)) {
        freeaddrinfo(res);
        close(sock);
        return -1;
    }
    freeaddrinfo(res);

    int nodelay = 1;
    (void)setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));
    struct timeval tv = {.tv_sec = 3, .tv_usec = 0};
    (void)setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    (void)setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    char req[256];
    int req_len = snprintf(
        req, sizeof(req),
        "GET /ws HTTP/1.1\r\n"
        "Host: %s:%u\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
        "Sec-WebSocket-Version: 13\r\n\r\n",
        net->resolved_host, (unsigned)net->resolved_port);
    if (req_len <= 0 || (size_t)req_len >= sizeof(req) || !send_all(sock, req, (size_t)req_len)) {
        close(sock);
        return -1;
    }

    size_t hdr_len = 0;
    bool found_end = false;
    while (hdr_len + 1 < sizeof(net->ws_rx_buf)) {
        ssize_t n = recv(sock, net->ws_rx_buf + hdr_len, 1, 0);
        if (n <= 0) {
            close(sock);
            return -1;
        }
        hdr_len += (size_t)n;
        net->ws_rx_buf[hdr_len] = '\0';
        if (hdr_len >= 4 && memcmp(net->ws_rx_buf + hdr_len - 4, "\r\n\r\n", 4) == 0) {
            found_end = true;
            break;
        }
    }
    if (!found_end || !strstr(net->ws_rx_buf, " 101 ")) {
        close(sock);
        return -1;
    }
    return sock;
}

static void queue_wanted_assets(music_net_handle_t net, const music_snapshot_t *snap)
{
    xSemaphoreTake(net->mutex, portMAX_DELAY);
    snprintf(net->asset_host, sizeof(net->asset_host), "%s", net->resolved_host);
    net->asset_port = net->resolved_port;
    snprintf(net->wanted_hashes[0], MUSIC_STR_HASH_MAX, "%s", snap->glyph_hash);
    snprintf(net->wanted_hashes[1], MUSIC_STR_HASH_MAX, "%s", snap->artwork_low_hash);
    snprintf(net->wanted_hashes[2], MUSIC_STR_HASH_MAX, "%s", snap->artwork_hash);
    xSemaphoreGive(net->mutex);

    if (net->asset_task) {
        xTaskNotifyGive(net->asset_task);
    }
}

static bool fetch_slot_asset(music_net_handle_t net,
                             size_t slot,
                             const char *host,
                             uint16_t port,
                             const char *hash)
{
    if (!hash[0]) {
        net->applied_hashes[slot][0] = '\0';
        if (net->config.asset_cb) {
            net->config.asset_cb(k_asset_slots[slot].kind, NULL, 0, net->config.asset_ctx);
        }
        return true;
    }
    if (!host[0] || port == 0) {
        return false;
    }

    char url[160];
    snprintf(url, sizeof(url), "http://%.48s:%u/%s/%.23s",
             host, (unsigned)port, k_asset_slots[slot].path_prefix, hash);

    esp_http_client_config_t http_cfg = {
        .url = url,
        .timeout_ms = NET_HTTP_TIMEOUT_MS,
        .buffer_size = 4096,
    };
    esp_http_client_handle_t client = esp_http_client_init(&http_cfg);
    if (!client) {
        return false;
    }
    if (esp_http_client_open(client, 0) != ESP_OK) {
        esp_http_client_cleanup(client);
        return false;
    }

    int64_t content_len = esp_http_client_fetch_headers(client);
    int status = esp_http_client_get_status_code(client);
    if (status != 200 || content_len <= 0 || content_len > MUSIC_MAX_ASSET_BYTES) {
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return false;
    }

    uint8_t *buf = heap_caps_malloc((size_t)content_len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) {
        buf = malloc((size_t)content_len);
    }
    if (!buf) {
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return false;
    }

    size_t total = 0;
    while (total < (size_t)content_len && !atomic_load(&net->stop_requested)) {
        int r = esp_http_client_read(client, (char *)buf + total, (int)((size_t)content_len - total));
        if (r <= 0) {
            break;
        }
        total += (size_t)r;
    }
    esp_http_client_close(client);
    esp_http_client_cleanup(client);

    bool delivered = false;
    if (total == (size_t)content_len) {
        /* Discard cleanly if a newer track superseded this hash while downloading. */
        bool still_wanted = false;
        xSemaphoreTake(net->mutex, portMAX_DELAY);
        still_wanted = (strcmp(net->wanted_hashes[slot], hash) == 0);
        xSemaphoreGive(net->mutex);

        if (still_wanted) {
            snprintf(net->applied_hashes[slot], MUSIC_STR_HASH_MAX, "%s", hash);
            if (net->config.asset_cb) {
                net->config.asset_cb(k_asset_slots[slot].kind, buf, total, net->config.asset_ctx);
            }
            delivered = true;
        }
    }
    free(buf);
    return delivered;
}

static uint32_t wall_next_rand(music_net_handle_t net)
{
    uint32_t x = net->wall_rng;
    if (x == 0u) {
        x = (uint32_t)(esp_timer_get_time() ^ 0x9E3779B9u);
        if (x == 0u) x = 0x12345678u;
    }
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    net->wall_rng = x;
    return x;
}

static bool http_get_small_buffer(music_net_handle_t net,
                                  const char *url,
                                  size_t max_bytes,
                                  uint8_t **out_buf,
                                  size_t *out_len)
{
    *out_buf = NULL;
    *out_len = 0;
    esp_http_client_config_t http_cfg = {
        .url = url,
        .timeout_ms = NET_HTTP_TIMEOUT_MS,
        .buffer_size = 2048,
    };
    esp_http_client_handle_t client = esp_http_client_init(&http_cfg);
    if (!client) return false;
    if (esp_http_client_open(client, 0) != ESP_OK) {
        esp_http_client_cleanup(client);
        return false;
    }
    int64_t content_len = esp_http_client_fetch_headers(client);
    int status = esp_http_client_get_status_code(client);
    if (status != 200 || content_len <= 0 || (size_t)content_len > max_bytes) {
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return false;
    }
    uint8_t *buf = heap_caps_malloc((size_t)content_len + 1u, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) buf = malloc((size_t)content_len + 1u);
    if (!buf) {
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return false;
    }
    size_t total = 0;
    while (total < (size_t)content_len && !atomic_load(&net->stop_requested)) {
        int r = esp_http_client_read(client, (char *)buf + total, (int)((size_t)content_len - total));
        if (r <= 0) break;
        total += (size_t)r;
    }
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    if (total != (size_t)content_len) {
        free(buf);
        return false;
    }
    buf[total] = '\0';
    *out_buf = buf;
    *out_len = total;
    return true;
}

static bool fetch_wall_manifest(music_net_handle_t net, const char *host, uint16_t port)
{
    char url[160];
    snprintf(url, sizeof(url), "http://%.48s:%u/wall/manifest", host, (unsigned)port);
    uint8_t *raw = NULL;
    size_t raw_len = 0;
    if (!http_get_small_buffer(net, url, 16384u, &raw, &raw_len)) {
        return false;
    }

    const char *p = strstr((const char *)raw, "\"items\"");
    uint8_t count = 0;
    if (p) {
        p = strchr(p, '[');
        while (p && *p && count < MUSIC_WALL_MANIFEST_MAX) {
            const char *obj = strchr(p, '{');
            if (!obj) break;
            const char *obj_end = strchr(obj, '}');
            if (!obj_end) break;

            int16_t idx = -1;
            char hash[MUSIC_STR_HASH_MAX] = {0};

            const char *ik = strstr(obj, "\"i\"");
            if (ik && ik < obj_end) {
                const char *colon = strchr(ik, ':');
                if (colon && colon < obj_end) {
                    idx = (int16_t)strtol(colon + 1, NULL, 10);
                }
            }
            const char *hk = strstr(obj, "\"h\"");
            if (hk && hk < obj_end) {
                const char *colon = strchr(hk, ':');
                if (colon && colon < obj_end) {
                    const char *q1 = strchr(colon, '"');
                    if (q1 && q1 < obj_end) {
                        const char *q2 = strchr(q1 + 1, '"');
                        if (q2 && q2 < obj_end) {
                            size_t hlen = (size_t)(q2 - (q1 + 1));
                            if (hlen > 0 && hlen < sizeof(hash)) {
                                memcpy(hash, q1 + 1, hlen);
                                hash[hlen] = '\0';
                            }
                        }
                    }
                }
            }
            if (idx >= 0 && hash[0]) {
                net->wall_manifest[count].queue_index = idx;
                snprintf(net->wall_manifest[count].hash, MUSIC_STR_HASH_MAX, "%s", hash);
                count++;
            }
            p = obj_end + 1;
        }
    }
    free(raw);

    net->wall_manifest_count = count;
    net->wall_last_manifest_ms = monotonic_ms();
    ESP_LOGI(TAG, "Wall manifest refreshed: %u tiles ready", (unsigned)count);
    return count > 0;
}

static bool wall_hash_visible(const music_net_handle_t net, const char *hash)
{
    if (!hash || !hash[0]) return false;
    for (int s = 0; s < MUSIC_WALL_TILE_COUNT; ++s) {
        if (net->wall_slot_hash[s][0] && strcmp(net->wall_slot_hash[s], hash) == 0) {
            return true;
        }
    }
    return false;
}

static int wall_find_manifest_by_hash(const music_net_handle_t net, const char *hash)
{
    if (!hash || !hash[0]) return -1;
    for (uint8_t i = 0; i < net->wall_manifest_count; ++i) {
        if (strcmp(net->wall_manifest[i].hash, hash) == 0) {
            return (int)i;
        }
    }
    return -1;
}

static int wall_find_duplicate_slot(const music_net_handle_t net, const char *cur_wall_hash)
{
    for (int a = 0; a < MUSIC_WALL_TILE_COUNT; ++a) {
        if (!net->wall_slot_hash[a][0]) continue;
        for (int b = a + 1; b < MUSIC_WALL_TILE_COUNT; ++b) {
            if (net->wall_slot_hash[b][0] &&
                strcmp(net->wall_slot_hash[a], net->wall_slot_hash[b]) == 0) {
                /* If this duplicate happens to be the playing cover, replace slot b
                 * while keeping slot a intact. */
                (void)cur_wall_hash;
                return b;
            }
        }
    }
    return -1;
}

/* Returns true if more immediate fill work remains (so asset task loops faster). */
static bool step_wall_fetcher(music_net_handle_t net)
{
    if (!atomic_load(&net->wall_active) || atomic_load(&net->suspend_requested) ||
        !net->config.wall_tile_cb) {
        return false;
    }

    char host[64] = {0};
    uint16_t port = 0;
    uint16_t queue_total = 0;
    bool hide_queue = false;
    char cur_wall_hash[MUSIC_STR_HASH_MAX] = {0};
    xSemaphoreTake(net->mutex, portMAX_DELAY);
    snprintf(host, sizeof(host), "%s", net->asset_host);
    port = net->asset_port;
    queue_total = net->snapshot.queue_total;
    hide_queue = net->snapshot.hide_queue;
    snprintf(cur_wall_hash, sizeof(cur_wall_hash), "%s", net->snapshot.wall_hash);
    xSemaphoreGive(net->mutex);

    if (!host[0] || port == 0 || hide_queue) {
        return false;
    }

    const uint64_t now = monotonic_ms();
    const bool queue_changed = (queue_total != net->wall_last_queue_total);
    const bool cur_missing_manifest =
        (cur_wall_hash[0] != '\0' && wall_find_manifest_by_hash(net, cur_wall_hash) < 0);
    const bool need_manifest =
        (net->wall_manifest_count == 0u && (now - net->wall_last_manifest_ms >= 900u)) ||
        (cur_missing_manifest && (now - net->wall_last_manifest_ms >= 1200u)) ||
        (net->wall_manifest_count < 18u && (now - net->wall_last_manifest_ms >= 2000u)) ||
        (queue_changed && (now - net->wall_last_manifest_ms >= 1500u)) ||
        (now - net->wall_last_manifest_ms >= 25000u);

    if (need_manifest) {
        net->wall_last_queue_total = queue_total;
        (void)fetch_wall_manifest(net, host, port);
    }

    if (net->wall_manifest_count == 0u) {
        return false;
    }

    const int cur_manifest_idx = wall_find_manifest_by_hash(net, cur_wall_hash);

    /* Phase 1: Fill any empty wall slots in a pleasing center-outward bloom order. */
    static const uint8_t k_fill_order[MUSIC_WALL_TILE_COUNT] = {4, 0, 8, 2, 6, 1, 7, 3, 5};
    int target_slot = -1;
    int empty_remaining = 0;
    for (int i = 0; i < MUSIC_WALL_TILE_COUNT; ++i) {
        uint8_t s = k_fill_order[i];
        if (!net->wall_slot_hash[s][0]) {
            if (target_slot < 0) target_slot = (int)s;
            empty_remaining++;
        }
    }

    int chosen_entry = -1;
    if (target_slot >= 0) {
        /* Place the currently playing album on the very first slot (center) so it's
         * immediately visible and highlighted as soon as the Cover Wall opens. */
        if (cur_manifest_idx >= 0 && !wall_hash_visible(net, cur_wall_hash)) {
            chosen_entry = cur_manifest_idx;
        } else {
            uint32_t start = wall_next_rand(net) % net->wall_manifest_count;
            for (uint8_t k = 0; k < net->wall_manifest_count; ++k) {
                uint8_t idx = (uint8_t)((start + k) % net->wall_manifest_count);
                if (!wall_hash_visible(net, net->wall_manifest[idx].hash)) {
                    chosen_entry = (int)idx;
                    break;
                }
            }
            /* Only duplicate an already-visible cover if playlist itself has < 9 tracks
             * (or if manifest is still warming up and we have fewer than 3 tiles shown). */
            if (chosen_entry < 0 &&
                (queue_total <= net->wall_manifest_count || empty_remaining > (MUSIC_WALL_TILE_COUNT - 3))) {
                chosen_entry = (int)start;
            }
        }
    } else {
        /* Phase 2A: If the currently playing song isn't on the 9-tile wall yet,
         * flip it onto the wall immediately so the playing highlight is always visible. */
        if (cur_manifest_idx >= 0 && !wall_hash_visible(net, cur_wall_hash) &&
            (now - net->wall_last_swap_ms) >= 450u) {
            int dup = wall_find_duplicate_slot(net, cur_wall_hash);
            if (dup >= 0) {
                target_slot = dup;
            } else {
                uint8_t cands[MUSIC_WALL_TILE_COUNT];
                uint8_t cn = 0;
                for (uint8_t s = 0; s < MUSIC_WALL_TILE_COUNT; ++s) {
                    if ((int8_t)s != net->wall_prev_slot_a) {
                        cands[cn++] = s;
                    }
                }
                target_slot = cn > 0 ? (int)cands[wall_next_rand(net) % cn] : 4;
            }
            chosen_entry = cur_manifest_idx;
        } else {
            /* Phase 2B: Heal any duplicate tiles left over from early warmup. */
            int dup = wall_find_duplicate_slot(net, cur_wall_hash);
            if (dup >= 0 && (now - net->wall_last_swap_ms) >= 700u) {
                uint32_t start = wall_next_rand(net) % net->wall_manifest_count;
                for (uint8_t k = 0; k < net->wall_manifest_count; ++k) {
                    uint8_t idx = (uint8_t)((start + k) % net->wall_manifest_count);
                    if (!wall_hash_visible(net, net->wall_manifest[idx].hash)) {
                        target_slot = dup;
                        chosen_entry = (int)idx;
                        break;
                    }
                }
            }
            /* Phase 2C: Living Cover Wall — replace one non-playing tile every 2.6 seconds. */
            if (chosen_entry < 0) {
                if (net->wall_manifest_count < 2u || (now - net->wall_last_swap_ms) < 2600u) {
                    return false;
                }
                uint8_t candidates[MUSIC_WALL_TILE_COUNT];
                uint8_t cand_n = 0;
                for (uint8_t s = 0; s < MUSIC_WALL_TILE_COUNT; ++s) {
                    if (cur_wall_hash[0] &&
                        strcmp(net->wall_slot_hash[s], cur_wall_hash) == 0) {
                        continue; /* Protect the currently playing tile from random swap-out */
                    }
                    if ((int8_t)s != net->wall_prev_slot_a && (int8_t)s != net->wall_prev_slot_b) {
                        candidates[cand_n++] = s;
                    }
                }
                if (cand_n == 0u) {
                    for (uint8_t s = 0; s < MUSIC_WALL_TILE_COUNT; ++s) {
                        if (!cur_wall_hash[0] ||
                            strcmp(net->wall_slot_hash[s], cur_wall_hash) != 0) {
                            candidates[cand_n++] = s;
                        }
                    }
                }
                if (cand_n == 0u) {
                    return false;
                }
                target_slot = (int)candidates[wall_next_rand(net) % cand_n];

                uint32_t start = wall_next_rand(net) % net->wall_manifest_count;
                for (uint8_t k = 0; k < net->wall_manifest_count; ++k) {
                    uint8_t idx = (uint8_t)((start + k) % net->wall_manifest_count);
                    if (!wall_hash_visible(net, net->wall_manifest[idx].hash)) {
                        chosen_entry = (int)idx;
                        break;
                    }
                }
                if (chosen_entry < 0) {
                    for (uint8_t k = 0; k < net->wall_manifest_count; ++k) {
                        uint8_t idx = (uint8_t)((start + k) % net->wall_manifest_count);
                        if (strcmp(net->wall_manifest[idx].hash, net->wall_slot_hash[target_slot]) != 0) {
                            chosen_entry = (int)idx;
                            break;
                        }
                    }
                }
            }
        }
    }

    if (target_slot < 0 || chosen_entry < 0) {
        return false;
    }

    const wall_manifest_entry_t ent = net->wall_manifest[chosen_entry];
    char url[160];
    snprintf(url, sizeof(url), "http://%.48s:%u/artwork/%.23s", host, (unsigned)port, ent.hash);
    uint8_t *jpeg = NULL;
    size_t jpeg_len = 0;
    if (!http_get_small_buffer(net, url, 65536u, &jpeg, &jpeg_len)) {
        net->wall_last_swap_ms = monotonic_ms();
        return false;
    }

    memcpy(net->wall_slot_hash[target_slot], ent.hash, MUSIC_STR_HASH_MAX);
    net->wall_slot_hash[target_slot][MUSIC_STR_HASH_MAX - 1] = '\0';
    net->wall_prev_slot_b = net->wall_prev_slot_a;
    net->wall_prev_slot_a = (int8_t)target_slot;
    net->wall_last_swap_ms = monotonic_ms();

    net->config.wall_tile_cb((uint8_t)target_slot, ent.queue_index, ent.hash,
                             jpeg, jpeg_len, net->config.wall_tile_ctx);
    free(jpeg);
    return (empty_remaining > 1);
}

static void music_asset_task(void *arg)
{
    music_net_handle_t net = arg;
    TickType_t wait_ticks = pdMS_TO_TICKS(400);

    while (!atomic_load(&net->stop_requested)) {
        (void)ulTaskNotifyTake(pdTRUE, wait_ticks);
        if (atomic_load(&net->stop_requested)) {
            break;
        }

        /* Drain pending slots in priority order; a failure in one slot must not
         * block the remaining slots (e.g. preview 404 should not block HD cover). */
        uint32_t failed_mask = 0;
        for (int pass = 0; pass < ASSET_SLOT_COUNT * 2 && !atomic_load(&net->stop_requested); ++pass) {
            char host[64];
            uint16_t port = 0;
            char target_hash[MUSIC_STR_HASH_MAX] = {0};
            int next_slot = -1;

            xSemaphoreTake(net->mutex, portMAX_DELAY);
            snprintf(host, sizeof(host), "%s", net->asset_host);
            port = net->asset_port;
            for (size_t i = 0; i < ASSET_SLOT_COUNT; ++i) {
                if (failed_mask & (1u << i)) {
                    continue;
                }
                if (strcmp(net->wanted_hashes[i], net->applied_hashes[i]) != 0) {
                    snprintf(target_hash, sizeof(target_hash), "%s", net->wanted_hashes[i]);
                    next_slot = (int)i;
                    break;
                }
            }
            xSemaphoreGive(net->mutex);

            if (next_slot < 0) {
                break;
            }
            if (!fetch_slot_asset(net, (size_t)next_slot, host, port, target_hash)) {
                failed_mask |= (1u << next_slot);
                continue;
            }
            failed_mask &= ~(1u << next_slot);
        }

        bool wall_filling = step_wall_fetcher(net);
        wait_ticks = wall_filling ? pdMS_TO_TICKS(70)
                                  : (atomic_load(&net->wall_active) ? pdMS_TO_TICKS(250)
                                                                    : pdMS_TO_TICKS(400));
    }

    vTaskDelete(NULL);
}

static void flush_queued_commands(music_net_handle_t net, int sock)
{
    music_command_msg_t msg;
    char json[96];
    while (xQueueReceive(net->cmd_queue, &msg, 0) == pdTRUE) {
        if (msg.cmd == MUSIC_CMD_RECONNECT) {
            atomic_store(&net->reconnect_requested, true);
            break;
        }
        size_t n = music_protocol_format_command(msg, json, sizeof(json));
        if (n > 0) {
            if (!ws_send_masked_frame(sock, 0x1, json, n)) {
                atomic_store(&net->reconnect_requested, true);
                break;
            }
        }
    }
}

static void expire_resume_hold_if_needed(music_net_handle_t net)
{
    if (atomic_load(&net->resume_hold) &&
        monotonic_ms() - net->resume_hold_since_ms > 10000u) {
        atomic_store(&net->resume_hold, false);
    }
}

static void board_power_off(music_net_handle_t net)
{
    if (net && net->config.power_off_cb) {
        net->config.power_off_cb(net->config.power_off_ctx);
    }
    const gpio_num_t pin = GPIO_NUM_57; /* PWR_SW shutdown signal (active low, open-drain) */
    ESP_LOGI(TAG, "Powering off board via PWR_SW GPIO%d", (int)pin);
    gpio_set_level(pin, 1);
    gpio_config_t cfg = {
        .pin_bit_mask = 1ULL << (int)pin,
        .mode = GPIO_MODE_OUTPUT_OD,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    (void)gpio_config(&cfg);
    vTaskDelay(pdMS_TO_TICKS(80));
    (void)gpio_set_level(pin, 0);
    vTaskDelay(pdMS_TO_TICKS(1200));
    esp_deep_sleep_start();
}

static void run_ws_session(music_net_handle_t net, int sock)
{
    char status_buf[MUSIC_STR_STATUS_MAX];
    snprintf(status_buf, sizeof(status_buf), "%.32s:%u",
             net->resolved_host, (unsigned)net->resolved_port);

    set_conn_status(net, MUSIC_CONN_DISCOVERING, "Pairing with Mac...");
    char hello[256];
    int hello_len = snprintf(
        hello, sizeof(hello),
        "{\"type\":\"hello\",\"ver\":1,\"device_id\":\"%s\","
        "\"name\":\"Mosaico\",\"fw\":\"mosaico_deck\","
        "\"token\":\"%s\"}",
        net->device_id, net->pair_token);
    if (hello_len <= 0 || (size_t)hello_len >= sizeof(hello) ||
        !ws_send_masked_frame(sock, 0x1, hello, (size_t)hello_len)) {
        return;
    }
    ESP_LOGI(TAG, "WebSocket connected to %s (device %.24s)", status_buf, net->device_id);

    bool denied = false;
    while (!atomic_load(&net->stop_requested) && !atomic_load(&net->reconnect_requested) &&
           !atomic_load(&net->suspend_requested)) {
        flush_queued_commands(net, sock);
        if (atomic_load(&net->reconnect_requested)) {
            break;
        }

        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(sock, &rfds);
        struct timeval tv = {.tv_sec = 0, .tv_usec = NET_WS_SELECT_US};
        int ready = select(sock + 1, &rfds, NULL, NULL, &tv);
        if (ready < 0) {
            break;
        }
        if (ready == 0) {
            continue;
        }

        uint8_t head[2];
        if (!recv_exact(sock, head, 2)) {
            break;
        }
        uint8_t opcode = head[0] & 0x0Fu;
        bool masked = (head[1] & 0x80u) != 0;
        uint64_t plen = head[1] & 0x7Fu;
        if (plen == 126u) {
            uint8_t ext[2];
            if (!recv_exact(sock, ext, 2)) {
                break;
            }
            plen = ((uint64_t)ext[0] << 8) | ext[1];
        } else if (plen == 127u) {
            uint8_t ext[8];
            if (!recv_exact(sock, ext, 8)) {
                break;
            }
            plen = 0;
            for (int i = 0; i < 8; ++i) {
                plen = (plen << 8) | ext[i];
            }
        }
        uint8_t mask[4] = {0};
        if (masked && !recv_exact(sock, mask, 4)) {
            break;
        }
        if (plen >= sizeof(net->ws_rx_buf)) {
            ESP_LOGW(TAG, "Dropping oversized WS frame (%llu bytes)", (unsigned long long)plen);
            break;
        }
        if (plen > 0 && !recv_exact(sock, net->ws_rx_buf, (size_t)plen)) {
            break;
        }
        if (masked) {
            for (size_t i = 0; i < (size_t)plen; ++i) {
                net->ws_rx_buf[i] ^= (char)mask[i & 3u];
            }
        }
        net->ws_rx_buf[plen] = '\0';

        if (opcode == 0x8u) {
            (void)ws_send_masked_frame(sock, 0x8u, NULL, 0);
            break;
        }
        if (opcode == 0x9u) {
            (void)ws_send_masked_frame(sock, 0xAu, net->ws_rx_buf, (size_t)plen);
            continue;
        }
        if (opcode == 0x1u) {
            if (strstr(net->ws_rx_buf, "power_off")) {
                board_power_off(net);
                continue;
            }
            if (strstr(net->ws_rx_buf, "\"type\":\"pair_ok\"")) {
                char token[40] = {0};
                if (json_extract_string(net->ws_rx_buf, "token", token, sizeof(token))) {
                    save_pair_token(net, token);
                }
                save_cached_host(net, net->resolved_host, net->resolved_port);
                set_conn_status(net, MUSIC_CONN_CONNECTED, status_buf);
                ESP_LOGI(TAG, "Paired with Mac Core %s", status_buf);
                continue;
            }
            if (strstr(net->ws_rx_buf, "\"type\":\"pair_wait\"")) {
                atomic_store(&net->resume_hold, false);
                set_conn_status(net, MUSIC_CONN_DISCOVERING, "Approve pairing on Mac");
                continue;
            }
            if (strstr(net->ws_rx_buf, "\"type\":\"pair_deny\"")) {
                atomic_store(&net->resume_hold, false);
                set_conn_status(net, MUSIC_CONN_DISCONNECTED, "Pairing denied on Mac");
                denied = true;
                break;
            }

            xSemaphoreTake(net->mutex, portMAX_DELAY);
            net->rx_snapshot = net->snapshot;
            xSemaphoreGive(net->mutex);

            uint64_t parse_now_ms = monotonic_ms();
            if (music_protocol_parse_state(net->ws_rx_buf, (size_t)plen, &net->rx_snapshot,
                                           parse_now_ms)) {
                if (net->rx_snapshot.timestamp_ms > 0) {
                    /* Align device monotonic uptime with host wall timestamp using
                     * the lowest-latency sample to remove Wi-Fi/network transit lag. */
                    int64_t cand = (int64_t)net->rx_snapshot.timestamp_ms - (int64_t)parse_now_ms;
                    if (!net->host_clock_valid) {
                        net->host_clock_offset_ms = cand;
                        net->host_clock_valid = true;
                    } else if (cand > net->host_clock_offset_ms) {
                        net->host_clock_offset_ms = cand;
                    }
                    int64_t transit = net->host_clock_offset_ms - cand;
                    if (transit < 0) transit = 0;
                    if (transit > 1000) transit = 1000;
                    net->rx_snapshot.snapshot_ms =
                        parse_now_ms > (uint64_t)transit ? parse_now_ms - (uint64_t)transit : 0u;
                }
                net->rx_snapshot.conn_state = MUSIC_CONN_CONNECTED;
                snprintf(net->rx_snapshot.status_text, sizeof(net->rx_snapshot.status_text), "%s",
                         status_buf);
                atomic_store(&net->resume_hold, false);
                xSemaphoreTake(net->mutex, portMAX_DELAY);
                net->snapshot = net->rx_snapshot;
                xSemaphoreGive(net->mutex);
                notify_state_changed(net);
                queue_wanted_assets(net, &net->rx_snapshot);
            }
        }
    }
    if (denied) {
        vTaskDelay(pdMS_TO_TICKS(2500));
    }
}

static int try_direct_or_discover(music_net_handle_t net)
{
    /* Fast path 1: explicit static host or last working NVS-cached host (1.2s timeout). */
    const char *fast_host = NULL;
    uint16_t fast_port = net->config.port ? net->config.port : 19780u;
    if (net->static_host[0]) {
        fast_host = net->static_host;
    } else if (net->cached_host[0]) {
        fast_host = net->cached_host;
        fast_port = net->cached_port ? net->cached_port : fast_port;
    }

    if (fast_host) {
        snprintf(net->resolved_host, sizeof(net->resolved_host), "%s", fast_host);
        net->resolved_port = fast_port;
        char msg[MUSIC_STR_STATUS_MAX];
        snprintf(msg, sizeof(msg), "Connecting %.26s", net->resolved_host);
        set_conn_status(net, MUSIC_CONN_DISCOVERING, msg);
        int sock = connect_ws(net, NET_FAST_CONNECT_MS);
        if (sock >= 0) {
            ESP_LOGI(TAG, "Fast-connected to cached Mac Core %s:%u",
                     net->resolved_host, (unsigned)net->resolved_port);
            return sock;
        }
    }

    /* Fast path 2: mDNS discovery with max_results=1 and 800ms timeout. */
    set_conn_status(net, MUSIC_CONN_DISCOVERING, "Searching Mac Core...");
    if (discover_mac_host_mdns(net)) {
        return connect_ws(net, NET_WS_CONNECT_MS);
    }
    return -1;
}

static void park_while_suspended(music_net_handle_t net)
{
    atomic_store(&net->suspended_ack, true);
    xSemaphoreTake(net->resume_sem, portMAX_DELAY);
    atomic_store(&net->suspended_ack, false);
}

static void interruptible_delay(music_net_handle_t net, uint32_t ms)
{
    uint32_t waited = 0;
    while (waited < ms && !atomic_load(&net->stop_requested) &&
           !atomic_load(&net->suspend_requested)) {
        uint32_t step = (ms - waited) > 50u ? 50u : (ms - waited);
        vTaskDelay(pdMS_TO_TICKS(step));
        waited += step;
    }
}

static bool wifi_stack_init_once(music_net_handle_t net)
{
    const uint64_t t0 = monotonic_ms();
    esp_err_t err = esp_netif_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "esp_netif_init failed: %s", esp_err_to_name(err));
        goto fail;
    }
    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "esp_event_loop_create_default failed: %s", esp_err_to_name(err));
        goto fail;
    }

    net->sta_netif = esp_netif_create_default_wifi_sta();
    if (!net->sta_netif) {
        ESP_LOGW(TAG, "esp_netif_create_default_wifi_sta failed");
        goto fail;
    }

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    err = esp_wifi_init(&cfg);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "esp_wifi_init failed: %s", esp_err_to_name(err));
        goto fail;
    }

    err = esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                              on_wifi_event, net, &net->wifi_handler);
    if (err != ESP_OK) {
        goto fail;
    }
    err = esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                              on_wifi_event, net, &net->ip_handler);
    if (err != ESP_OK) {
        goto fail;
    }

    wifi_config_t wifi_cfg = {0};
    snprintf((char *)wifi_cfg.sta.ssid, sizeof(wifi_cfg.sta.ssid), "%s", net->pending_ssid);
    if (net->pending_pass[0]) {
        snprintf((char *)wifi_cfg.sta.password, sizeof(wifi_cfg.sta.password), "%s",
                 net->pending_pass);
    }
    wifi_cfg.sta.scan_method = WIFI_FAST_SCAN;
    wifi_cfg.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
    wifi_cfg.sta.pmf_cfg.capable = true;

    bool fast_hint = false;
    if (net->has_cached_ap &&
        net->cached_ap.ssid_hash == net->wifi_ssid_hash &&
        net->cached_ap.channel >= 1u && net->cached_ap.channel <= 14u) {
        wifi_cfg.sta.channel = net->cached_ap.channel;
        wifi_cfg.sta.bssid_set = true;
        memcpy(wifi_cfg.sta.bssid, net->cached_ap.bssid, 6);
        fast_hint = true;
    }
    atomic_store(&net->using_fast_ap_hint, fast_hint);

    mbedtls_platform_zeroize(net->pending_ssid, sizeof(net->pending_ssid));
    mbedtls_platform_zeroize(net->pending_pass, sizeof(net->pending_pass));

    xSemaphoreTake(net->wifi_lock, portMAX_DELAY);
    err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (err == ESP_OK) {
        err = esp_wifi_set_config(WIFI_IF_STA, &wifi_cfg);
    }
    if (err == ESP_OK) {
        net->wifi_configured = true;
        if (!atomic_load(&net->stop_requested) && !atomic_load(&net->suspend_requested)) {
            err = esp_wifi_start();
            if (err == ESP_OK) {
                (void)esp_wifi_set_ps(WIFI_PS_NONE);
                net->wifi_started = true;
            }
        }
    }
    xSemaphoreGive(net->wifi_lock);
    mbedtls_platform_zeroize(&wifi_cfg, sizeof(wifi_cfg));

    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Wi-Fi start failed: %s", esp_err_to_name(err));
        goto fail;
    }

    ESP_LOGI(TAG, "Async Wi-Fi ready in %llu ms (fast_ap_hint=%d ch=%u)",
             (unsigned long long)(monotonic_ms() - t0),
             fast_hint ? 1 : 0,
             fast_hint ? (unsigned)net->cached_ap.channel : 0u);

    if (net->config.enable_mdns && !atomic_load(&net->stop_requested)) {
        esp_err_t mdns_err = mdns_init();
        if (mdns_err == ESP_OK) {
            net->mdns_ready = true;
        } else {
            ESP_LOGW(TAG, "mdns_init returned %s; cached/static host fallback active",
                     esp_err_to_name(mdns_err));
        }
    }

    atomic_store(&net->wifi_init_done, true);
    return true;

fail:
    mbedtls_platform_zeroize(net->pending_ssid, sizeof(net->pending_ssid));
    mbedtls_platform_zeroize(net->pending_pass, sizeof(net->pending_pass));
    atomic_store(&net->wifi_init_done, true);
    set_conn_status(net, MUSIC_CONN_DISCONNECTED, "Wi-Fi init failed");
    return false;
}

static void music_net_task(void *arg)
{
    music_net_handle_t net = arg;
    uint32_t backoff_ms = 600u;

    if (!wifi_stack_init_once(net)) {
        vTaskDelete(NULL);
        return;
    }

    while (!atomic_load(&net->stop_requested)) {
        if (atomic_load(&net->suspend_requested)) {
            park_while_suspended(net);
            continue;
        }
        EventBits_t bits = xEventGroupWaitBits(net->wifi_events, WIFI_BIT_CONNECTED,
                                               pdFALSE, pdTRUE, pdMS_TO_TICKS(300));
        if (atomic_load(&net->stop_requested)) {
            break;
        }
        if (atomic_load(&net->suspend_requested)) {
            continue;
        }
        if ((bits & WIFI_BIT_CONNECTED) == 0) {
            if (atomic_load(&net->resume_hold) &&
                monotonic_ms() - net->resume_hold_since_ms > 10000u) {
                atomic_store(&net->resume_hold, false);
                set_conn_status(net, MUSIC_CONN_DISCOVERING, "Searching Mac Core...");
            }
            continue;
        }

        atomic_store(&net->reconnect_requested, false);
        int sock = try_direct_or_discover(net);
        if (sock < 0) {
            if (atomic_load(&net->suspend_requested)) {
                continue;
            }
            expire_resume_hold_if_needed(net);
            char msg[MUSIC_STR_STATUS_MAX];
            if (net->resolved_host[0]) {
                snprintf(msg, sizeof(msg), "Retry %.30s:%u",
                         net->resolved_host, (unsigned)net->resolved_port);
            } else {
                snprintf(msg, sizeof(msg), "Mac Core not found");
            }
            set_conn_status(net, MUSIC_CONN_DISCOVERING, msg);
            interruptible_delay(net, backoff_ms);
            if (backoff_ms < 4000u) {
                backoff_ms *= 2u;
            }
            continue;
        }

        backoff_ms = 600u;
        run_ws_session(net, sock);
        close(sock);
        if (atomic_load(&net->suspend_requested)) {
            continue;
        }
        if (!atomic_load(&net->stop_requested)) {
            expire_resume_hold_if_needed(net);
            set_conn_status(net, MUSIC_CONN_DISCONNECTED, "Disconnected - retrying");
            interruptible_delay(net, 400);
        }
    }

    vTaskDelete(NULL);
}

esp_err_t music_net_create(const music_net_config_t *config,
                           music_net_handle_t *ret_handle)
{
    if (!config || !ret_handle) {
        return ESP_ERR_INVALID_ARG;
    }
    *ret_handle = NULL;

    music_net_handle_t net = heap_caps_calloc(1, sizeof(*net), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!net) {
        net = calloc(1, sizeof(*net));
    }
    if (!net) {
        return ESP_ERR_NO_MEM;
    }
    net->config = *config;
    if (config->wifi_ssid && config->wifi_ssid[0]) {
        snprintf(net->pending_ssid, sizeof(net->pending_ssid), "%s", config->wifi_ssid);
        net->wifi_ssid_hash = fnv1a_32(net->pending_ssid);
    }
    if (config->wifi_password && config->wifi_password[0]) {
        snprintf(net->pending_pass, sizeof(net->pending_pass), "%s", config->wifi_password);
    }
    if (config->static_host && config->static_host[0]) {
        snprintf(net->static_host, sizeof(net->static_host), "%s", config->static_host);
    }
    /* Never retain raw pointers to caller-owned stack/temporary buffers. */
    net->config.wifi_ssid = NULL;
    net->config.wifi_password = NULL;
    net->config.static_host = NULL;

    atomic_init(&net->wall_active, false);
    net->wall_prev_slot_a = -1;
    net->wall_prev_slot_b = -1;
    net->snapshot.conn_state = MUSIC_CONN_DISCONNECTED;
    net->snapshot.volume_percent = -1;
    snprintf(net->snapshot.source_mode, sizeof(net->snapshot.source_mode), "auto");
    snprintf(net->snapshot.status_text, sizeof(net->snapshot.status_text), "Initializing Wi-Fi");

    net->mutex = xSemaphoreCreateMutex();
    net->wifi_lock = xSemaphoreCreateMutex();
    net->wifi_events = xEventGroupCreate();
    net->cmd_queue = xQueueCreate(NET_CMD_QUEUE_LEN, sizeof(music_command_msg_t));
    net->resume_sem = xSemaphoreCreateBinary();
    if (!net->mutex || !net->wifi_lock || !net->wifi_events || !net->cmd_queue || !net->resume_sem) {
        music_net_delete(net);
        return ESP_ERR_NO_MEM;
    }

    load_cached_host(net);

    *ret_handle = net;
    return ESP_OK;
}

esp_err_t music_net_start(music_net_handle_t net)
{
    if (!net) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!net->pending_ssid[0]) {
        ESP_LOGW(TAG, "No saved Wi-Fi credentials; configure Wi-Fi in Vibe Mode");
        atomic_store(&net->resume_hold, false);
        atomic_store(&net->wifi_init_done, true);
        set_conn_status(net, MUSIC_CONN_DISCONNECTED, "Set Wi-Fi in menuconfig");
        return ESP_OK;
    }

    atomic_store(&net->stop_requested, false);
    atomic_store(&net->wifi_init_done, false);
    /* Pin background network & asset tasks to Core 0 (below display worker priority 4)
     * so Raylib on Core 1 renders the first frame immediately without waiting ~3.5s
     * for esp_wifi_init(). */
    if (xTaskCreatePinnedToCore(music_asset_task, "music_asset", ASSET_TASK_STACK, net,
                                ASSET_TASK_PRIO, &net->asset_task, 0) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreatePinnedToCore(music_net_task, "music_net", NET_TASK_STACK, net,
                                NET_TASK_PRIO, &net->task, 0) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void music_net_stop(music_net_handle_t net)
{
    if (!net) {
        return;
    }
    atomic_store(&net->stop_requested, true);
    if (net->resume_sem) {
        xSemaphoreGive(net->resume_sem);
    }
    if (net->asset_task) {
        xTaskNotifyGive(net->asset_task);
    }
    if (net->wifi_lock) {
        xSemaphoreTake(net->wifi_lock, portMAX_DELAY);
        if (net->wifi_started) {
            (void)esp_wifi_disconnect();
            (void)esp_wifi_stop();
            net->wifi_started = false;
        }
        xSemaphoreGive(net->wifi_lock);
    }
}

void music_net_restore_snapshot(music_net_handle_t net, const music_snapshot_t *snap)
{
    if (!net || !snap) {
        return;
    }
    xSemaphoreTake(net->mutex, portMAX_DELAY);
    net->snapshot = *snap;
    xSemaphoreGive(net->mutex);
    atomic_store(&net->resume_hold, true);
    net->resume_hold_since_ms = monotonic_ms();
}

void music_net_suspend(music_net_handle_t net)
{
    if (!net) {
        return;
    }
    if (net->resume_sem) {
        (void)xSemaphoreTake(net->resume_sem, 0);
    }
    atomic_store(&net->resume_hold, true);
    net->resume_hold_since_ms = monotonic_ms();
    atomic_store(&net->suspend_requested, true);
    /* Cut Wi-Fi first so RF/TCP activity cannot keep the chip out of light sleep. */
    if (net->wifi_lock) {
        xSemaphoreTake(net->wifi_lock, portMAX_DELAY);
        if (net->wifi_started) {
            (void)esp_wifi_disconnect();
            (void)esp_wifi_stop();
            net->wifi_started = false;
        }
        xSemaphoreGive(net->wifi_lock);
    }
    if (net->task) {
        const int wait_ticks = atomic_load(&net->wifi_init_done) ? 300 : 600;
        for (int i = 0; i < wait_ticks && !atomic_load(&net->suspended_ack); ++i) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }
    if (net->wifi_lock) {
        xSemaphoreTake(net->wifi_lock, portMAX_DELAY);
        if (net->wifi_started) {
            (void)esp_wifi_disconnect();
            (void)esp_wifi_stop();
            net->wifi_started = false;
        }
        xSemaphoreGive(net->wifi_lock);
    }
    xEventGroupClearBits(net->wifi_events, WIFI_BIT_CONNECTED);
    ESP_LOGI(TAG, "Network suspended (ack=%d); holding last snapshot for wake display",
             (int)atomic_load(&net->suspended_ack));
}

void music_net_resume(music_net_handle_t net)
{
    if (!net) {
        return;
    }
    atomic_store(&net->resume_hold, true);
    net->resume_hold_since_ms = monotonic_ms();
    atomic_store(&net->suspend_requested, false);
    if (net->wifi_lock) {
        xSemaphoreTake(net->wifi_lock, portMAX_DELAY);
        if (!net->wifi_started && net->wifi_configured) {
            esp_err_t err = esp_wifi_start();
            if (err == ESP_OK) {
                net->wifi_started = true;
                (void)esp_wifi_set_ps(WIFI_PS_NONE);
                ESP_LOGI(TAG, "Wi-Fi restarted on wake");
            } else {
                ESP_LOGW(TAG, "Wi-Fi resume failed: %s", esp_err_to_name(err));
            }
        }
        xSemaphoreGive(net->wifi_lock);
    }
    music_command_msg_t refresh = {.cmd = MUSIC_CMD_REFRESH, .value = 0};
    (void)music_net_send_command(net, refresh);
    if (net->asset_task) {
        xTaskNotifyGive(net->asset_task);
    }
    if (net->resume_sem) {
        xSemaphoreGive(net->resume_sem);
    }
    ESP_LOGI(TAG, "Network resume requested (wifi_started=%d); snapshot held until host refresh",
             net->wifi_started ? 1 : 0);
}

void music_net_delete(music_net_handle_t net)
{
    if (!net) {
        return;
    }
    music_net_stop(net);
    mbedtls_platform_zeroize(net->pending_ssid, sizeof(net->pending_ssid));
    mbedtls_platform_zeroize(net->pending_pass, sizeof(net->pending_pass));
    if (net->wifi_handler) {
        (void)esp_event_handler_instance_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                                    net->wifi_handler);
    }
    if (net->ip_handler) {
        (void)esp_event_handler_instance_unregister(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                                    net->ip_handler);
    }
    if (net->cmd_queue) {
        vQueueDelete(net->cmd_queue);
    }
    if (net->resume_sem) {
        vSemaphoreDelete(net->resume_sem);
    }
    if (net->wifi_events) {
        vEventGroupDelete(net->wifi_events);
    }
    if (net->wifi_lock) {
        vSemaphoreDelete(net->wifi_lock);
    }
    if (net->mutex) {
        vSemaphoreDelete(net->mutex);
    }
    free(net);
}

void music_net_get_snapshot(music_net_handle_t net, music_snapshot_t *out)
{
    if (!net || !out) {
        return;
    }
    xSemaphoreTake(net->mutex, portMAX_DELAY);
    *out = net->snapshot;
    xSemaphoreGive(net->mutex);
}

esp_err_t music_net_send_command(music_net_handle_t net, music_command_msg_t msg)
{
    if (!net || !net->cmd_queue) {
        return ESP_ERR_INVALID_ARG;
    }
    if (msg.cmd == MUSIC_CMD_RECONNECT) {
        atomic_store(&net->reconnect_requested, true);
    }
    return xQueueSend(net->cmd_queue, &msg, 0) == pdTRUE ? ESP_OK : ESP_ERR_TIMEOUT;
}

void music_net_set_wall_active(music_net_handle_t net, bool active)
{
    if (!net) return;
    bool prev = atomic_exchange(&net->wall_active, active);
    if (active && !prev && net->asset_task) {
        xTaskNotifyGive(net->asset_task);
    }
}
