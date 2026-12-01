// SPDX-License-Identifier: Apache-2.0
/* FAT-backed clip ring. Layout under the mount point:
 *   clips/<unix>_<seq>.avi      Motion-JPEG clip
 *   clips/<unix>_<seq>.json     sidecar: start time, frames, peak people, size
 *   clips/<unix>_<seq>.pulled   marker written once the station copied the clip
 *   metrics/YYYYMMDD.jsonl      one JSON object per line, appended by the application
 * Pruning deletes the oldest pulled clips first, then the oldest unpulled ones. */
#include "app_storage.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "esp_check.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "esp_vfs_fat_nand.h"
#include "bsp/esp_mosaico.h"

static const char *TAG = "app_storage";

#define NAME_MAX_LEN 32
#define ALLOC_UNIT_BYTES (16 * 1024)
#define MAX_OPEN_FILES 4
#define PRUNE_PASSES 2

struct app_storage {
    app_storage_config_t config;
    spi_nand_flash_device_t *nand;
    bool mounted;
    uint16_t sequence;
    uint32_t sequence_time;
    struct app_storage_clip *open_clip;
};

struct app_storage_clip {
    struct app_storage *owner;
    FILE *file;
    avi_writer_handle_t writer;
    char name[NAME_MAX_LEN];
    uint32_t unix_time;
};

static bool ends_with(const char *name, const char *suffix)
{
    const size_t n = strlen(name), s = strlen(suffix);
    return n >= s && strcmp(name + n - s, suffix) == 0;
}

static void path_join(char *out, size_t out_size, const struct app_storage *s, const char *dir, const char *name)
{
    snprintf(out, out_size, "%s/%s/%s", s->config.mount_point, dir, name ? name : "");
    if (!name) {
        out[strlen(out) - 1] = '\0'; /* drop trailing slash */
    }
}

static esp_err_t mount_nand(struct app_storage *s)
{
    const bsp_nand_flash_config_t nand_config = BSP_NAND_FLASH_DEFAULT_CONFIG();
    ESP_RETURN_ON_ERROR(bsp_nand_flash_init(&nand_config, &s->nand), TAG, "NAND init");
    const esp_vfs_fat_mount_config_t mount = {
        .max_files = MAX_OPEN_FILES,
        .format_if_mount_failed = s->config.format_if_mount_failed,
        .allocation_unit_size = ALLOC_UNIT_BYTES,
    };
    esp_err_t err = esp_vfs_fat_nand_mount(s->config.mount_point, s->nand, &mount);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "FAT mount on NAND failed: %s", esp_err_to_name(err));
        bsp_nand_flash_deinit();
        s->nand = NULL;
        return err;
    }
    s->mounted = true;
    return ESP_OK;
}

static esp_err_t ensure_dir(const char *path)
{
    struct stat st;
    if (stat(path, &st) == 0) {
        return S_ISDIR(st.st_mode) ? ESP_OK : ESP_ERR_INVALID_STATE;
    }
    return mkdir(path, 0775) == 0 ? ESP_OK : ESP_FAIL;
}

esp_err_t app_storage_init(const app_storage_config_t *config, app_storage_handle_t *out_handle)
{
    ESP_RETURN_ON_FALSE(config && out_handle && config->mount_point && config->mount_point[0] == '/',
                        ESP_ERR_INVALID_ARG, TAG, "invalid config");
    ESP_RETURN_ON_FALSE(config->reserve_percent >= 1 && config->reserve_percent <= 50 && config->max_clip_bytes,
                        ESP_ERR_INVALID_ARG, TAG, "invalid limits");
    *out_handle = NULL;
    struct app_storage *s = calloc(1, sizeof(*s));
    ESP_RETURN_ON_FALSE(s, ESP_ERR_NO_MEM, TAG, "alloc");
    s->config = *config;
    esp_err_t err = ESP_ERR_NOT_SUPPORTED;
    if (config->backend == APP_STORAGE_BACKEND_NAND) {
        err = mount_nand(s);
    } else if (config->backend == APP_STORAGE_BACKEND_PREMOUNTED) {
        err = ESP_OK; /* the owner (USB export) mounted it; we only use the layout */
    }
    if (err != ESP_OK) {
        free(s);
        return err;
    }
    char path[APP_STORAGE_PATH_MAX];
    path_join(path, sizeof(path), s, APP_STORAGE_CLIP_DIR, NULL);
    err = ensure_dir(path);
    if (err == ESP_OK) {
        path_join(path, sizeof(path), s, APP_STORAGE_METRICS_DIR, NULL);
        err = ensure_dir(path);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "directory layout failed: %s", esp_err_to_name(err));
        app_storage_handle_t tmp = s;
        app_storage_deinit(&tmp);
        return err;
    }
    *out_handle = s;
    ESP_LOGI(TAG, "mounted %s", config->mount_point);
    return ESP_OK;
}

