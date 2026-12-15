#include "hdr.h"
#include <assert.h>
#include <string.h>

// x265 Main 10 SPS, PPS, content light and mastering display SEI.
static const uint8_t sample[] = {
    0x00, 0x00, 0x00, 0x01, 0x42, 0x01, 0x01, 0x02, 0x20, 0x00, 0x00, 0x03,
    0x00, 0x90, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03, 0x00, 0x1e, 0xa0, 0x10,
    0x20, 0x61, 0x36, 0x59, 0x59, 0xa4, 0x93, 0x2b, 0xc0, 0x5a, 0x84, 0x88,
    0x04, 0x82, 0x00, 0x00, 0x03, 0x00, 0x02, 0x00, 0x00, 0x03, 0x00, 0x32,
    0x10, 0x00, 0x00, 0x00, 0x01, 0x44, 0x01, 0xc1, 0x72, 0xb4, 0x22, 0x40,
    0x00, 0x00, 0x01, 0x4e, 0x01, 0x90, 0x04, 0x03, 0xe8, 0x01, 0x90, 0x80,
    0x00, 0x00, 0x01, 0x4e, 0x01, 0x89, 0x18, 0x33, 0xc2, 0x86, 0xc4, 0x1d,
    0x4c, 0x0b, 0xb8, 0x84, 0xd0, 0x3e, 0x80, 0x3d, 0x13, 0x40, 0x42, 0x00,
    0x98, 0x96, 0x80, 0x00, 0x00, 0x03, 0x00, 0x01, 0x80,
};

int main(void)
{
    HdrSignal s = {0};
    // Profile headers are delivered separately from prefix SEI on Chiaki.
    assert(hdr_inspect(&s, sample, 60, false));
    assert(s.hdr10 && s.info.colorPrimaries == 9 && s.info.transferCharacteristics == 16);
    assert(s.info.matrixCoefficients == 9 && !s.info.maxContentLightLevel);
    assert(hdr_inspect(&s, sample + 60, sizeof(sample) - 60, false));
    assert(s.info.maxContentLightLevel == 1000 && s.info.maxPicAverageLightLevel == 400);
    assert(s.info.displayPrimariesX.g == 13250 && s.info.displayPrimariesX.r == 34000);
    assert(s.info.displayPrimariesY.b == 3000 && s.info.whitePointX == 15635);
    assert(s.info.maxDisplayMasteringLuminance == 10000000 && s.info.minDisplayMasteringLuminance == 1);
    assert(!hdr_inspect(&s, sample, sizeof(sample), true));
    assert(!hdr_inspect(&s, sample, 15, false));
    assert(s.hdr10);

    uint8_t profile[60];
    memcpy(profile, sample, sizeof(profile));
    profile[35] = 0x89; // HLG (18), preserving adjacent bits
    assert(hdr_inspect(&s, profile, sizeof(profile), true));
    assert(!s.hdr10 && !s.info.maxContentLightLevel);
    profile[35] = 0x81; // unspecified transfer
    assert(!hdr_inspect(&s, profile, sizeof(profile), false));
    assert(hdr_inspect(&s, profile, sizeof(profile), true));
    assert(s.hdr10);
    profile[34] = 0x80; // BT.709 primaries
    assert(hdr_inspect(&s, profile, sizeof(profile), true));
    assert(!s.hdr10);

    for (size_t n = 0; n <= sizeof(sample); n++)
        hdr_inspect(&s, sample, n, false);
    return 0;
}
