// SPDX-License-Identifier: Apache-2.0
/* Minimal, LAN-facing HTTP API on esp_http_server:
 *   GET  /api/status                -> JSON device/time/storage summary
 *   GET  /api/clips                 -> JSON array of sidecars (+ "pulled")
 *   GET  /api/metrics               -> JSON array of metrics file names
 *   GET  /clips/<name>.avi|.json    -> file
 *   GET  /metrics/<day>.jsonl       -> file
 *   POST /api/pulled?clip=<name>    -> write the pulled marker
 * Optional bearer token; every authenticated request refreshes "last seen". */
#include "app_station_link.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "esp_check.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "station_link";

#define CHUNK_BYTES 8192
#define NAME_MAX_LEN 48
#define TOKEN_MAX 64
#define JSON_LINE_MAX 256
#define PATH_MAX_LEN 160

struct app_station_link {
    httpd_handle_t server;
    app_storage_handle_t storage;
    char token[TOKEN_MAX];
    char device_name[32];
    volatile int64_t last_seen_us;
    uint8_t *chunk; /* PSRAM scratch for file streaming */
};

static bool safe_name(const char *name)
{
    /* Flat directories only: no separators, no dot-dot, printable ASCII. */
    const size_t n = strlen(name);
    if (!n || n >= NAME_MAX_LEN || strstr(name, "..")) return false;
    for (size_t i = 0; i < n; ++i) {
        const char c = name[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '-')) {
            return false;
        }
    }
    return true;
}

static bool authorized(struct app_station_link *link, httpd_req_t *req)
{
    if (!link->token[0]) {
        link->last_seen_us = esp_timer_get_time();
        return true;
    }
    char header[TOKEN_MAX + 8] = { 0 };
    bool ok = false;
    if (httpd_req_get_hdr_value_str(req, "Authorization", header, sizeof(header)) == ESP_OK) {
        ok = strncmp(header, "Bearer ", 7) == 0 && strcmp(header + 7, link->token) == 0;
    }
    if (!ok) {
        char query[TOKEN_MAX + 16] = { 0 };
        char value[TOKEN_MAX] = { 0 };
        if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK &&
            httpd_query_key_value(query, "token", value, sizeof(value)) == ESP_OK) {
            ok = strcmp(value, link->token) == 0;
        }
    }
    if (ok) {
        link->last_seen_us = esp_timer_get_time();
    } else {
        httpd_resp_set_status(req, "401 Unauthorized");
        httpd_resp_sendstr(req, "token required");
    }
    return ok;
}

static esp_err_t send_file(struct app_station_link *link, httpd_req_t *req, const char *dir, const char *name,
                           const char *content_type)
{
    char path[APP_STORAGE_PATH_MAX];
    snprintf(path, sizeof(path), "%s/%s/%s", app_storage_mount_point(link->storage), dir, name);
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) {
        httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "no such file");
        return ESP_OK;
    }
    FILE *f = fopen(path, "rb");
    if (!f) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "open failed");
        return ESP_OK;
    }
    httpd_resp_set_type(req, content_type);
    char length[24];
    snprintf(length, sizeof(length), "%ld", (long)st.st_size);
    httpd_resp_set_hdr(req, "X-File-Size", length);
    size_t n;
    esp_err_t err = ESP_OK;
    while ((n = fread(link->chunk, 1, CHUNK_BYTES, f)) > 0) {
        err = httpd_resp_send_chunk(req, (const char *)link->chunk, n);
        if (err != ESP_OK) break;
    }
    fclose(f);
    if (err == ESP_OK) {
        err = httpd_resp_send_chunk(req, NULL, 0);
    }
    return err;
}

static const char *file_name_from_uri(httpd_req_t *req, const char *prefix)
{
    const size_t plen = strlen(prefix);
    if (strncmp(req->uri, prefix, plen) != 0) return NULL;
    const char *name = req->uri + plen;
    const char *q = strchr(name, '?');
    static __thread char buffer[NAME_MAX_LEN];
    const size_t n = q ? (size_t)(q - name) : strlen(name);
    if (n >= sizeof(buffer)) return NULL;
    memcpy(buffer, name, n);
    buffer[n] = '\0';
    return safe_name(buffer) ? buffer : NULL;
}

static esp_err_t handle_clip_file(httpd_req_t *req)
{
    struct app_station_link *link = req->user_ctx;
    if (!authorized(link, req)) return ESP_OK;
    const char *name = file_name_from_uri(req, "/clips/");
    if (!name) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad name");
        return ESP_OK;
    }
    const char *type = strstr(name, ".json") ? "application/json" : "video/x-msvideo";
    return send_file(link, req, APP_STORAGE_CLIP_DIR, name, type);
}