static esp_err_t volume_space(struct app_storage *s, uint64_t *total, uint64_t *free_bytes)
{
    /* esp_vfs_fat_info takes the mount path and reports bytes. */
    return esp_vfs_fat_info(s->config.mount_point, total, free_bytes);
}

typedef struct {
    char name[NAME_MAX_LEN]; /* base name without extension */
    bool pulled;
} clip_entry_t;

static bool marker_exists(struct app_storage *s, const char *base, const char *ext)
{
    char path[APP_STORAGE_PATH_MAX];
    char name[NAME_MAX_LEN + 8];
    snprintf(name, sizeof(name), "%s%s", base, ext);
    path_join(path, sizeof(path), s, APP_STORAGE_CLIP_DIR, name);
    struct stat st;
    return stat(path, &st) == 0;
}

/* Visit finished clips; returns the oldest matching the pulled filter and counts. */
static esp_err_t scan_clips(struct app_storage *s, uint32_t *count, uint32_t *pending, clip_entry_t *oldest_pulled,
                            clip_entry_t *oldest_unpulled)
{
    char dir[APP_STORAGE_PATH_MAX];
    path_join(dir, sizeof(dir), s, APP_STORAGE_CLIP_DIR, NULL);
    DIR *d = opendir(dir);
    ESP_RETURN_ON_FALSE(d, ESP_FAIL, TAG, "opendir %s", dir);
    *count = 0;
    *pending = 0;
    if (oldest_pulled) oldest_pulled->name[0] = '\0';
    if (oldest_unpulled) oldest_unpulled->name[0] = '\0';
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (!ends_with(e->d_name, ".avi") || strlen(e->d_name) >= NAME_MAX_LEN) {
            continue;
        }
        char base[NAME_MAX_LEN];
        strncpy(base, e->d_name, sizeof(base));
        base[strlen(base) - 4] = '\0';
        if (s->open_clip && strcmp(base, s->open_clip->name) == 0) {
            continue; /* still being written */
        }
        const bool pulled = marker_exists(s, base, ".pulled");
        ++*count;
        if (!pulled) ++*pending;
        clip_entry_t *slot = pulled ? oldest_pulled : oldest_unpulled;
        /* Names start with the zero-padded unix time, so string order is time order. */
        if (slot && (slot->name[0] == '\0' || strcmp(base, slot->name) < 0)) {
            strncpy(slot->name, base, sizeof(slot->name));
            slot->pulled = pulled;
        }
    }
    closedir(d);
    return ESP_OK;
}

const char *app_storage_mount_point(app_storage_handle_t s)
{
    return s ? s->config.mount_point : NULL;
}

static bool usable(const struct app_storage *s)
{
    return s->mounted || s->config.backend == APP_STORAGE_BACKEND_PREMOUNTED;
}

esp_err_t app_storage_stats(app_storage_handle_t s, app_storage_stats_t *out)
{
    ESP_RETURN_ON_FALSE(s && out && usable(s), ESP_ERR_INVALID_ARG, TAG, "bad args");
    memset(out, 0, sizeof(*out));
    ESP_RETURN_ON_ERROR(volume_space(s, &out->total_bytes, &out->free_bytes), TAG, "volume info");
    if (out->total_bytes) {
        out->used_percent = (uint8_t)(((out->total_bytes - out->free_bytes) * 100u) / out->total_bytes);
    }
    return scan_clips(s, &out->clip_count, &out->pending_count, NULL, NULL);
}

