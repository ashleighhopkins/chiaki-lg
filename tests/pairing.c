// Offline transport doubles. Link with src/pairing.c and libchiaki's src/base64.c only.
#include "pairing.h"
#include <arpa/inet.h>
#include <assert.h>
#include <chiaki/discoveryservice.h>
#include <chiaki/regist.h>
#include <string.h>

static ChiakiDiscoveryServiceCb report;
static ChiakiRegist *worker;
static bool fail_start;

ChiakiErrorCode chiaki_discovery_service_init(ChiakiDiscoveryService *service,
        ChiakiDiscoveryServiceOptions *opts, ChiakiLog *log)
{
    (void)service;
    assert(log && !log->level_mask && !report);
    assert(((struct sockaddr_in *)opts->send_addr)->sin_addr.s_addr == htonl(INADDR_BROADCAST));
    report = opts->cb;
    return CHIAKI_ERR_SUCCESS;
}

void chiaki_discovery_service_fini(ChiakiDiscoveryService *service)
{
    (void)service;
    assert(report);
    report = NULL;
}

ChiakiErrorCode chiaki_regist_start(ChiakiRegist *r, ChiakiLog *log,
        const ChiakiRegistInfo *info, ChiakiRegistCb cb, void *user)
{
    assert(log && !log->level_mask && !report && !worker);
    assert(!info->broadcast && !info->psn_online_id && !info->holepunch_info);
    assert(!strcmp(info->host, "192.0.2.3") && info->pin == 123456);
    assert(!memcmp(info->psn_account_id, "abcdefgh", 8));
    r->info = *info;
    if (fail_start) return CHIAKI_ERR_UNKNOWN;
    r->cb = cb;
    r->cb_user = user;
    worker = r;
    return CHIAKI_ERR_SUCCESS;
}

static void finish(ChiakiRegistEventType type, ChiakiRegisteredHost *host)
{
    ChiakiRegistEvent event = { .type = type, .registered_host = host };
    worker->cb(&event, worker->cb_user);
    worker->cb = NULL;
}

void chiaki_regist_stop(ChiakiRegist *r)
{
    assert(worker == r);
    if (r->cb) finish(CHIAKI_REGIST_EVENT_TYPE_FINISHED_CANCELED, NULL);
}

void chiaki_regist_fini(ChiakiRegist *r)
{
    assert(worker == r && !r->cb);
    worker = NULL;
}

int main(void)
{
    PairingHost selected;
    PairingResult result = {0};
    const char *account = "YWJjZGVmZ2g=", *pin = "00123456";
    assert(pairing_scan() && pairing_scan());
    ChiakiDiscoveryHost list[] = {
        { .host_addr = "224.0.0.1", .host_id = "0123456789ab" },
        { .host_addr = "192.0.2.3", .host_id = "02030405060A", .host_name = "Test\nTV",
          .device_discovery_protocol_version = CHIAKI_DISCOVERY_PROTOCOL_VERSION_PS5,
          .state = CHIAKI_DISCOVERY_HOST_STATE_STANDBY }
    };
    report(list, 2, NULL);
    assert(pairing_hosts(&selected, 1) == 1 && selected.ps5 && selected.standby);
    assert(!strcmp(selected.name, "Test TV"));
    assert(!pairing_start(&selected, account, "1234567"));
    assert(!pairing_start(&selected, account, "123456789"));
    assert(!pairing_start(&selected, account, "1234567a"));
    assert(!pairing_start(&selected, "YWJjZGVmZ2h=", pin));
    assert(!pairing_start(&selected, "AAAAAAAAAAA=", pin));
    assert(!pairing_start(&selected, "bad", pin));
    assert(!pairing_start(&(PairingHost){.host="255.255.255.255"}, account, pin));
    assert(!pairing_start(&(PairingHost){.host="localhost"}, account, pin));
    assert(report && !worker);
    fail_start = true;
    assert(!pairing_start(&selected, account, pin));
    assert(pairing_poll(&result) == PAIRING_IDLE);
    fail_start = false;
    assert(pairing_start(&selected, account, pin));
    assert(!pairing_start(&selected, account, pin) && !pairing_scan());
    assert(pairing_poll(&result) == PAIRING_BUSY);
    ChiakiRegist *previous = worker;
    pairing_stop();
    pairing_stop();
    assert(!worker && !previous->info.pin && pairing_poll(&result) == PAIRING_IDLE);
    assert(pairing_start(&selected, account, pin));
    finish(CHIAKI_REGIST_EVENT_TYPE_FINISHED_FAILED, NULL);
    assert(pairing_poll(&result) == PAIRING_FAILED);
    ChiakiRegisteredHost host = {
        .target = CHIAKI_TARGET_PS5_1, .server_mac = {2,3,4,5,6,7},
        .rp_key = {1}, .rp_regist_key = "abcd", .rp_key_type = 2
    };
    assert(pairing_start(&selected, account, pin));
    finish(CHIAKI_REGIST_EVENT_TYPE_FINISHED_SUCCESS, &host);
    assert(pairing_poll(&result) == PAIRING_FAILED && !result.rp_key_b64[0]);
    memcpy(host.rp_key, "abcdefghijklmnop", sizeof(host.rp_key));
    host.server_mac[5] = 10;
    assert(pairing_start(&selected, account, pin));
    finish(CHIAKI_REGIST_EVENT_TYPE_FINISHED_SUCCESS, &host);
    assert(pairing_poll(&result) == PAIRING_SUCCESS && result.rp_key_type == 2);
    assert(!strcmp(result.registered_key_b64, "YWJjZAAAAAAAAAAAAAAAAA=="));
    assert(!strcmp(result.rp_key_b64, "YWJjZGVmZ2hpamtsbW5vcA=="));
    assert(!result.console.standby && !strcmp(result.console.mac, "02:03:04:05:06:0a"));
    assert(pairing_poll(&result) == PAIRING_IDLE && !worker);
    selected.ps5 = false;
    selected.mac[0] = 0;
    assert(pairing_start(&selected, account, pin));
    assert(worker->info.target == CHIAKI_TARGET_PS4_10);
    host.target = CHIAKI_TARGET_PS4_10;
    finish(CHIAKI_REGIST_EVENT_TYPE_FINISHED_SUCCESS, &host);
    pairing_stop();
    assert(pairing_poll(&result) == PAIRING_IDLE && !worker);
    return 0;
}
