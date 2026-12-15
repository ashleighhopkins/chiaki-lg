#include "quality.h"
#include <chiaki/videoreceiver.h>
#include <chiaki/audioreceiver.h>
#include <pthread.h>
#include <time.h>

static uint64_t last_frame_us;
static uint16_t last_frame;
static unsigned last_interval;

static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
static Quality state;
static bool automatic;
static _Thread_local bool range_flag;

bool quality_dynamic_range(void)
{
    return range_flag;
}

// Called before chiaki_session_init and after the previous session has joined.
// Only one session runs in this client.
void quality_begin(bool enabled, int height, int requested, double limit)
{
    last_frame_us = last_interval = last_frame = 0;
    automatic = enabled;
    quality_init(&state, height, requested, limit);
}

QualityReading quality_read(void)
{
    pthread_mutex_lock(&mutex);
    QualityReading reading = state.reading;
    pthread_mutex_unlock(&mutex);
    return reading;
}

// The TV links libchiaki statically. Observe its existing receiver entry
// points and replace only the counters in its scheduled congestion report.
// No second sender, timer or reset of libchiaki's own counters is needed.
void __real_chiaki_video_receiver_av_packet(ChiakiVideoReceiver *, ChiakiTakionAVPacket *);
void __real_chiaki_audio_receiver_av_packet(ChiakiAudioReceiver *, ChiakiTakionAVPacket *);
ChiakiErrorCode __real_chiaki_takion_send_congestion(ChiakiTakion *, ChiakiTakionCongestionPacket *);

void __wrap_chiaki_video_receiver_av_packet(ChiakiVideoReceiver *r, ChiakiTakionAVPacket *p)
{
    range_flag = p->dynamic_range_flag;
    pthread_mutex_lock(&mutex);
    quality_video(&state, p->packet_index);
    uint16_t advance = (uint16_t)(p->frame_index - last_frame);
    if (!last_frame_us || (advance && advance < 0x8000)) {
        struct timespec ts;
        if (!clock_gettime(CLOCK_MONOTONIC, &ts)) {
            uint64_t now = (uint64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
            uint64_t delta = now - last_frame_us;
            if (last_frame_us && advance == 1 && delta < 1000000) {
                if (last_interval) {
                    unsigned diff =
                        delta > last_interval ? delta - last_interval : last_interval - delta;
                    // EWMA of consecutive frame arrival intervals. It includes source pacing.
                    state.reading.jitter_us = (state.reading.jitter_us * 15 + diff) / 16;
                    state.reading.intervals++;
                }
                last_interval = (unsigned)delta;
            } else
                last_interval = 0;
            last_frame = p->frame_index;
            last_frame_us = now;
        }
    }
    if (r && p->adaptive_stream_index < r->profiles_count &&
        p->adaptive_stream_index < CHIAKI_VIDEO_PROFILES_MAX &&
        (r->frame_index_cur < 0 || (uint16_t)(p->frame_index - r->frame_index_cur) < 0x8000)) {
        const ChiakiVideoProfile *stream = &r->profiles[p->adaptive_stream_index];
        state.reading.stream_width = stream->width;
        state.reading.stream_height = stream->height;
    }
    pthread_mutex_unlock(&mutex);
    __real_chiaki_video_receiver_av_packet(r, p);
    range_flag = false;
}

void __wrap_chiaki_audio_receiver_av_packet(ChiakiAudioReceiver *r, ChiakiTakionAVPacket *p)
{
    if (automatic && !p->is_haptics && p->audio_lane == 0) {
        pthread_mutex_lock(&mutex);
        quality_audio(&state, p->frame_index, p->units_in_frame_total);
        pthread_mutex_unlock(&mutex);
    }
    __real_chiaki_audio_receiver_av_packet(r, p);
}

ChiakiErrorCode __wrap_chiaki_takion_send_congestion(ChiakiTakion *t, ChiakiTakionCongestionPacket *p)
{
    pthread_mutex_lock(&mutex);
    QualityReport report = quality_report(&state);
    pthread_mutex_unlock(&mutex);
    if (!automatic)
        return __real_chiaki_takion_send_congestion(t, p);
    // The legacy C field 'received' occupies the Mac codec's server_sent slot.
    ChiakiTakionCongestionPacket mac = {.word_0 = 0, .received = report.sent, .lost = report.lost};
    return __real_chiaki_takion_send_congestion(t, &mac);
}

ChiakiFrameProcessorFlushResult __real_chiaki_frame_processor_flush(ChiakiFrameProcessor *, uint8_t **,
                                                                    size_t *);

ChiakiFrameProcessorFlushResult __wrap_chiaki_frame_processor_flush(ChiakiFrameProcessor *processor,
                                                                    uint8_t **frame, size_t *size)
{
    ChiakiFrameProcessorFlushResult result =
        __real_chiaki_frame_processor_flush(processor, frame, size);
    if (result == CHIAKI_FRAME_PROCESSOR_FLUSH_RESULT_FEC_SUCCESS ||
        result == CHIAKI_FRAME_PROCESSOR_FLUSH_RESULT_FEC_FAILED) {
        pthread_mutex_lock(&mutex);
        if (result == CHIAKI_FRAME_PROCESSOR_FLUSH_RESULT_FEC_SUCCESS)
            state.reading.repaired++;
        else
            state.reading.unrecovered++;
        pthread_mutex_unlock(&mutex);
    }
    return result;
}
