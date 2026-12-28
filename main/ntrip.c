#include "ntrip.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "app_config.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "gnss.h"
#include "lwip/netdb.h"
#include "lwip/sockets.h"
#include "mbedtls/base64.h"
#include "wifi.h"

#define NTRIP_BUF_LEN          1024
#define NTRIP_HEADER_TIMEOUT_US (10 * 1000000LL)
#define NTRIP_DATA_TIMEOUT_US   (30 * 1000000LL)
#define NTRIP_BACKOFF_MIN_MS    2000
#define NTRIP_BACKOFF_MAX_MS    30000
#define NTRIP_TASK_STACK        6144
#define NTRIP_TASK_PRIO         8
#define NTRIP_USER_AGENT        "NTRIP esp32-rtk/1.0"
#define RTCM_STATS_MAX          16
#define RTCM_LOG_PERIOD_US      (10 * 1000000LL)

static const char *TAG = "ntrip";

static SemaphoreHandle_t s_lock;
static ntrip_status_t s_status;

// HTTP chunked transfer decoding (NTRIP v2 casters may use it)
typedef enum { CH_SIZE, CH_EXT, CH_DATA, CH_DATA_END } chunk_state_t;
typedef struct {
    chunk_state_t state;
    size_t remaining;
} chunk_dec_t;

// Counts RTCM3 frames by message type, so the console shows what the caster actually sends
typedef struct {
    uint8_t  hdr[5];        // preamble 0xD3, 2 length bytes, 2 bytes holding the 12-bit message type
    size_t   hdr_len;
    size_t   skip;          // bytes left in the current frame (payload rest + CRC)
    uint16_t type[RTCM_STATS_MAX];
    uint32_t count[RTCM_STATS_MAX];
    int64_t  last_log_us;
} rtcm_stats_t;

static rtcm_stats_t s_rtcm;

static void set_state(ntrip_state_t state, const char *msg)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool changed = s_status.state != state || strcmp(s_status.message, msg);
    s_status.state = state;
    strlcpy(s_status.message, msg, sizeof(s_status.message));
    xSemaphoreGive(s_lock);
    if (changed) {
        if (state == NTRIP_ERROR) ESP_LOGW(TAG, "%s: %s", ntrip_state_str(state), msg);
        else ESP_LOGI(TAG, "%s %s", ntrip_state_str(state), msg);
    }
}

static int hexval(uint8_t c)
{
    if (c >= '0' && c <= '9') return c - '0';
    c = (uint8_t)tolower(c);
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

// Decodes in place; returns the number of payload bytes now at the start of buf.
static size_t chunk_decode(chunk_dec_t *d, uint8_t *buf, size_t len, bool *eos)
{
    size_t out = 0;
    for (size_t i = 0; i < len; i++) {
        uint8_t c = buf[i];
        switch (d->state) {
        case CH_SIZE:
            if (hexval(c) >= 0) {
                d->remaining = d->remaining * 16 + hexval(c);
                break;
            }
            if (c == ';') {
                d->state = CH_EXT;
                break;
            }
            if (c != '\n') break;   // ignore '\r' and whitespace
            /* fall through */
        case CH_EXT:
            if (c != '\n') break;
            if (d->remaining == 0) {
                *eos = true;        // last chunk
                return out;
            }
            d->state = CH_DATA;
            break;
        case CH_DATA: {
            size_t take = len - i < d->remaining ? len - i : d->remaining;
            memmove(buf + out, buf + i, take);
            out += take;
            i += take - 1;
            d->remaining -= take;
            if (d->remaining == 0) d->state = CH_DATA_END;
            break;
        }
        case CH_DATA_END:
            if (c == '\n') d->state = CH_SIZE;
            break;
        }
    }
    return out;
}

static int open_socket(const char *host, uint16_t port)
{
    char port_str[8];
    snprintf(port_str, sizeof(port_str), "%u", port);

    const struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM};
    struct addrinfo *res = NULL;
    if (getaddrinfo(host, port_str, &hints, &res) != 0 || !res) {
        set_state(NTRIP_ERROR, "DNS lookup failed");
        return -1;
    }

    int sock = socket(res->ai_family, res->ai_socktype, 0);
    if (sock >= 0) {
        const struct timeval rx_tv = {.tv_sec = 1};
        const struct timeval tx_tv = {.tv_sec = 5};
        setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &rx_tv, sizeof(rx_tv));
        setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &tx_tv, sizeof(tx_tv));
        if (connect(sock, res->ai_addr, res->ai_addrlen) != 0) {
            set_state(NTRIP_ERROR, "connect failed");
            close(sock);
            sock = -1;
        }
    }
    freeaddrinfo(res);
    return sock;
}

