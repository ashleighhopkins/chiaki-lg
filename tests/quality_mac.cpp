#include "src/core/net/protocol/remote_play/stream/cloud_stream_media.hpp"
extern "C" {
#include "../src/quality.h"
}
#include <cassert>
#include <cstdio>
#include <random>
using namespace libchiaking::net::protocol;
int main()
{
    std::mt19937 rng{4271};
    for (double cap : {0., 0.05, 0.25, 1.}) {
        remote_play::MediaPacketStats mac;
        takion::AvPacketValues packet{};
        Quality tv;
        quality_init(&tv, 1080, 15000, cap);
        uint16_t video = 65000, audio = 0;
        for (int interval = 0; interval < 5000; interval++) {
            for (int i = 0; i < 150; i++) {
                ++video;
                if (rng() % 10 == 0)
                    continue;
                packet.packet_index = video;
                mac.video(packet);
                quality_video(&tv, video);
                if (rng() % 43 == 0) {
                    packet.packet_index = video - 1;
                    mac.video(packet);
                    quality_video(&tv, video - 1);
                }
            }
            for (int i = 0; i < 20; i++) {
                ++audio;
                if (rng() % 9 == 0)
                    continue;
                mac.audio(audio, 2);
                quality_audio(&tv, audio, 2);
            }
            auto from_mac = mac.take(cap);
            auto from_tv = quality_report(&tv);
            assert(from_tv.sent == from_mac.server_sent && from_tv.lost == from_mac.lost);
        }
    }
    puts("PASS 20000 TV congestion reports match Mac core");
}
