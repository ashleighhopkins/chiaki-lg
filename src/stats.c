#include "stats.h"
#include "quality.h"

#include <stdio.h>
#include <string.h>

#include <chiaki/session.h> // for CHIAKI_CODEC_* constants

#ifdef HAVE_NDL_DIRECTMEDIA
#include "NDL_directmedia.h"
#endif

StreamStatsCounters g_stream_stats;

void stats_reset(StreamStatsCounters *c)
{
    if(!c)
        return;
    atomic_store(&c->protocol, 0);
    atomic_store(&c->initial_rtt_us, 0);
    atomic_store_explicit(&c->video_bytes, 0, memory_order_relaxed);
    atomic_store_explicit(&c->video_frames, 0, memory_order_relaxed);
    atomic_store_explicit(&c->video_feed_fail, 0, memory_order_relaxed);

    atomic_store_explicit(&c->audio_bytes, 0, memory_order_relaxed);
    atomic_store_explicit(&c->audio_packets, 0, memory_order_relaxed);

    atomic_store_explicit(&c->video_latency_ms, -1, memory_order_relaxed);

    // Don't force format to 0 if the caller already set it, but it's fine either way.
    // Keep current format as-is.
}

void stats_set_video_format(StreamStatsCounters *c, int w, int h, int fps, int codec)
{
    if(!c)
        return;
    atomic_store_explicit(&c->video_w, w, memory_order_relaxed);
    atomic_store_explicit(&c->video_h, h, memory_order_relaxed);
    atomic_store_explicit(&c->video_fps, fps, memory_order_relaxed);
    atomic_store_explicit(&c->video_codec, codec, memory_order_relaxed);
}

void stats_overlay_init(StatsOverlay *o)
{
    memset(o, 0, sizeof(*o));
    o->enabled = false;
}

void stats_overlay_toggle(StatsOverlay *o)
{
    if(!o)
        return;
    o->enabled = !o->enabled;
    // force immediate refresh
    o->last_sample_ms = 0;
}

static const char *codec_to_str(int codec)
{
    switch(codec)
    {
        case CHIAKI_CODEC_H265: return "HEVC SDR";
        case CHIAKI_CODEC_H265_HDR: return "HEVC HDR10";
        case CHIAKI_CODEC_H264: return "H.264";
        default: return "Unknown";
    }
}

static int query_video_render_buf_frames(void)
{
#ifdef HAVE_NDL_DIRECTMEDIA
    int len = -1;
    int rc = NDL_DirectVideoGetRenderBufferLength(&len);
    if(rc != 0 || len < 0)
        return -1;
    return len;
#else
    return -1;
#endif
}

