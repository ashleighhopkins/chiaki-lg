#pragma once

#include <stdint.h>
#include <ss4s/video.h>

typedef struct {
    SS4S_VideoHDRInfo info;
    bool hdr10;
} HdrSignal;

/* Inspect HEVC Annex B before feeding NDL. State persists between the
 * separate Chiaki profile header and the access units that follow it. */
bool hdr_inspect(HdrSignal *signal, const uint8_t *buf, size_t size, bool range_flag);