static bool send_all(int sock, const char *data, size_t len)
{
    while (len) {
        int n = send(sock, data, len, 0);
        if (n <= 0) return false;
        data += n;
        len -= n;
    }
    return true;
}

static int build_request(char *req, size_t len)
{
    const app_config_t *c = &g_config;
    char auth[200] = "";

    if (c->ntrip_user[0]) {
        char cred[sizeof(c->ntrip_user) + sizeof(c->ntrip_pass) + 1];
        unsigned char b64[176];
        size_t olen = 0;
        strlcpy(cred, c->ntrip_user, sizeof(cred));
        strlcat(cred, ":", sizeof(cred));
        strlcat(cred, c->ntrip_pass, sizeof(cred));
        if (mbedtls_base64_encode(b64, sizeof(b64), &olen, (const unsigned char *)cred, strlen(cred)) != 0) {
            return -1;
        }
        snprintf(auth, sizeof(auth), "Authorization: Basic %s\r\n", b64);
    }

    if (c->ntrip_version == 2) {
        return snprintf(req, len,
                        "GET /%s HTTP/1.1\r\n"
                        "Host: %s:%u\r\n"
                        "Ntrip-Version: Ntrip/2.0\r\n"
                        "User-Agent: " NTRIP_USER_AGENT "\r\n"
                        "%s"
                        "Connection: close\r\n\r\n",
                        c->ntrip_mount, c->ntrip_host, c->ntrip_port, auth);
    }
    return snprintf(req, len,
                    "GET /%s HTTP/1.0\r\n"
                    "Host: %s\r\n"
                    "User-Agent: " NTRIP_USER_AGENT "\r\n"
                    "%s\r\n",
                    c->ntrip_mount, c->ntrip_host, auth);
}

// Reads the caster response header. On success returns the number of payload
// bytes received past the header (moved to the start of buf); -1 on error.
static int read_header(int sock, char *buf, size_t buf_len, bool *chunked)
{
    size_t got = 0;
    int64_t deadline = esp_timer_get_time() + NTRIP_HEADER_TIMEOUT_US;
    char *payload = NULL;

    while (!payload) {
        if (got >= buf_len - 1) {
            set_state(NTRIP_ERROR, "header too long");
            return -1;
        }
        int n = recv(sock, buf + got, buf_len - 1 - got, 0);
        if (n == 0) {
            set_state(NTRIP_ERROR, "closed by caster");
            return -1;
        }
        if (n < 0) {
            if ((errno != EAGAIN && errno != EWOULDBLOCK) || esp_timer_get_time() > deadline) {
                set_state(NTRIP_ERROR, "no response");
                return -1;
            }
            continue;
        }
        got += n;
        buf[got] = '\0';

        char *eol = strstr(buf, "\r\n");
        if (!eol) continue;

        if (!strncmp(buf, "ICY 200", 7)) {
            // NTRIP v1: data follows the status line directly
            *chunked = false;
            payload = eol + 2;
        } else if (!strncmp(buf, "HTTP/1.", 7)) {
            char *end = strstr(buf, "\r\n\r\n");
            if (!end) continue;
            int code = atoi(buf + 9);
            if (code == 401) {
                set_state(NTRIP_ERROR, "unauthorized (401)");
                return -1;
            }
            if (code != 200) {
                char msg[32];
                snprintf(msg, sizeof(msg), "HTTP %d", code);
                set_state(NTRIP_ERROR, msg);
                return -1;
            }
            if (strcasestr(buf, "gnss/sourcetable")) {
                set_state(NTRIP_ERROR, "unknown mountpoint");
                return -1;
            }
            *chunked = strcasestr(buf, "transfer-encoding: chunked") != NULL;
            payload = end + 4;
        } else if (!strncmp(buf, "SOURCETABLE", 11)) {
            set_state(NTRIP_ERROR, "unknown mountpoint");
            return -1;
        } else {
            ESP_LOGW(TAG, "unexpected response: %.*s", (int)(eol - buf), buf);
            set_state(NTRIP_ERROR, "bad response");
            return -1;
        }
    }

    size_t extra = got - (payload - buf);
    memmove(buf, payload, extra);
    return (int)extra;
}