void stats_overlay_update(StatsOverlay *o, const StreamStatsCounters *c, uint32_t now_ms)
{
    if(!o || !c)
        return;

    const uint32_t sample_period_ms = 500;
    if(o->last_sample_ms != 0 && (uint32_t)(now_ms - o->last_sample_ms) < sample_period_ms)
        return;

    uint64_t vbytes = atomic_load_explicit(&c->video_bytes, memory_order_relaxed);
    uint64_t abytes = atomic_load_explicit(&c->audio_bytes, memory_order_relaxed);
    uint64_t vframes = atomic_load_explicit(&c->video_frames, memory_order_relaxed);
    uint64_t vfail = atomic_load_explicit(&c->video_feed_fail, memory_order_relaxed);

    int vw = atomic_load_explicit(&c->video_w, memory_order_relaxed);
    int vh = atomic_load_explicit(&c->video_h, memory_order_relaxed);
    int vfps_cfg = atomic_load_explicit(&c->video_fps, memory_order_relaxed);
    int vcodec = atomic_load_explicit(&c->video_codec, memory_order_relaxed);
    int vlat_ms_reported = atomic_load_explicit(&c->video_latency_ms, memory_order_relaxed);

    float dt = 0.0f;
    if(o->last_sample_ms != 0)
        dt = (float)((uint32_t)(now_ms - o->last_sample_ms)) / 1000.0f;

    if(dt > 0.0f)
    {
        double dv = (double)(vbytes - o->last_video_bytes);
        double da = (double)(abytes - o->last_audio_bytes);
        double df = (double)(vframes - o->last_video_frames);

        o->mbps_video = (float)((dv * 8.0) / (dt * 1000.0 * 1000.0));
        o->mbps_audio = (float)((da * 8.0) / (dt * 1000.0 * 1000.0));
        o->mbps_total = o->mbps_video + o->mbps_audio;
        o->fps = (float)(df / dt);
    }

    o->feed_fail_total = vfail;

    // Estimated pipeline buffer latency (video render queue). This is only a proxy for
    // "how much video is buffered", not a full end-to-end network latency.
    o->video_buf_frames = o->enabled || o->inspecting ? query_video_render_buf_frames() : -1;
    o->latency_ms = -1;
    if(o->video_buf_frames >= 0)
    {
        float fps_for_lat = (o->fps > 1.0f) ? o->fps : (float)vfps_cfg;
        if(fps_for_lat > 1.0f)
        {
            float buf_frames = (o->video_buf_frames > 0) ? (float)o->video_buf_frames : 0.5f;
            o->latency_ms = (int)((buf_frames * 1000.0f / fps_for_lat) + 0.5f);
        }
    }

    o->last_sample_ms = now_ms;
    o->last_video_bytes = vbytes;
    o->last_audio_bytes = abytes;
    o->last_video_frames = vframes;
    o->last_video_fail = vfail;

    // Build display string (kept compact for TV readability)
    // Note: total bitrate here is based on payload sizes from Chiaki callbacks.
    char latency_line[96];
    if(vlat_ms_reported >= 0)
        snprintf(latency_line, sizeof(latency_line), "Latency: ~%d ms (SS4S avg)\n", vlat_ms_reported);
    else if(o->latency_ms >= 0)
        snprintf(latency_line, sizeof(latency_line), "Latency: ~%d ms (buf %d f)\n", o->latency_ms, o->video_buf_frames);
    else
        snprintf(latency_line, sizeof(latency_line), "Latency: n/a\n");

    char quality[130] = "";
    QualityReading q = quality_read();
    char picture[112];
    if (q.stream_width && q.stream_height)
        snprintf(picture, sizeof(picture), "Received %ux%u  %s", q.stream_width, q.stream_height, codec_to_str(vcodec));
    else
        snprintf(picture, sizeof(picture), "Waiting for video format");
    o->repaired = q.repaired;
    o->unrecovered = q.unrecovered;
    snprintf(o->picture, sizeof(o->picture), "%s   •   Requested %dx%d at %d fps", picture, vw, vh, vfps_cfg);
    unsigned rtt = atomic_load(&c->initial_rtt_us);
    char timing[60] = "Setup RTT unavailable";
    if (rtt && rtt != 1000)
        snprintf(timing, sizeof(timing), "Setup RTT %.1f ms", rtt / 1000.0);
    snprintf(o->transport, sizeof(o->transport), "Takion %u   •   %s   •   %s %d Mbps",
             atomic_load(&c->protocol), timing, o->automatic ? "Auto next" : "Manual",
             (o->automatic ? q.next_kbps : q.requested_kbps) / 1000);
    if (dt > 0) {
        float *line = o->history[o->history_pos];
        line[0] = o->mbps_video;
        line[1] = q.samples ? q.loss_per_mille / 10.0f : -1;
        line[2] = q.intervals ? q.jitter_us / 1000.0f : -1;
        line[3] = vlat_ms_reported;
        o->history_pos = (o->history_pos + 1) % STATS_HISTORY;
        if (o->history_count < STATS_HISTORY) o->history_count++;
    }
    if (o->automatic) {
        char loss[40] = "Measuring video loss";
        if (q.samples) snprintf(loss, sizeof(loss), "Video loss: %u.%u%%",
                                q.loss_per_mille / 10, q.loss_per_mille % 10);
        snprintf(quality, sizeof(quality), "Auto: requested %d Mbps\n%s   Next: %d Mbps\n",
                 q.requested_kbps / 1000, loss, q.next_kbps / 1000);
    }
    snprintf(o->text, sizeof(o->text),
        "%s"
        "Requested %dx%d at %d fps\n%s\n"
        "Bitrate: %.2f Mbps  (V %.2f / A %.2f)\n"
        "FPS: %.1f\n"
        "%s"
        "Video feed errors: %llu\n",
        quality, vw, vh, vfps_cfg, picture,
        o->mbps_total, o->mbps_video, o->mbps_audio,
        o->fps,
        latency_line,
        (unsigned long long)o->feed_fail_total);
}
