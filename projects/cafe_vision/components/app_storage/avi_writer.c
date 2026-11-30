// SPDX-License-Identifier: Apache-2.0
/* Minimal RIFF/AVI (MJPG) muxer. Layout:
 *   RIFF 'AVI ' { LIST hdrl { avih, LIST strl { strh, strf } }, LIST movi { 00dc... }, idx1 }
 * Sizes that depend on the frame count are patched in finish(). Frames are padded to even
 * sizes as the AVI spec requires. */
#include "avi_writer.h"

#include <stdlib.h>
#include <string.h>

#define FOURCC(a, b, c, d) ((uint32_t)(a) | ((uint32_t)(b) << 8) | ((uint32_t)(c) << 16) | ((uint32_t)(d) << 24))
#define AVIF_HASINDEX 0x00000010u
#define AVIIF_KEYFRAME 0x00000010u
#define HDRL_SIZE 192u   /* fixed: avih (56+8) + LIST strl (4 + strh 56+8 + strf 40+8) + 'hdrl' */
#define MOVI_LIST_OFFSET (12u + 8u + HDRL_SIZE)

struct avi_writer {
    FILE *file;
    avi_writer_config_t config;
    uint32_t frame_count;
    uint32_t max_frames;
    uint32_t *index;          /* offset, size pairs relative to 'movi' */
    uint64_t movi_bytes;      /* bytes inside the movi LIST after its 'movi' tag */
    uint32_t max_frame_size;
    bool io_failed;
};

static bool put_u32(FILE *f, uint32_t v)
{
    const uint8_t b[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) };
    return fwrite(b, 1, 4, f) == 4;
}
static bool put_u16(FILE *f, uint16_t v)
{
    const uint8_t b[2] = { (uint8_t)v, (uint8_t)(v >> 8) };
    return fwrite(b, 1, 2, f) == 2;
}
static bool put_cc(FILE *f, uint32_t cc) { return put_u32(f, cc); }

static bool write_header(struct avi_writer *w, uint32_t frames, uint32_t movi_size, uint32_t riff_size)
{
    FILE *f = w->file;
    const uint32_t usec_per_frame = 1000000u / w->config.fps;
    bool ok = put_cc(f, FOURCC('R', 'I', 'F', 'F')) && put_u32(f, riff_size) && put_cc(f, FOURCC('A', 'V', 'I', ' '));
    ok = ok && put_cc(f, FOURCC('L', 'I', 'S', 'T')) && put_u32(f, HDRL_SIZE) && put_cc(f, FOURCC('h', 'd', 'r', 'l'));
    /* avih */
    ok = ok && put_cc(f, FOURCC('a', 'v', 'i', 'h')) && put_u32(f, 56);
    ok = ok && put_u32(f, usec_per_frame) && put_u32(f, w->max_frame_size * w->config.fps) /* max bytes/sec */
         && put_u32(f, 0) /* padding */ && put_u32(f, AVIF_HASINDEX) && put_u32(f, frames)
         && put_u32(f, 0) /* initial frames */ && put_u32(f, 1) /* streams */ && put_u32(f, w->max_frame_size)
         && put_u32(f, w->config.width) && put_u32(f, w->config.height)
         && put_u32(f, 0) && put_u32(f, 0) && put_u32(f, 0) && put_u32(f, 0); /* reserved */
    /* LIST strl */
    ok = ok && put_cc(f, FOURCC('L', 'I', 'S', 'T')) && put_u32(f, 4 + 64 + 48) && put_cc(f, FOURCC('s', 't', 'r', 'l'));
    ok = ok && put_cc(f, FOURCC('s', 't', 'r', 'h')) && put_u32(f, 56);
    ok = ok && put_cc(f, FOURCC('v', 'i', 'd', 's')) && put_cc(f, FOURCC('M', 'J', 'P', 'G'))
         && put_u32(f, 0) /* flags */ && put_u16(f, 0) && put_u16(f, 0) /* priority, language */
         && put_u32(f, 0) /* initial frames */ && put_u32(f, 1) /* scale */ && put_u32(f, w->config.fps) /* rate */
         && put_u32(f, 0) /* start */ && put_u32(f, frames) /* length */
         && put_u32(f, w->max_frame_size) /* suggested buffer */ && put_u32(f, 0xFFFFFFFFu) /* quality */
         && put_u32(f, 0) /* sample size */
         && put_u16(f, 0) && put_u16(f, 0) && put_u16(f, w->config.width) && put_u16(f, w->config.height); /* rcFrame */
    /* strf: BITMAPINFOHEADER */
    ok = ok && put_cc(f, FOURCC('s', 't', 'r', 'f')) && put_u32(f, 40);
    ok = ok && put_u32(f, 40) && put_u32(f, w->config.width) && put_u32(f, w->config.height)
         && put_u16(f, 1) && put_u16(f, 24) && put_cc(f, FOURCC('M', 'J', 'P', 'G'))
         && put_u32(f, (uint32_t)w->config.width * w->config.height * 3u) && put_u32(f, 0) && put_u32(f, 0)
         && put_u32(f, 0) && put_u32(f, 0);
    /* LIST movi */
    ok = ok && put_cc(f, FOURCC('L', 'I', 'S', 'T')) && put_u32(f, movi_size) && put_cc(f, FOURCC('m', 'o', 'v', 'i'));
    return ok;
}