static void rtcm_count(uint16_t type)
{
    for (int i = 0; i < RTCM_STATS_MAX; i++) {
        if (!s_rtcm.count[i]) {
            s_rtcm.type[i] = type;
            s_rtcm.count[i] = 1;
            return;
        }
        if (s_rtcm.type[i] == type) {
            s_rtcm.count[i]++;
            return;
        }
    }
}

static void rtcm_scan(const uint8_t *data, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        if (s_rtcm.skip) {
            s_rtcm.skip--;
            continue;
        }
        uint8_t c = data[i];
        if (s_rtcm.hdr_len == 0 && c != 0xD3) continue;     // resync on the preamble
        s_rtcm.hdr[s_rtcm.hdr_len++] = c;
        if (s_rtcm.hdr_len == 2 && (c & 0xFC)) {            // reserved bits set: not a frame
            s_rtcm.hdr_len = c == 0xD3 ? 1 : 0;
            continue;
        }
        if (s_rtcm.hdr_len < 5) continue;

        size_t payload = ((size_t)(s_rtcm.hdr[1] & 0x03) << 8) | s_rtcm.hdr[2];
        uint16_t type = (uint16_t)(s_rtcm.hdr[3] << 4) | (s_rtcm.hdr[4] >> 4);
        s_rtcm.hdr_len = 0;
        if (payload < 2) continue;
        rtcm_count(type);
        s_rtcm.skip = payload - 2 + 3;
    }
}

static void rtcm_log(int64_t now)
{
    if (now - s_rtcm.last_log_us < RTCM_LOG_PERIOD_US) return;
    s_rtcm.last_log_us = now;

    char line[192];
    size_t pos = 0;
    for (int i = 0; i < RTCM_STATS_MAX && s_rtcm.count[i] && pos < sizeof(line); i++) {
        pos += snprintf(line + pos, sizeof(line) - pos, " %u:%lu", s_rtcm.type[i],
                        (unsigned long)s_rtcm.count[i]);
    }
    if (pos) ESP_LOGI(TAG, "RTCM messages in last 10 s (type:count):%s", line);
    memset(s_rtcm.count, 0, sizeof(s_rtcm.count));
}

// Returns false at the end of a chunked stream.
static bool forward(uint8_t *data, size_t len, chunk_dec_t *dec)
{
    bool eos = false;
    if (dec) len = chunk_decode(dec, data, len, &eos);
    if (len) {
        rtcm_scan(data, len);
        gnss_write_rtcm(data, len);
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_status.bytes_total += len;
        s_status.last_data_us = esp_timer_get_time();
        xSemaphoreGive(s_lock);
        set_state(NTRIP_STREAMING, "");
    }
    return !eos;
}