static esp_err_t handle_metrics_file(httpd_req_t *req)
{
    struct app_station_link *link = req->user_ctx;
    if (!authorized(link, req)) return ESP_OK;
    const char *name = file_name_from_uri(req, "/metrics/");
    if (!name) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad name");
        return ESP_OK;
    }
    return send_file(link, req, APP_STORAGE_METRICS_DIR, name, "application/x-ndjson");
}

/* Streams a JSON array built from a directory listing; each entry comes from a sidecar file. */
static esp_err_t handle_clips_index(httpd_req_t *req)
{
    struct app_station_link *link = req->user_ctx;
    if (!authorized(link, req)) return ESP_OK;
    char dir[APP_STORAGE_PATH_MAX];
    snprintf(dir, sizeof(dir), "%s/%s", app_storage_mount_point(link->storage), APP_STORAGE_CLIP_DIR);
    DIR *d = opendir(dir);
    if (!d) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "storage unavailable");
        return ESP_OK;
    }
    httpd_resp_set_type(req, "application/json");
    esp_err_t err = httpd_resp_send_chunk(req, "[", 1);
    bool first = true;
    struct dirent *e;
    while (err == ESP_OK && (e = readdir(d)) != NULL) {
        const size_t n = strlen(e->d_name);
        if (n < 6 || strcmp(e->d_name + n - 5, ".json") != 0 || n >= NAME_MAX_LEN) continue;
        char path[PATH_MAX_LEN];
        snprintf(path, sizeof(path), "%.95s/%.47s", dir, e->d_name);
        FILE *f = fopen(path, "r");
        if (!f) continue;
        char line[JSON_LINE_MAX];
        const bool have = fgets(line, sizeof(line), f) != NULL;
        fclose(f);
        if (!have) continue;
        char *end = strrchr(line, '}');
        if (!end) continue;
        *end = '\0';
        char base[NAME_MAX_LEN];
        memcpy(base, e->d_name, n - 5);
        base[n - 5] = '\0';
        snprintf(path, sizeof(path), "%.95s/%.47s.pulled", dir, base);
        struct stat st;
        const bool pulled = stat(path, &st) == 0;
        char entry[JSON_LINE_MAX + 32];
        snprintf(entry, sizeof(entry), "%s%s,\"pulled\":%s}", first ? "" : ",", line, pulled ? "true" : "false");
        first = false;
        err = httpd_resp_send_chunk(req, entry, strlen(entry));
    }
    closedir(d);
    if (err == ESP_OK) err = httpd_resp_send_chunk(req, "]", 1);
    if (err == ESP_OK) err = httpd_resp_send_chunk(req, NULL, 0);
    return err;
}

static esp_err_t handle_metrics_index(httpd_req_t *req)
{
    struct app_station_link *link = req->user_ctx;
    if (!authorized(link, req)) return ESP_OK;
    char dir[APP_STORAGE_PATH_MAX];
    snprintf(dir, sizeof(dir), "%s/%s", app_storage_mount_point(link->storage), APP_STORAGE_METRICS_DIR);
    DIR *d = opendir(dir);
    if (!d) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "storage unavailable");
        return ESP_OK;
    }
    httpd_resp_set_type(req, "application/json");
    esp_err_t err = httpd_resp_send_chunk(req, "[", 1);
    bool first = true;
    struct dirent *e;
    while (err == ESP_OK && (e = readdir(d)) != NULL) {
        if (!strstr(e->d_name, ".jsonl") || strlen(e->d_name) >= NAME_MAX_LEN) continue;
        char entry[NAME_MAX_LEN + 4];
        snprintf(entry, sizeof(entry), "%s\"%.47s\"", first ? "" : ",", e->d_name);
        first = false;
        err = httpd_resp_send_chunk(req, entry, strlen(entry));
    }
    closedir(d);
    if (err == ESP_OK) err = httpd_resp_send_chunk(req, "]", 1);
    if (err == ESP_OK) err = httpd_resp_send_chunk(req, NULL, 0);
    return err;
}

