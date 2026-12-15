#include "quality.h"
#include <chiaki/audioreceiver.h>
#include <chiaki/videoreceiver.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>

static unsigned videos, audios, reports;
static ChiakiTakionCongestionPacket last;
void __real_chiaki_video_receiver_av_packet(ChiakiVideoReceiver *r, ChiakiTakionAVPacket *p)
{
    (void)r;
    (void)p;
    videos++;
}
void __real_chiaki_audio_receiver_av_packet(ChiakiAudioReceiver *r, ChiakiTakionAVPacket *p)
{
    (void)r;
    (void)p;
    audios++;
}
ChiakiErrorCode __real_chiaki_takion_send_congestion(ChiakiTakion *t, ChiakiTakionCongestionPacket *p)
{
    (void)t;
    reports++;
    last = *p;
    return CHIAKI_ERR_SUCCESS;
}
void __wrap_chiaki_video_receiver_av_packet(ChiakiVideoReceiver *, ChiakiTakionAVPacket *);
void __wrap_chiaki_audio_receiver_av_packet(ChiakiAudioReceiver *, ChiakiTakionAVPacket *);
ChiakiErrorCode __wrap_chiaki_takion_send_congestion(ChiakiTakion *, ChiakiTakionCongestionPacket *);

static void counters(void)
{
    Quality q;
    quality_init(&q, 1080, 15000, 1);
    uint16_t ids[] = {10, 11, 13, 14};
    for (int i = 0; i < 4; i++)
        quality_video(&q, ids[i]);
    QualityReport r = quality_report(&q);
    assert(r.sent == 5 && r.lost == 1);
    quality_video(&q, 17);
    r = quality_report(&q);
    assert(r.sent == 3 && r.lost == 2);
    r = quality_report(&q);
    assert(!r.sent && !r.lost);
    quality_init(&q, 1080, 15000, 1);
    quality_video(&q, 65534);
    quality_video(&q, 65535);
    quality_video(&q, 1);
    r = quality_report(&q);
    assert(r.sent == 4 && r.lost == 1);
    quality_init(&q, 1080, 15000, 1);
    quality_video(&q, 10);
    quality_video(&q, 12);
    quality_video(&q, 11);
    quality_video(&q, 12);
    r = quality_report(&q);
    assert(r.sent == 4 && !r.lost);
    quality_audio(&q, 10, 3);
    quality_report(&q);
    for (int i = 0; i < 3; i++) {
        quality_audio(&q, 11, 3);
        quality_audio(&q, 13, 3);
    }
    r = quality_report(&q);
    assert(r.sent == 9 && r.lost == 3);
    quality_init(&q, 1080, 15000, 1);
    quality_audio(&q, 0, 4);
    quality_audio(&q, 30000, 4);
    r = quality_report(&q);
    assert(r.sent == 65535 && r.lost > 65520 && r.lost <= r.sent);
    assert(quality_start(720, 0, 0, 0) == 10000 && quality_start(1080, 0, 0, 0) == 15000);
    assert(quality_start(1080, 7000, 100, 110) == 7000 &&
           quality_start(1080, 7000, 100, 1900) == 15000);
    assert(quality_start(720, 15000, 100, 101) == 10000);
    assert(quality_start(1080, 7000, 100, 99) == 15000);
    puts("PASS packet spans, wrap, late arrivals, audio, saturation, preset and history");
}

static uint16_t sequence = 65500;
static void feed(int ticks, int missing)
{
    for (int i = 0; i < ticks; i++) {
        for (int j = 0; j < 100; j++) {
            ChiakiTakionAVPacket packet = {.is_video = true, .packet_index = sequence++};
            if (j >= 10 && j < 10 + missing)
                continue;
            __wrap_chiaki_video_receiver_av_packet(NULL, &packet);
        }
        ChiakiTakionCongestionPacket packet = {.received = 123, .lost = 9};
        __wrap_chiaki_takion_send_congestion(NULL, &packet);
        assert(last.received == 100 && last.lost == (missing > 5 ? 5 : missing));
        assert(packet.received == 123 && packet.lost == 9);
    }
}
int main(void)
{
    counters();
    ChiakiTakionCongestionPacket packet = {.received = 123, .lost = 9};
    ChiakiTakionAVPacket audio = {.is_haptics = true, .frame_index = 99};
    quality_begin(false, 1080, 25000, 0.05);
    __wrap_chiaki_takion_send_congestion(NULL, &packet);
    assert(last.received == 123 && last.lost == 9);
    quality_begin(true, 1080, 15000, 0.05);
    __wrap_chiaki_audio_receiver_av_packet(NULL, &audio);
    audio.is_haptics = false;
    audio.audio_lane = 6;
    __wrap_chiaki_audio_receiver_av_packet(NULL, &audio);
    __wrap_chiaki_takion_send_congestion(NULL, &packet);
    assert(audios == 2 && !last.received && !last.lost);
    quality_begin(true, 1080, 15000, 0.05);
    feed(20, 20);
    feed(10, 0);
    assert(quality_read().next_kbps == 15000);
    feed(30, 20);
    assert(quality_read().next_kbps == 10000);
    assert(quality_read().loss_per_mille == 200 && quality_read().requested_kbps == 15000);
    feed(149, 0);
    assert(quality_read().next_kbps == 10000);
    feed(1, 0);
    assert(quality_read().next_kbps == 15000);
    assert(videos == 20000 && reports == 212);
    feed(180, 4);
    assert(quality_read().next_kbps == 3000);
    feed(600, 0);
    assert(quality_read().next_kbps == 15000);
    quality_begin(true, 720, 7000, 0.05);
    feed(300, 0);
    assert(quality_read().next_kbps == 10000);
    quality_begin(true, 720, 7000, 0.05);
    for (int i = 0; i < 300; i++)
        __wrap_chiaki_takion_send_congestion(NULL, &packet);
    assert(!quality_read().samples && quality_read().next_kbps == 7000);
    puts("PASS manual passthrough, haptics exclusion, 5% reporting cap, burst tolerance, 15 -> 10 -> "
         "15 Mbps, floor and ceiling");
}