// Runs until the connection drops. Returns true if any corrections were received.
static bool stream(int sock, uint8_t *buf, size_t pending, bool chunked)
{
    chunk_dec_t dec = {0};
    chunk_dec_t *decp = chunked ? &dec : NULL;
    int64_t last_rx = esp_timer_get_time();
    int64_t last_gga = 0;
    bool got_data = false;

    memset(&s_rtcm, 0, sizeof(s_rtcm));
    s_rtcm.last_log_us = last_rx;
    set_state(NTRIP_CONNECTED, "waiting for data");
    if (pending) {
        got_data = true;
        if (!forward(buf, pending, decp)) return got_data;
    }

    for (;;) {
        int64_t now = esp_timer_get_time();

        if (g_config.gga_interval_s && now - last_gga >= g_config.gga_interval_s * 1000000LL) {
            char gga[GNSS_LINE_MAX + 2];
            if (gnss_get_last_gga(gga, GNSS_LINE_MAX)) {
                strcat(gga, "\r\n");
                if (!send_all(sock, gga, strlen(gga))) {
                    set_state(NTRIP_ERROR, "send failed");
                    return got_data;
                }
                last_gga = now;
            }
        }

        rtcm_log(now);

        if (!wifi_is_connected()) {
            set_state(NTRIP_ERROR, "WiFi lost");
            return got_data;
        }

        int n = recv(sock, buf, NTRIP_BUF_LEN, 0);
        if (n > 0) {
            last_rx = now;
            got_data = true;
            if (!forward(buf, n, decp)) {
                set_state(NTRIP_ERROR, "stream ended");
                return got_data;
            }
        } else if (n == 0) {
            set_state(NTRIP_ERROR, "closed by caster");
            return got_data;
        } else if (errno != EAGAIN && errno != EWOULDBLOCK) {
            set_state(NTRIP_ERROR, "receive error");
            return got_data;
        }

        if (now - last_rx > NTRIP_DATA_TIMEOUT_US) {
            set_state(NTRIP_ERROR, "no data (timeout)");
            return got_data;
        }
    }
}

static void ntrip_task(void *arg)
{
    static uint8_t buf[NTRIP_BUF_LEN];
    static char req[512];
    uint32_t backoff_ms = NTRIP_BACKOFF_MIN_MS;

    for (;;) {
        if (!wifi_is_connected()) {
            set_state(NTRIP_WAIT_WIFI, "");
            wifi_wait_connected(portMAX_DELAY);
        }

        set_state(NTRIP_CONNECTING, g_config.ntrip_host);
        bool got_data = false;
        int sock = open_socket(g_config.ntrip_host, g_config.ntrip_port);
        if (sock >= 0) {
            int len = build_request(req, sizeof(req));
            if (len <= 0 || len >= (int)sizeof(req)) {
                set_state(NTRIP_ERROR, "request too long");
            } else if (!send_all(sock, req, len)) {
                set_state(NTRIP_ERROR, "send failed");
            } else {
                bool chunked = false;
                int pending = read_header(sock, (char *)buf, sizeof(buf), &chunked);
                if (pending >= 0) got_data = stream(sock, buf, pending, chunked);
            }
            close(sock);
        }

        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_status.reconnects++;
        xSemaphoreGive(s_lock);

        if (got_data) backoff_ms = NTRIP_BACKOFF_MIN_MS;
        vTaskDelay(pdMS_TO_TICKS(backoff_ms));
        backoff_ms = backoff_ms * 2 > NTRIP_BACKOFF_MAX_MS ? NTRIP_BACKOFF_MAX_MS : backoff_ms * 2;
    }
}

esp_err_t ntrip_start(void)
{
    s_lock = xSemaphoreCreateMutex();
    if (!s_lock) return ESP_ERR_NO_MEM;

    if (!g_config.ntrip_host[0] || !g_config.ntrip_mount[0]) {
        set_state(NTRIP_DISABLED, "not configured");
        return ESP_OK;
    }
    if (xTaskCreate(ntrip_task, "ntrip", NTRIP_TASK_STACK, NULL, NTRIP_TASK_PRIO, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void ntrip_get_status(ntrip_status_t *out)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_status;
    xSemaphoreGive(s_lock);
}

const char *ntrip_state_str(ntrip_state_t state)
{
    switch (state) {
    case NTRIP_DISABLED:   return "disabled";
    case NTRIP_WAIT_WIFI:  return "waiting for WiFi";
    case NTRIP_CONNECTING: return "connecting";
    case NTRIP_CONNECTED:  return "connected";
    case NTRIP_STREAMING:  return "streaming";
    case NTRIP_ERROR:      return "error";
    default:               return "?";
    }
}
