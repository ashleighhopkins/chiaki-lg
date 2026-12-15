#include "quality.h"
#include <chiaki/videoreceiver.h>
#include <chiaki/audioreceiver.h>
#include <pthread.h>

static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
static Quality state;
static bool automatic;

// Called before chiaki_session_init and after the previous session has joined.
// Only one session runs in this client.
void quality_begin(bool enabled, int height, int requested, double limit)
{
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
    if (automatic) {
        pthread_mutex_lock(&mutex);
        quality_video(&state, p->packet_index);
        pthread_mutex_unlock(&mutex);
    }
    __real_chiaki_video_receiver_av_packet(r, p);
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
    if (!automatic)
        return __real_chiaki_takion_send_congestion(t, p);
    pthread_mutex_lock(&mutex);
    QualityReport report = quality_report(&state);
    pthread_mutex_unlock(&mutex);
    // The legacy C field 'received' occupies the Mac codec's server_sent slot.
    ChiakiTakionCongestionPacket mac = {.word_0 = 0, .received = report.sent, .lost = report.lost};
    return __real_chiaki_takion_send_congestion(t, &mac);
}
