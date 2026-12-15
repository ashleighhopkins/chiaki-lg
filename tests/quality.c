#include "quality.h"
#include <chiaki/audioreceiver.h>
#include <chiaki/videoreceiver.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>

static unsigned videos, audios, reports;
ChiakiFrameProcessorFlushResult __real_chiaki_frame_processor_flush(ChiakiFrameProcessor *p,
                                                                    uint8_t **frame, size_t *n)
{
    (void)p;
    (void)frame;
    return *n ? CHIAKI_FRAME_PROCESSOR_FLUSH_RESULT_FEC_SUCCESS
              : CHIAKI_FRAME_PROCESSOR_FLUSH_RESULT_FEC_FAILED;
}
ChiakiFrameProcessorFlushResult __wrap_chiaki_frame_processor_flush(ChiakiFrameProcessor *, uint8_t **,
                                                                    size_t *);
static ChiakiTakionCongestionPacket last;
void __real_chiaki_video_receiver_av_packet(ChiakiVideoReceiver *r, ChiakiTakionAVPacket *p)
{
    (void)r;
    assert(quality_dynamic_range() == p->dynamic_range_flag);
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
    ChiakiVideoReceiver receiver = {.profiles_count = 2, .frame_index_cur = -1};
    receiver.profiles[0].width = 1920;
    receiver.profiles[0].height = 1080;
    receiver.profiles[1].width = 1280;
    receiver.profiles[1].height = 720;
    ChiakiTakionAVPacket sample = {.is_video = true, .dynamic_range_flag = true};
    quality_begin(false, 2160, 15000, 0.05);
    __wrap_chiaki_video_receiver_av_packet(&receiver, &sample);
    assert(!quality_dynamic_range() && quality_read().stream_height == 1080);
    sample.adaptive_stream_index = 1;
    __wrap_chiaki_video_receiver_av_packet(&receiver, &sample);
    sample.adaptive_stream_index = 8;
    __wrap_chiaki_video_receiver_av_packet(&receiver, &sample);
    assert(quality_read().stream_height == 720 && quality_read().stream_width == 1280);
    puts("PASS negotiated resolution, profile switch and HDR packet scope");
    size_t bytes = 1;
    __wrap_chiaki_frame_processor_flush(NULL, NULL, &bytes);
    bytes = 0;
    __wrap_chiaki_frame_processor_flush(NULL, NULL, &bytes);
    assert(quality_read().repaired == 1 && quality_read().unrecovered == 1);
    videos = 0;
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
