#include "video.h"
#include "stats.h"
#include "hdr.h"
#include "quality.h"
#include "hevc_rps.h"
#include <chiaki/session.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Forward declaration — defined in main.c */
#include "app_log.h"
// Set to true once we've received the first video sample.
extern volatile bool g_have_video_frame;

/* ------------------------------------------------------------------------- */
/* SS4S compatibility layer                                                   */
/* ------------------------------------------------------------------------- */

#ifndef SS4S_OK
#ifdef SS4S_RESULT_OK
#define SS4S_OK SS4S_RESULT_OK
#else
#define SS4S_OK 0
#endif
#endif

/* ------------------------------------------------------------------------- */

struct VideoContext {
    SS4S_Player *player;
    int          codec;         // CHIAKI_CODEC_* negotiated in session init
    bool         use_h265;      // true for H.265 or H.265 HDR sessions
    bool         opened;
    HdrSignal    signal;
    atomic_bool  hdr_failed;
    uint64_t     frame_count;
    unsigned     loss_events;
    HevcRps      rps;           // H.265 RPS trimmer (keep=0 when off)
};

bool video_hdr_supported(void)
{
    SS4S_VideoCapabilities caps = {0};
    return SS4S_GetVideoCapabilities(&caps) && (caps.codecs & SS4S_VIDEO_H265) &&
           caps.hdr && (caps.colorSpace & SS4S_VIDEO_CAP_COLORSPACE_BT2020);
}

bool video_hdr_failed(const VideoContext *ctx)
{
    return ctx && atomic_load(&ctx->hdr_failed);
}

static bool update_hdr(VideoContext *ctx, const uint8_t *data, size_t size)
{
    if (ctx->codec != CHIAKI_CODEC_H265_HDR) return true;
    if (video_hdr_failed(ctx)) return false;
    if (!hdr_inspect(&ctx->signal, data, size, quality_dynamic_range())) return true;

    const SS4S_VideoHDRInfo *info = ctx->signal.hdr10 ? &ctx->signal.info : NULL;
    if (!SS4S_PlayerVideoSetHDRInfo(ctx->player, info)) {
        // NDL marks HDR active even when the underlying call fails.
        // Leave the attempted HDR state set for cleanup after session join.
        app_log_always("[VIDEO] HDR metadata update failed, stopping playback\n");
        atomic_store(&ctx->hdr_failed, true);
        return false;
    }
    if (info)
        app_log_always("[VIDEO] HDR10 accepted, VUI=%d/%d/%d MaxCLL=%d MaxFALL=%d\n",
                info->colorPrimaries, info->transferCharacteristics, info->matrixCoefficients,
                info->maxContentLightLevel, info->maxPicAverageLightLevel);
    else
        app_log_always("[VIDEO] HDR cleared, stream returned to SDR\n");
    return true;
}

/* True if the Annex-B access unit contains an IDR (H.264) or IRAP (H.265) NAL. */
static bool au_is_keyframe(const uint8_t *b, size_t n, bool h265)
{
    for (size_t i = 0; i + 3 < n; i++) {
        if (b[i] != 0 || b[i + 1] != 0 || b[i + 2] != 1) continue;
        uint8_t h = b[i + 3];
        if (h265 ? (((h >> 1) & 0x3f) >= 16 && ((h >> 1) & 0x3f) <= 21) : ((h & 0x1f) == 5))
            return true;
        i += 2;
    }
    return false;
}

VideoContext *video_init(SS4S_Player *player, int width, int height, int fps, int chiaki_codec,
                         int hevc_rps_keep)
{
    VideoContext *ctx = calloc(1, sizeof(*ctx));
    if (!ctx) return NULL;

    atomic_init(&ctx->hdr_failed, false);
    ctx->player = player;
    ctx->codec = chiaki_codec;
    ctx->use_h265 = (chiaki_codec == CHIAKI_CODEC_H265 || chiaki_codec == CHIAKI_CODEC_H265_HDR);
    hevc_rps_init(&ctx->rps, ctx->use_h265 ? hevc_rps_keep : 0);

    // Stats overlay format hint (also updated from callback codec)
    stats_set_video_format(&g_stream_stats, width, height, fps,
                           ctx->use_h265 ? CHIAKI_CODEC_H265 : CHIAKI_CODEC_H264);

    SS4S_VideoInfo info = {
        .codec  = ctx->use_h265 ? SS4S_VIDEO_H265 : SS4S_VIDEO_H264,
        .width  = width,
        .height = height,
        .frameRateNumerator   = fps,
        .frameRateDenominator = 1,
    };

    int rc = SS4S_PlayerVideoOpen(ctx->player, &info);
    if (rc != SS4S_OK) {
        app_log("[VIDEO/SS4S] PlayerVideoOpen FAILED rc=%d  codec=%s %dx%d@%dfps\n",
                rc, ctx->use_h265 ? "H265" : "H264", width, height, fps);
        free(ctx);
        return NULL;
    }

    app_log("[VIDEO/SS4S] PlayerVideoOpen OK  codec=%s %dx%d@%dfps\n",
            ctx->use_h265 ? "H265" : "H264", width, height, fps);

    if (ctx->use_h265)
        app_log("[VIDEO] HEVC RPS trim: keep=%d\n", ctx->rps.keep);
    ctx->opened = true;
    return ctx;
}

