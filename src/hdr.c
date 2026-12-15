#include "hdr.h"
#include <string.h>

typedef struct {
    const uint8_t *data;
    size_t pos, bits;
    bool error;
} Bits;

static unsigned read_bits(Bits *b, unsigned n)
{
    if (n > 32 || n > b->bits - b->pos) {
        b->error = true;
        return 0;
    }
    unsigned v = 0;
    while (n--) {
        size_t i = b->pos++;
        v = (v << 1) | ((b->data[i / 8] >> (7 - i % 8)) & 1);
    }
    return v;
}

static unsigned ue(Bits *b)
{
    unsigned n = 0;
    while (!b->error && !read_bits(b, 1)) {
        if (++n > 30) {
            b->error = true;
            return 0;
        }
    }
    return (1u << n) - 1 + read_bits(b, n);
}

static void skip_scaling_list(Bits *b)
{
    for (unsigned size = 0; size < 4; size++) {
        for (unsigned i = 0; i < 6; i += size == 3 ? 3 : 1) {
            if (!read_bits(b, 1)) {
                ue(b);
                continue;
            }
            if (size > 1) ue(b);
            for (unsigned j = 0; j < (size ? 64 : 16); j++) ue(b);
        }
    }
}

static bool skip_refs(Bits *b)
{
    unsigned count = ue(b), prev = 0;
    if (count > 64) return false;
    for (unsigned i = 0; i < count; i++) {
        if (i && read_bits(b, 1)) {
            read_bits(b, 1);
            ue(b);
            unsigned num = 0;
            for (unsigned j = 0; j <= prev; j++)
                if (read_bits(b, 1) || read_bits(b, 1)) num++;
            prev = num;
        } else {
            unsigned neg = ue(b), pos = ue(b);
            prev = neg + pos;
            if (prev > 16) return false;
            for (unsigned j = 0; j < prev; j++) {
                ue(b);
                read_bits(b, 1);
            }
        }
        if (prev > 16 || b->error) return false;
    }
    return true;
}

/* H.265 7.3.2.2.1. Walk through the VUI video signal description.
 * Main 10 or an HDR session request alone cannot distinguish SDR from PQ. */
static bool parse_sps(Bits *b, HdrSignal *s, bool range_flag)
{
    read_bits(b, 4);
    unsigned layers = read_bits(b, 3);
    read_bits(b, 1);
    for (unsigned i = 0; i < 3; i++) read_bits(b, 32);
    unsigned sub[7];
    for (unsigned i = 0; i < layers; i++) sub[i] = read_bits(b, 2);
    if (layers) read_bits(b, (8 - layers) * 2);
    for (unsigned i = 0; i < layers; i++) {
        if (sub[i] & 2) {
            read_bits(b, 32);
            read_bits(b, 32);
            read_bits(b, 24);
        }
        if (sub[i] & 1) read_bits(b, 8);
    }
    ue(b);
    if (ue(b) != 1) return false;  // 4:2:0
    ue(b);
    ue(b);
    if (read_bits(b, 1))
        for (unsigned i = 0; i < 4; i++) ue(b);
    unsigned luma = ue(b), chroma = ue(b);
    unsigned poc = 4 + ue(b);
    if (poc > 16) return false;
    for (unsigned i = read_bits(b, 1) ? 0 : layers; i <= layers; i++) {
        ue(b);
        ue(b);
        ue(b);
    }
    for (unsigned i = 0; i < 6; i++) ue(b);
    if (read_bits(b, 1) && read_bits(b, 1)) skip_scaling_list(b);
    read_bits(b, 2);
    if (read_bits(b, 1)) {
        read_bits(b, 8);
        ue(b);
        ue(b);
        read_bits(b, 1);
    }
    if (!skip_refs(b)) return false;
    if (read_bits(b, 1)) {
        unsigned n = ue(b);
        if (n > 32) return false;
        for (unsigned i = 0; i < n; i++) read_bits(b, poc + 1);
    }
    read_bits(b, 2);
    unsigned primaries = 2, transfer = 2, matrix = 2;
    if (read_bits(b, 1)) {
        if (read_bits(b, 1) && read_bits(b, 8) == 255) read_bits(b, 32);
        if (read_bits(b, 1)) read_bits(b, 1);
        if (read_bits(b, 1)) {
            read_bits(b, 3);
            s->info.videoFullRange = read_bits(b, 1);
            if (read_bits(b, 1)) {
                primaries = read_bits(b, 8);
                transfer = read_bits(b, 8);
                matrix = read_bits(b, 8);
            }
        }
    }
    if (b->error) return false;
    // H.273 unspecified (2) may be inferred only with HDR evidence.
    s->hdr10 = luma == 2 && chroma == 2 &&
        (transfer == 16 || (transfer == 2 && range_flag)) &&
        (primaries == 9 || primaries == 2) &&
        (matrix == 9 || matrix == 10 || matrix == 2);
    if (s->hdr10) {
        s->info.colorPrimaries = 9;
        s->info.transferCharacteristics = 16;
        s->info.matrixCoefficients = matrix == 2 ? 9 : matrix;
    }
    return true;
}

