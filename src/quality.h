#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint16_t sent, lost;
} QualityReport;

typedef struct {
    int requested_kbps, next_kbps;
    unsigned loss_per_mille, samples;
    unsigned stream_width, stream_height;
    unsigned repaired, unrecovered, jitter_us, intervals;
} QualityReading;

typedef struct {
    bool have_video;
    uint16_t newest, audio_min, audio_max, audio_units;
    uint64_t video_received, span, audio_received;
    uint64_t window_received, window_missing;
    unsigned ticks, bad, clean;
    double limit;
    int ceiling;
    QualityReading reading;
} Quality;

int quality_preset(int height);
int quality_start(int height, int last, int64_t saved_at, int64_t now);
void quality_init(Quality *q, int height, int requested, double limit);
void quality_video(Quality *q, uint16_t index);
void quality_audio(Quality *q, uint16_t frame, uint16_t units);
QualityReport quality_report(Quality *q);

void quality_begin(bool enabled, int height, int requested, double limit);
QualityReading quality_read(void);
bool quality_dynamic_range(void);