avi_writer_handle_t avi_writer_open(FILE *file, const avi_writer_config_t *config)
{
    if (!file || !config || !config->width || !config->height || !config->fps || config->fps > 120) {
        return NULL;
    }
    struct avi_writer *w = calloc(1, sizeof(*w));
    if (!w) {
        return NULL;
    }
    w->file = file;
    w->config = *config;
    w->max_frames = config->max_frames ? config->max_frames : AVI_WRITER_DEFAULT_MAX_FRAMES;
    w->index = calloc((size_t)w->max_frames * 2, sizeof(uint32_t));
    if (!w->index || !write_header(w, 0, 4, 0)) {
        free(w->index);
        free(w);
        return NULL;
    }
    w->movi_bytes = 4; /* the 'movi' tag */
    return w;
}

bool avi_writer_add_frame(struct avi_writer *w, const void *jpeg, size_t size)
{
    if (!w || !jpeg || !size || size > UINT32_MAX - 1 || w->io_failed || w->frame_count >= w->max_frames) {
        return false;
    }
    const uint32_t padded = (uint32_t)((size + 1u) & ~1u);
    FILE *f = w->file;
    bool ok = put_cc(f, FOURCC('0', '0', 'd', 'c')) && put_u32(f, (uint32_t)size)
              && fwrite(jpeg, 1, size, f) == size;
    if (ok && padded != size) {
        ok = fputc(0, f) != EOF;
    }
    if (!ok) {
        w->io_failed = true;
        return false;
    }
    w->index[w->frame_count * 2] = (uint32_t)w->movi_bytes;   /* offset of '00dc' from 'movi' */
    w->index[w->frame_count * 2 + 1] = (uint32_t)size;
    ++w->frame_count;
    w->movi_bytes += 8u + padded;
    if (size > w->max_frame_size) {
        w->max_frame_size = (uint32_t)size;
    }
    return true;
}

uint64_t avi_writer_bytes(struct avi_writer *w)
{
    return w ? MOVI_LIST_OFFSET + 8u + w->movi_bytes + 8u + (uint64_t)w->frame_count * 16u : 0;
}

uint32_t avi_writer_frame_count(struct avi_writer *w)
{
    return w ? w->frame_count : 0;
}

bool avi_writer_finish(avi_writer_handle_t *handle)
{
    if (!handle || !*handle) {
        return false;
    }
    struct avi_writer *w = *handle;
    FILE *f = w->file;
    bool ok = !w->io_failed;
    /* idx1 */
    ok = ok && put_cc(f, FOURCC('i', 'd', 'x', '1')) && put_u32(f, w->frame_count * 16u);
    for (uint32_t i = 0; ok && i < w->frame_count; ++i) {
        ok = put_cc(f, FOURCC('0', '0', 'd', 'c')) && put_u32(f, AVIIF_KEYFRAME)
             && put_u32(f, w->index[i * 2]) && put_u32(f, w->index[i * 2 + 1]);
    }
    const uint64_t riff_total = avi_writer_bytes(w);
    const bool fits = riff_total <= UINT32_MAX;
    ok = ok && fits && fseek(f, 0, SEEK_SET) == 0
         && write_header(w, w->frame_count, (uint32_t)w->movi_bytes, (uint32_t)(riff_total - 8u))
         && fflush(f) == 0;
    free(w->index);
    free(w);
    *handle = NULL;
    return ok;
}