void video_fini(VideoContext *ctx)
{
    if (!ctx) return;
    if (ctx->signal.hdr10 && !SS4S_PlayerVideoSetHDRInfo(ctx->player, NULL))
        app_log("[VIDEO] Failed to clear HDR before decoder close\n");
    if (ctx->opened) SS4S_PlayerVideoClose(ctx->player);
    if (ctx->rps.keep)
        app_log("[VIDEO] HEVC RPS trim: rewritten=%llu unchanged=%llu skipped=%llu last=%s\n",
                (unsigned long long)ctx->rps.rewritten, (unsigned long long)ctx->rps.passed,
                (unsigned long long)ctx->rps.failed, ctx->rps.last_reason ? ctx->rps.last_reason : "-");
    hevc_rps_fini(&ctx->rps);
    free(ctx);
}

/* ChiakiVideoSampleCallback: (buf, size, frames_lost, frame_recovered, user).
 * Return false if the frame was not consumed; chiaki-ng then does not use it as a reference. */
bool video_sample_cb(uint8_t *buf, size_t buf_size, int32_t frames_lost, bool frame_recovered, void *user)
{
    VideoContext *ctx = (VideoContext *)user;

    if (!ctx || !ctx->opened)
        return false;

    if ((frames_lost > 0 || frame_recovered) && ctx->loss_events++ < 20)
        app_log("[VIDEO] frames_lost=%d recovered=%d\n", (int)frames_lost, frame_recovered ? 1 : 0);

    if (!update_hdr(ctx, buf, buf_size)) return false;
    const bool is_keyframe = au_is_keyframe(buf, buf_size, ctx->use_h265);

    // Update stats counters (callback thread)
    atomic_fetch_add_explicit(&g_stream_stats.video_bytes, (uint64_t)buf_size, memory_order_relaxed);
    atomic_fetch_add_explicit(&g_stream_stats.video_frames, 1, memory_order_relaxed);
    int codec = ctx->signal.hdr10 ? CHIAKI_CODEC_H265_HDR :
                ctx->use_h265 ? CHIAKI_CODEC_H265 : CHIAKI_CODEC_H264;
    atomic_store_explicit(&g_stream_stats.video_codec, codec, memory_order_relaxed);

    SS4S_VideoFeedFlags flags =
        SS4S_VIDEO_FEED_DATA_FRAME_START |
        SS4S_VIDEO_FEED_DATA_FRAME_END;

    if (is_keyframe) {
        flags |= SS4S_VIDEO_FEED_DATA_KEYFRAME;
        ctx->frame_count = 0;
    }

    ctx->frame_count++;
    if (ctx->frame_count <= 5 || ctx->frame_count % 600 == 0) {
        app_log("[VIDEO/SS4S] frame=%llu  size=%zu  keyframe=%d\n",
                (unsigned long long)ctx->frame_count, buf_size, is_keyframe ? 1 : 0);
    }

    const uint8_t *feed = buf;
    size_t feed_size = buf_size;
    if (ctx->rps.keep) {
        uint64_t failed = ctx->rps.failed;
        hevc_rps_process(&ctx->rps, buf, buf_size, &feed, &feed_size);
        if (ctx->rps.failed != failed && ctx->rps.failed <= 5)
            app_log("[VIDEO] HEVC RPS trim skipped an AU: %s\n", ctx->rps.last_reason);
    }

    int rc = SS4S_PlayerVideoFeed(ctx->player, feed, feed_size, flags);
    if (rc != SS4S_OK) {
        if (ctx->frame_count <= 5)
            app_log("[VIDEO/SS4S] PlayerVideoFeed FAILED rc=%d\n", rc);
        atomic_fetch_add_explicit(&g_stream_stats.video_feed_fail, 1, memory_order_relaxed);
        return false;
    }

    // First successful feed → treat stream as "started" for UI purposes.
    if (!g_have_video_frame) {
        QualityReading q = quality_read();
        app_log_always("[VIDEO] First feed accepted: %ux%u %s\n", q.stream_width, q.stream_height,
                       ctx->signal.hdr10 ? "HDR10" : "SDR");
        g_have_video_frame = true;
    }
    return true;
}