static esp_err_t handle_status(httpd_req_t *req)
{
    struct app_station_link *link = req->user_ctx;
    if (!authorized(link, req)) return ESP_OK;
    app_storage_stats_t stats = { 0 };
    (void)app_storage_stats(link->storage, &stats);
    char body[256];
    snprintf(body, sizeof(body),
             "{\"device\":\"%s\",\"time\":%lu,\"clips\":%lu,\"pending\":%lu,\"storage_pct\":%u,"
             "\"free_bytes\":%llu}",
             link->device_name, (unsigned long)time(NULL), (unsigned long)stats.clip_count,
             (unsigned long)stats.pending_count, (unsigned)stats.used_percent,
             (unsigned long long)stats.free_bytes);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, body);
}

static esp_err_t handle_pulled(httpd_req_t *req)
{
    struct app_station_link *link = req->user_ctx;
    if (!authorized(link, req)) return ESP_OK;
    char query[NAME_MAX_LEN + TOKEN_MAX + 16] = { 0 };
    char clip[NAME_MAX_LEN] = { 0 };
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) != ESP_OK ||
        httpd_query_key_value(query, "clip", clip, sizeof(clip)) != ESP_OK || !safe_name(clip)) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "clip=<name> required");
        return ESP_OK;
    }
    const esp_err_t err = app_storage_clip_mark_pulled(link->storage, clip);
    if (err != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, esp_err_to_name(err));
        return ESP_OK;
    }
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

esp_err_t app_station_link_start(const app_station_link_config_t *config, app_storage_handle_t storage,
                                 app_station_link_handle_t *out_handle)
{
    ESP_RETURN_ON_FALSE(config && storage && out_handle && config->port, ESP_ERR_INVALID_ARG, TAG, "args");
    ESP_RETURN_ON_FALSE(!config->token || strlen(config->token) < TOKEN_MAX, ESP_ERR_INVALID_ARG, TAG, "token too long");
    *out_handle = NULL;
    struct app_station_link *link = calloc(1, sizeof(*link));
    ESP_RETURN_ON_FALSE(link, ESP_ERR_NO_MEM, TAG, "alloc");
    link->storage = storage;
    if (config->token) strncpy(link->token, config->token, sizeof(link->token) - 1);
    strncpy(link->device_name, config->device_name ? config->device_name : "cafe-node", sizeof(link->device_name) - 1);
    link->chunk = malloc(CHUNK_BYTES);
    if (!link->chunk) {
        free(link);
        return ESP_ERR_NO_MEM;
    }
    httpd_config_t http = HTTPD_DEFAULT_CONFIG();
    http.server_port = config->port;
    http.uri_match_fn = httpd_uri_match_wildcard;
    http.lru_purge_enable = true;
    http.max_uri_handlers = 8;
    esp_err_t err = httpd_start(&link->server, &http);
    if (err != ESP_OK) {
        free(link->chunk);
        free(link);
        return err;
    }
    const httpd_uri_t routes[] = {
        { .uri = "/api/status", .method = HTTP_GET, .handler = handle_status, .user_ctx = link },
        { .uri = "/api/clips", .method = HTTP_GET, .handler = handle_clips_index, .user_ctx = link },
        { .uri = "/api/metrics", .method = HTTP_GET, .handler = handle_metrics_index, .user_ctx = link },
        { .uri = "/api/pulled", .method = HTTP_POST, .handler = handle_pulled, .user_ctx = link },
        { .uri = "/clips/*", .method = HTTP_GET, .handler = handle_clip_file, .user_ctx = link },
        { .uri = "/metrics/*", .method = HTTP_GET, .handler = handle_metrics_file, .user_ctx = link },
    };
    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]) && err == ESP_OK; ++i) {
        err = httpd_register_uri_handler(link->server, &routes[i]);
    }
    if (err != ESP_OK) {
        httpd_stop(link->server);
        free(link->chunk);
        free(link);
        return err;
    }
    if (!link->token[0]) {
        ESP_LOGW(TAG, "no station token configured: the API is open to the local network");
    }
    ESP_LOGI(TAG, "listening on port %u", (unsigned)config->port);
    *out_handle = link;
    return ESP_OK;
}

bool app_station_link_seen_within(app_station_link_handle_t link, uint32_t window_ms)
{
    if (!link || !link->last_seen_us) return false;
    return (esp_timer_get_time() - link->last_seen_us) <= (int64_t)window_ms * 1000;
}

esp_err_t app_station_link_stop(app_station_link_handle_t *handle)
{
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_INVALID_ARG, TAG, "null");
    struct app_station_link *link = *handle;
    if (!link) return ESP_OK;
    httpd_stop(link->server);
    free(link->chunk);
    free(link);
    *handle = NULL;
    return ESP_OK;
}
