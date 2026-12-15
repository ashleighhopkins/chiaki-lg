#include "pairing.h"

#include <arpa/inet.h>
#include <chiaki/base64.h>
#include <chiaki/discoveryservice.h>
#include <chiaki/regist.h>
#include <ctype.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

// libchiaki treats a NULL logger as stdout. Suppress even diagnostic hexdumps.
static ChiakiLog quiet = { .level_mask = 0 };
static ChiakiDiscoveryService discovery;
static bool scanning;
static ChiakiRegist registration;
static bool registering;

// Worker callbacks publish copies only. Never join a worker holding this lock.
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
enum { MAX_HOSTS = 16 };
static PairingHost hosts[MAX_HOSTS];
static int count;
static PairingState state;
static PairingResult result;

static void wipe(void *p, size_t size)
{
    volatile unsigned char *bytes = p;
    while (size--) *bytes++ = 0;
}

static bool unicast(const char *address)
{
    struct in_addr ip;
    if (!address || inet_pton(AF_INET, address, &ip) != 1) return false;
    unsigned first = ntohl(ip.s_addr) >> 24;
    return first && first != 127 && first < 224;
}

static void discovered(ChiakiDiscoveryHost *list, size_t n, void *user)
{
    (void)user;
    pthread_mutex_lock(&lock);
    count = 0;
    for (size_t i = 0; i < n && count < MAX_HOSTS; ++i) {
        ChiakiDiscoveryHost *h = &list[i];
        const char *id = h->host_id, *version = h->device_discovery_protocol_version;
        if (!unicast(h->host_addr) || !id || strlen(id) != 12 ||
            strspn(id, "0123456789abcdefABCDEF") != 12 || !version) continue;
        bool ps5 = !strcmp(version, CHIAKI_DISCOVERY_PROTOCOL_VERSION_PS5);
        if (!ps5 && strcmp(version, CHIAKI_DISCOVERY_PROTOCOL_VERSION_PS4)) continue;
        PairingHost *p = &hosts[count++];
        p->ps5 = ps5;
        p->standby = h->state == CHIAKI_DISCOVERY_HOST_STATE_STANDBY;
        snprintf(p->host, sizeof(p->host), "%s", h->host_addr);
        snprintf(p->name, sizeof(p->name), "%s",
                 h->host_name && *h->host_name ? h->host_name : (ps5 ? "PS5" : "PS4"));
        for (char *s = p->name; *s; ++s)
            if (iscntrl((unsigned char)*s)) *s = ' ';
        snprintf(p->mac, sizeof(p->mac), "%.2s:%.2s:%.2s:%.2s:%.2s:%.2s",
                 id, id+2, id+4, id+6, id+8, id+10);
    }
    pthread_mutex_unlock(&lock);
}

bool pairing_scan(void)
{
    if (registering) return false;
    if (scanning) return true;
    struct sockaddr_storage addr = {0};
    struct sockaddr_in *ip = (struct sockaddr_in *)&addr;
    ip->sin_family = AF_INET;
    ip->sin_addr.s_addr = htonl(INADDR_BROADCAST);
    ChiakiDiscoveryServiceOptions options = {
        .hosts_max = MAX_HOSTS, .host_drop_pings = 3,
        .ping_initial_ms = 50, .ping_ms = 2000,
        .send_addr = &addr, .send_addr_size = sizeof(*ip), .cb = discovered
    };
    scanning = chiaki_discovery_service_init(&discovery, &options, &quiet) == CHIAKI_ERR_SUCCESS;
    return scanning;
}

int pairing_hosts(PairingHost *out, int capacity)
{
    if (!out || capacity <= 0) return 0;
    pthread_mutex_lock(&lock);
    int n = count < capacity ? count : capacity;
    memcpy(out, hosts, n * sizeof(*out));
    pthread_mutex_unlock(&lock);
    return n;
}

