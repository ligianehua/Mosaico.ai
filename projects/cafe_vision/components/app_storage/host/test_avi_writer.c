// SPDX-License-Identifier: Apache-2.0
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "avi_writer.h"

int main(int argc, char **argv)
{
    assert(argc == 2);
    FILE *f = fopen(argv[1], "wb+");
    assert(f);
    avi_writer_handle_t w = avi_writer_open(f, &(avi_writer_config_t){ .width = 320, .height = 240, .fps = 10 });
    assert(w);
    assert(avi_writer_open(f, &(avi_writer_config_t){ .width = 0, .height = 1, .fps = 1 }) == NULL);
    unsigned char frame[1001];
    for (int i = 0; i < 12; ++i) {
        memset(frame, 0xD8 + i, sizeof(frame));
        const size_t size = sizeof(frame) - (size_t)(i % 2);  /* odd and even sizes */
        frame[0] = 0xFF; frame[1] = 0xD8;                      /* JPEG SOI */
        frame[size - 2] = 0xFF; frame[size - 1] = 0xD9;        /* EOI */
        assert(avi_writer_add_frame(w, frame, size));
    }
    assert(avi_writer_frame_count(w) == 12);
    const uint64_t predicted = avi_writer_bytes(w);
    assert(avi_writer_finish(&w) && w == NULL);
    fseek(f, 0, SEEK_END);
    assert((uint64_t)ftell(f) == predicted);
    fclose(f);
    puts("avi_writer: 12 frames written, size prediction exact");
    return 0;
}