static void remove_clip(struct app_storage *s, const char *base)
{
    static const char *const exts[] = { ".avi", ".json", ".pulled" };
    for (size_t i = 0; i < sizeof(exts) / sizeof(exts[0]); ++i) {
        char path[APP_STORAGE_PATH_MAX];
        char name[NAME_MAX_LEN + 8];
        snprintf(name, sizeof(name), "%s%s", base, exts[i]);
        path_join(path, sizeof(path), s, APP_STORAGE_CLIP_DIR, name);
        if (unlink(path) != 0 && errno != ENOENT) {
            ESP_LOGW(TAG, "unlink %s: errno %d", path, errno);
        }
    }
    ESP_LOGI(TAG, "pruned clip %s", base);
}

/* Free space until reserve + one maximum clip fits; oldest pulled clips go first. */
static esp_err_t make_room(struct app_storage *s)
{
    for (int pass = 0; pass < 1000; ++pass) {
        uint64_t total = 0, free_bytes = 0;
        ESP_RETURN_ON_ERROR(volume_space(s, &total, &free_bytes), TAG, "volume info");
        const uint64_t reserve = (total * s->config.reserve_percent) / 100u;
        if (free_bytes >= reserve + s->config.max_clip_bytes) {
            return ESP_OK;
        }
        uint32_t count, pending;
        clip_entry_t pulled, unpulled;
        ESP_RETURN_ON_ERROR(scan_clips(s, &count, &pending, &pulled, &unpulled), TAG, "scan");
        if (pulled.name[0]) {
            remove_clip(s, pulled.name);
        } else if (unpulled.name[0]) {
            ESP_LOGW(TAG, "dropping unpulled clip %s: station has not synced", unpulled.name);
            remove_clip(s, unpulled.name);
        } else {
            return ESP_ERR_NO_MEM;
        }
    }
    return ESP_ERR_NO_MEM;
}

esp_err_t app_storage_clip_begin(app_storage_handle_t s, uint32_t unix_time, uint16_t width, uint16_t height,
                                 uint8_t fps, app_storage_clip_handle_t *out_clip)
{
    ESP_RETURN_ON_FALSE(s && out_clip && usable(s), ESP_ERR_INVALID_ARG, TAG, "bad args");
    *out_clip = NULL;
    ESP_RETURN_ON_FALSE(!s->open_clip, ESP_ERR_INVALID_STATE, TAG, "clip already open");
    ESP_RETURN_ON_ERROR(make_room(s), TAG, "no room for a clip");

    struct app_storage_clip *clip = calloc(1, sizeof(*clip));
    ESP_RETURN_ON_FALSE(clip, ESP_ERR_NO_MEM, TAG, "alloc clip");
    if (unix_time == s->sequence_time) {
        ++s->sequence;
    } else {
        s->sequence_time = unix_time;
        s->sequence = 0;
    }
    snprintf(clip->name, sizeof(clip->name), "%010lu_%02u", (unsigned long)unix_time, (unsigned)s->sequence);
    clip->unix_time = unix_time;
    clip->owner = s;

    char path[APP_STORAGE_PATH_MAX];
    char name[NAME_MAX_LEN + 8];
    snprintf(name, sizeof(name), "%s.avi", clip->name);
    path_join(path, sizeof(path), s, APP_STORAGE_CLIP_DIR, name);
    clip->file = fopen(path, "wb+");
    if (!clip->file) {
        ESP_LOGE(TAG, "open %s: errno %d", path, errno);
        free(clip);
        return ESP_FAIL;
    }
    const avi_writer_config_t cfg = { .width = width, .height = height, .fps = fps, .max_frames = 0 };
    clip->writer = avi_writer_open(clip->file, &cfg);
    if (!clip->writer) {
        fclose(clip->file);
        unlink(path);
        free(clip);
        return ESP_FAIL;
    }
    s->open_clip = clip;
    *out_clip = clip;
    return ESP_OK;
}

esp_err_t app_storage_clip_write(app_storage_clip_handle_t clip, const void *jpeg, size_t size)
{
    ESP_RETURN_ON_FALSE(clip && clip->writer && jpeg && size, ESP_ERR_INVALID_ARG, TAG, "bad frame");
    if (avi_writer_bytes(clip->writer) + size + 16u > clip->owner->config.max_clip_bytes) {
        return ESP_ERR_NO_MEM;
    }
    return avi_writer_add_frame(clip->writer, jpeg, size) ? ESP_OK : ESP_FAIL;
}