static bool copy_keys(const ChiakiRegisteredHost *h)
{
    if (!h || h->target != registration.info.target ||
        !h->rp_regist_key[0] || !memcmp(h->rp_key, (unsigned char[16]){0}, 16))
        return false;
    const uint8_t *m = h->server_mac;
    char mac[18];
    snprintf(mac, sizeof(mac), "%02x:%02x:%02x:%02x:%02x:%02x",
             m[0], m[1], m[2], m[3], m[4], m[5]);
    if (!strcmp(mac, "00:00:00:00:00:00") ||
        (result.console.mac[0] && strcasecmp(result.console.mac, mac))) return false;
    memcpy(result.console.mac, mac, sizeof(mac));
    result.console.standby = false;
    result.rp_key_type = h->rp_key_type;
    return chiaki_base64_encode((const uint8_t *)h->rp_regist_key, sizeof(h->rp_regist_key),
                                result.registered_key_b64, sizeof(result.registered_key_b64)) == CHIAKI_ERR_SUCCESS &&
           chiaki_base64_encode(h->rp_key, sizeof(h->rp_key),
                                result.rp_key_b64, sizeof(result.rp_key_b64)) == CHIAKI_ERR_SUCCESS;
}

static void registered(ChiakiRegistEvent *event, void *user)
{
    (void)user;
    pthread_mutex_lock(&lock);
    state = event->type == CHIAKI_REGIST_EVENT_TYPE_FINISHED_SUCCESS &&
            copy_keys(event->registered_host) ? PAIRING_SUCCESS : PAIRING_FAILED;
    pthread_mutex_unlock(&lock);
}

bool pairing_start(const PairingHost *host, const char *account, const char *pin)
{
    if (registering || !host || !memchr(host->host, 0, sizeof(host->host)) ||
        !memchr(host->mac, 0, sizeof(host->mac)) || !unicast(host->host) ||
        !pin || strlen(pin) != 8 || strspn(pin, "0123456789") != 8 ||
        !account || strlen(account) != 12 || account[11] != '=' ||
        strspn(account, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/") != 11)
        return false;

    ChiakiRegistInfo info = {
        .target = host->ps5 ? CHIAKI_TARGET_PS5_1 : CHIAKI_TARGET_PS4_10,
        .host = host->host
    };
    size_t size = sizeof(info.psn_account_id);
    char canonical[13];
    if (chiaki_base64_decode(account, 12, info.psn_account_id, &size) != CHIAKI_ERR_SUCCESS ||
        size != sizeof(info.psn_account_id) ||
        chiaki_base64_encode(info.psn_account_id, size, canonical, sizeof(canonical)) != CHIAKI_ERR_SUCCESS ||
        strcmp(account, canonical) || !strcmp(account, "AAAAAAAAAAA="))
        return false;

    pairing_stop();
    result.console = *host;
    state = PAIRING_BUSY;
    for (int i = 0; i < 8; ++i) info.pin = info.pin * 10 + (pin[i] - '0');
    registering = chiaki_regist_start(&registration, &quiet, &info, registered, NULL) == CHIAKI_ERR_SUCCESS;
    wipe(&info, sizeof(info));
    if (!registering) pairing_stop();
    return registering;
}

PairingState pairing_poll(PairingResult *out)
{
    pthread_mutex_lock(&lock);
    PairingState current = state;
    if (current == PAIRING_SUCCESS && out) *out = result;
    pthread_mutex_unlock(&lock);
    if (current == PAIRING_SUCCESS || current == PAIRING_FAILED) pairing_stop();
    return current;
}

void pairing_stop(void)
{
    if (scanning) {
        chiaki_discovery_service_fini(&discovery);
        scanning = false;
        count = 0;
    }
    if (registering) {
        chiaki_regist_stop(&registration);
        chiaki_regist_fini(&registration);
        registering = false;
    }
    wipe(&registration, sizeof(registration));
    wipe(&result, sizeof(result));
    state = PAIRING_IDLE;
}
