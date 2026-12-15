// SPDX-License-Identifier: AGPL-3.0-only
#include "quality.h"
#include <stddef.h>

static const int steps[] = {3000, 5000, 7000, 10000, 15000};

int quality_preset(int height)
{
    return height <= 720 ? 10000 : 15000;
}

int quality_start(int height, int last, int64_t saved_at, int64_t now)
{
    int preset = quality_preset(height);
    if (saved_at > 0 && now >= saved_at && now - saved_at < 1800) {
        for (size_t i = 0; i < sizeof(steps) / sizeof(*steps); i++)
            if (steps[i] == last && last <= preset)
                return last;
    }
    return preset;
}

void quality_init(Quality *q, int height, int requested, double limit)
{
    *q = (Quality){
        .limit = limit >= 0 && limit <= 1 ? limit : 0.05,
        .ceiling = quality_preset(height),
        .reading = {.requested_kbps = requested, .next_kbps = requested},
    };
}

// Match chiaki-ng-core's MediaPacketStats. A missing whole frame must count
// even if the decoder never saw a single unit from which to infer its size.
void quality_video(Quality *q, uint16_t index)
{
    q->video_received++;
    uint16_t advance = (uint16_t)(index - q->newest);
    if (!q->have_video || (advance && advance < 0x8000)) {
        q->span += q->have_video ? advance : 1;
        q->newest = index;
        q->have_video = true;
    }
}

void quality_audio(Quality *q, uint16_t frame, uint16_t units)
{
    q->audio_received++;
    q->audio_units = units ? units : 1;
    if ((uint16_t)(frame - q->audio_max) < 0x8000)
        q->audio_max = frame;
}

// The PS5 negotiates bwKbpsSent at stream setup. Track the next request
// separately from the live feedback; changing the number here is not a live
// encoder command. Ignore scene bitrate, which falls even on a perfect link.
static void observe(Quality *q, uint64_t missing)
{
    q->window_received += q->video_received;
    q->window_missing += missing;
    if (++q->ticks < 10)
        return;

    uint64_t sent = q->window_received + q->window_missing;
    missing = q->window_missing;
    q->ticks = 0;
    q->window_received = q->window_missing = 0;
    if (sent < 40) {
        q->bad = q->clean = 0;
        return;
    }
    q->reading.samples++;
    q->reading.loss_per_mille = (unsigned)((1000 * missing + sent / 2) / sent);
    q->bad = q->reading.loss_per_mille >= 20 ? q->bad + 1 : 0;
    q->clean = q->reading.loss_per_mille <= 2 ? q->clean + 1 : 0;
    if (q->bad < 3 && q->clean < 15)
        return;
    for (size_t i = 0; i < sizeof(steps) / sizeof(*steps); i++) {
        if (steps[i] != q->reading.next_kbps)
            continue;
        if (q->bad >= 3 && i)
            q->reading.next_kbps = steps[i - 1];
        if (q->clean >= 15 && steps[i] < q->ceiling)
            q->reading.next_kbps = steps[i + 1];
        break;
    }
    q->bad = q->clean = 0;
}

QualityReport quality_report(Quality *q)
{
    uint64_t audio_span = (uint64_t)(uint16_t)(q->audio_max - q->audio_min) * q->audio_units;
    uint64_t lost = q->span > q->video_received ? q->span - q->video_received : 0;
    observe(q, lost);
    if (audio_span > q->audio_received)
        lost += audio_span - q->audio_received;
    uint64_t sent = q->video_received + q->audio_received + lost;
    q->video_received = q->span = q->audio_received = 0;
    q->audio_min = q->audio_max;
    if (sent && (double)lost / sent > q->limit)
        lost = (uint64_t)(sent * q->limit);
    if (sent > UINT16_MAX) {
        lost = lost * UINT16_MAX / sent;
        sent = UINT16_MAX;
    }
    return (QualityReport){(uint16_t)sent, (uint16_t)lost};
}
