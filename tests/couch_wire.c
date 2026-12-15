// Capture the feedback wire image in memory, with no sockets or key material.
#include <sys/socket.h>
#include <assert.h>
extern ssize_t capture_feedback(int, const void *, size_t, int);
#define send capture_feedback
#define chiaki_takion_send_message_data unused_takion_message_data
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include "takion.c"
#pragma clang diagnostic pop

ChiakiErrorCode chiaki_gkcrypt_decrypt(ChiakiGKCrypt *ctx, uint64_t offset,
                                      uint8_t *bytes, size_t len)
{
    assert(!ctx && bytes && len);
    return CHIAKI_ERR_SUCCESS;
}

ChiakiErrorCode chiaki_gkcrypt_gmac(ChiakiGKCrypt *ctx, uint64_t offset,
                                   const uint8_t *bytes, size_t len, uint8_t *mac)
{
    assert(!ctx && bytes && mac && len);
    return CHIAKI_ERR_SUCCESS;
}