esp_err_t app_storage_clip_end(app_storage_clip_handle_t clip, uint8_t peak_people)
{
    ESP_RETURN_ON_FALSE(clip && clip->owner, ESP_ERR_INVALID_ARG, TAG, "bad clip");
    struct app_storage *s = clip->owner;
    const uint32_t frames = avi_writer_frame_count(clip->writer);
    const uint64_t bytes = avi_writer_bytes(clip->writer);
    const bool finished = avi_writer_finish(&clip->writer);
    fclose(clip->file);
    esp_err_t err = finished ? ESP_OK : ESP_FAIL;

    char path[APP_STORAGE_PATH_MAX];
    char name[NAME_MAX_LEN + 8];
    if (frames == 0) {
        snprintf(name, sizeof(name), "%s.avi", clip->name);
        path_join(path, sizeof(path), s, APP_STORAGE_CLIP_DIR, name);
        unlink(path); /* nothing worth keeping */
    } else {
        snprintf(name, sizeof(name), "%s.json", clip->name);
        path_join(path, sizeof(path), s, APP_STORAGE_CLIP_DIR, name);
        FILE *side = fopen(path, "w");
        if (side) {
            fprintf(side, "{\"clip\":\"%s.avi\",\"start\":%lu,\"frames\":%lu,\"peak_people\":%u,\"bytes\":%llu}\n",
                    clip->name, (unsigned long)clip->unix_time, (unsigned long)frames, (unsigned)peak_people,
                    (unsigned long long)bytes);
            fclose(side);
        } else {
            ESP_LOGW(TAG, "sidecar %s not written", path);
        }
    }
    s->open_clip = NULL;
    free(clip);
    return err;
}

esp_err_t app_storage_metrics_append(app_storage_handle_t s, uint32_t unix_time, const char *json_line)
{
    ESP_RETURN_ON_FALSE(s && json_line && usable(s), ESP_ERR_INVALID_ARG, TAG, "bad args");
    const time_t t = (time_t)unix_time;
    struct tm tm;
    gmtime_r(&t, &tm);
    char name[NAME_MAX_LEN];
    strftime(name, sizeof(name), "%Y%m%d.jsonl", &tm);
    char path[APP_STORAGE_PATH_MAX];
    path_join(path, sizeof(path), s, APP_STORAGE_METRICS_DIR, name);
    FILE *f = fopen(path, "a");
    ESP_RETURN_ON_FALSE(f, ESP_FAIL, TAG, "open %s", path);
    const bool ok = fputs(json_line, f) >= 0 && fputc('\n', f) != EOF;
    fclose(f);
    return ok ? ESP_OK : ESP_FAIL;
}

esp_err_t app_storage_clip_mark_pulled(app_storage_handle_t s, const char *clip_name)
{
    ESP_RETURN_ON_FALSE(s && clip_name && strlen(clip_name) < NAME_MAX_LEN, ESP_ERR_INVALID_ARG, TAG, "bad name");
    char base[NAME_MAX_LEN];
    strncpy(base, clip_name, sizeof(base));
    if (ends_with(base, ".avi")) {
        base[strlen(base) - 4] = '\0';
    }
    char path[APP_STORAGE_PATH_MAX];
    char name[NAME_MAX_LEN + 8];
    snprintf(name, sizeof(name), "%s.pulled", base);
    path_join(path, sizeof(path), s, APP_STORAGE_CLIP_DIR, name);
    FILE *f = fopen(path, "w");
    ESP_RETURN_ON_FALSE(f, ESP_FAIL, TAG, "marker %s", path);
    fclose(f);
    return ESP_OK;
}

esp_err_t app_storage_deinit(app_storage_handle_t *handle)
{
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_INVALID_ARG, TAG, "null");
    struct app_storage *s = *handle;
    if (!s) {
        return ESP_OK;
    }
    ESP_RETURN_ON_FALSE(!s->open_clip, ESP_ERR_INVALID_STATE, TAG, "clip still open");
    if (s->mounted) {
        esp_vfs_fat_nand_unmount(s->config.mount_point, s->nand);
        s->mounted = false;
    }
    if (s->nand) {
        bsp_nand_flash_deinit();
    }
    free(s);
    *handle = NULL;
    return ESP_OK;
}
