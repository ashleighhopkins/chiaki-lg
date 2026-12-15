#pragma once
#include <stdbool.h>

typedef struct {
    char host[16], name[64], mac[18]; // IPv4, display name, colon-separated MAC
    bool ps5, standby;
} PairingHost;

typedef struct {
    PairingHost console;
    char registered_key_b64[25], rp_key_b64[25];
    int rp_key_type;
} PairingResult;

typedef enum { PAIRING_IDLE, PAIRING_BUSY, PAIRING_FAILED, PAIRING_SUCCESS } PairingState;

// One setup screen owns the service. Call these only from the UI thread.
bool pairing_scan(void);
int pairing_hosts(PairingHost *out, int capacity);
// Stops discovery. For manual IPv4 input leave mac empty. Clear pin after calling.
bool pairing_start(const PairingHost *host, const char *account_b64, const char *pin);
// Consumes terminal states. Wipe out after saving the keys.
PairingState pairing_poll(PairingResult *out);
// Cancels and joins both services. Call before leaving setup.
void pairing_stop(void);