static unsigned sei_number(Bits *b)
{
    unsigned v, sum = 0;
    do {
        v = read_bits(b, 8);
        sum += v;
    } while (v == 255);
    return sum;
}

static void parse_sei(Bits *b, SS4S_VideoHDRInfo *info)
{
    while (!b->error && b->bits - b->pos >= 16) {
        unsigned type = sei_number(b), size = sei_number(b);
        if (b->error || size > (b->bits - b->pos) / 8) return;
        if (type == 137 && size == 24) {
            // Mastering display colour volume, G/B/R order and 0.0001 cd/m².
            unsigned p[8];
            bool valid = true;
            for (unsigned i = 0; i < 8; i++) {
                p[i] = read_bits(b, 16);
                if (p[i] > 50000) valid = false;
            }
            unsigned max = read_bits(b, 32), min = read_bits(b, 32);
            if (valid && max <= 100000000 && max > min) {
                info->displayPrimariesX = (SS4S_VideoDisplayPrimaries){p[4], p[0], p[2]};
                info->displayPrimariesY = (SS4S_VideoDisplayPrimaries){p[5], p[1], p[3]};
                info->whitePointX = p[6];
                info->whitePointY = p[7];
                info->maxDisplayMasteringLuminance = max;
                info->minDisplayMasteringLuminance = min;
            }
        } else if (type == 144 && size == 4) {
            info->maxContentLightLevel = read_bits(b, 16);
            info->maxPicAverageLightLevel = read_bits(b, 16);
        } else {
            b->pos += size * 8;
        }
    }
}

static size_t start_code(const uint8_t *p, size_t n, size_t i)
{
    for (; i + 3 <= n; i++)
        if (!p[i] && !p[i+1] && p[i+2] == 1) return i;
    return n;
}

bool hdr_inspect(HdrSignal *s, const uint8_t *buf, size_t n, bool range_flag)
{
    HdrSignal old = *s;
    size_t i = start_code(buf, n, 0);
    while (i + 5 <= n) {
        unsigned type = (buf[i+3] >> 1) & 63;
        if (type < 32) break; // never scan slice payloads
        size_t off = i + 5;
        i = start_code(buf, n, off);
        if (type != 33 && (type != 39 || !s->hdr10)) continue;
        uint8_t rbsp[4096];
        if (i - off > sizeof(rbsp)) continue;
        size_t len = 0;
        for (size_t j = off; j < i; j++) {
            if (j >= off + 2 && !buf[j-2] && !buf[j-1] && buf[j] == 3) continue;
            rbsp[len++] = buf[j];
        }
        Bits b = {.data = rbsp, .bits = len * 8};
        if (type == 33) {
            HdrSignal next = {0};
            if (parse_sps(&b, &next, range_flag)) *s = next;
        } else {
            parse_sei(&b, &s->info);
        }
    }
    return old.hdr10 != s->hdr10 || (s->hdr10 && memcmp(&old.info, &s->info, sizeof(s->info)));
}
