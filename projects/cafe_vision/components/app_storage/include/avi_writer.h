// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Streaming Motion-JPEG AVI writer over stdio; portable, single owner, no RTOS.
 * Every PC player and OpenCV open the result; the station parses it with imageio/cv2. */
typedef struct avi_writer *avi_writer_handle_t;

typedef struct {
    uint16_t width;        /**< Frame width in px, 1..65535. */
    uint16_t height;       /**< Frame height in px, 1..65535. */
    uint8_t fps;           /**< Nominal playback rate, 1..120. */
    uint32_t max_frames;   /**< Index capacity; 0 selects AVI_WRITER_DEFAULT_MAX_FRAMES. */
} avi_writer_config_t;

#define AVI_WRITER_DEFAULT_MAX_FRAMES 1800 /* 60 s at 30 fps */

/** Open file (an already opened, writable, seekable stream owned by the caller) and emit
 * the header. Returns NULL on invalid config, allocation failure or write error. */
avi_writer_handle_t avi_writer_open(FILE *file, const avi_writer_config_t *config);

/** Append one complete JPEG frame. Returns false on I/O failure or a full index;
 * the writer stays usable for finish() either way. */
bool avi_writer_add_frame(avi_writer_handle_t writer, const void *jpeg, size_t size);

/** Bytes written so far including header and pending index; usable for quota checks. */
uint64_t avi_writer_bytes(avi_writer_handle_t writer);

/** Frames accepted so far. */
uint32_t avi_writer_frame_count(avi_writer_handle_t writer);

/** Write the index, patch the sizes, flush and free the writer; the caller closes file.
 * Returns false when the file could not be finalized (frames may still play). */
bool avi_writer_finish(avi_writer_handle_t *writer);

#ifdef __cplusplus
}
#endif
