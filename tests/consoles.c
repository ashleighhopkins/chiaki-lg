// Synthetic registrations only. Never load the app's actual config path.
#include "consoles.h"
#include "config.h"
#include <assert.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static char path[] = "build-webos/consoles-test.XXXXXX";
static const char *alice = "YWJjZGVmZ2g=", *bob = "YWJjZGVmZ2k=";

static void fixture(const char *json)
{
    json_object *root = json_tokener_parse(json);
    assert(root && !config_save(path, root));
    json_object_put(root);
}

static void selected(int count, int index, const char *id, const char *key)
{
    AppConfig cfg;
    assert(!config_load(&cfg, path));
    assert(cfg.profile_count == count && cfg.profile == index && !cfg.last_profile_changed);
    assert(!strcmp(id, cfg.psn_account_id_b64) && !strcmp(key, cfg.registered_key_b64));
    assert(cfg.video_bitrate == 23456 && cfg.vibration == 55);
    config_free(&cfg);
    struct stat st;
    assert(!stat(path, &st) && (st.st_mode & 0777) == 0600);
}

static void unchanged(json_object *before)
{
    json_object *after = json_object_from_file(path);
    assert(after && json_object_equal(before, after));
    json_object_put(after);
    json_object_put(before);
}

int main(void)
{
    int fd = mkstemp(path);
    assert(fd >= 0);
    close(fd);
    PairingResult a = {
        .console = {.host = "192.0.2.2", .name = "Living room", .mac = "02:03:04:05:06:aa", .ps5 = true},
        .registered_key_b64 = "YWJjZAAAAAAAAAAAAAAAAA==", .rp_key_b64 = "YWJjZGVmZ2hpamtsbW5vcA==",
        .rp_key_type = 2
    };
    PairingResult b = a;
    strcpy(b.console.mac, "02:03:04:05:06:bb");
    strcpy(b.console.name, "192.0.2.2");
    b.console.ps5 = false;
    b.registered_key_b64[0] = 'X';
    char names[4][128];
    fixture("{\"host\":\"\",\"video_bitrate\":23456,\"vibration\":55,\"future\":7,\"psn_refresh_token\":\"\"}");
    json_object *session = json_tokener_parse("{\"psn_account_id\":\"YWJjZGVmZ2g=\","
        "\"psn_refresh_token\":\"fixture-token\",\"psn_session_v1\":\"fixture-sealed\",\"host\":\"ignored\"}");
    assert(consoles_pair(path, &a, alice, "Alice", session));
    assert(consoles_list(path, names, 4) == 0);
    selected(1, 0, alice, a.registered_key_b64);
    json_object *original = json_object_from_file(path);
    assert(!consoles_pair(path, &a, bob, "Bob", session));
    unchanged(original);
    json_object_put(session);
    assert(consoles_pair(path, &a, bob, "Bob", NULL));
    selected(2, 1, bob, a.registered_key_b64);
    original = json_object_from_file(path);
    json_object_object_add(original, "console_duid", json_object_new_string("fixture-duid"));
    json_object_object_add(original, "auto_next_kbps", json_object_new_int(8000));
    assert(!config_save(path, original));
    json_object_put(original);
    // Same address and same account, different hardware.
    assert(consoles_pair(path, &b, alice, NULL, NULL));
    selected(1, 0, alice, b.registered_key_b64);
    assert(consoles_list(path, names, 4) == 1 && strstr(names[0], "Living room"));
    original = json_object_from_file(path);
    assert(!json_object_object_get(original, "psn_session_v1") &&
           !json_object_object_get(original, "psn_refresh_token") &&
           !json_object_object_get(original, "console_duid") &&
           !json_object_object_get(original, "auto_next_kbps") &&
           !json_object_object_get(original, "name") &&
           json_object_get_int(json_object_object_get(original, "future")) == 7);
    assert(!consoles_switch(path, 1) && !consoles_switch(path, -1));
    unchanged(original);
    assert(consoles_switch(path, 0));
    selected(2, 1, bob, a.registered_key_b64);
    assert(consoles_list(path, names, 4) == 1 && !strstr(names[0], "192.") && !strchr(names[0], ':'));
    assert(consoles_switch(path, 0));
    // Re-pair an inactive profile after DHCP changed the address.
    a.registered_key_b64[0] = 'Z';
    strcpy(a.console.host, "192.0.2.55");
    strcpy(a.console.mac, "02:03:04:05:06:AA");
    assert(consoles_pair(path, &a, alice, NULL, NULL));
    selected(2, 0, alice, a.registered_key_b64);
    original = json_object_from_file(path);
    assert(!strcmp(json_object_get_string(json_object_object_get(original, "host")), a.console.host));
    assert(!strcmp(json_object_get_string(json_object_object_get(original, "psn_session_v1")), "fixture-sealed"));
    assert(!strcmp(json_object_get_string(json_object_object_get(original, "name")), "Alice"));
    assert(!strcmp(json_object_get_string(json_object_object_get(original, "console_duid")), "fixture-duid"));
    assert(json_object_get_int(json_object_object_get(original, "auto_next_kbps")) == 8000);
    // An existing basename at NAME_MAX can be opened but config_save's
    // extra ".XXXXXX" cannot be created. The original must survive unchanged.
    char folder[] = "build-webos/consoles-write.XXXXXX";
    assert(mkdtemp(folder));
    long limit = pathconf(folder, _PC_NAME_MAX);
    assert(limit >= 64 && limit < 512);
    char target[640];
    snprintf(target, sizeof(target), "%s/%0*d", folder, (int)limit, 0);
    assert(!link(path, target));
    assert(!consoles_switch(target, 0));
    json_object *intact = json_object_from_file(target);
    assert(intact && json_object_equal(original, intact));
    json_object_put(intact);
    assert(!unlink(target) && !rmdir(folder));
    assert(!consoles_pair(path, &a, "AAAAAAAAAAA=", NULL, NULL));
    a.console.ps5 = false;
    assert(!consoles_pair(path, &a, alice, NULL, NULL));
    unchanged(original);

    fixture("{\"host\":\"192.0.2.2\",\"psn_account_id\":\"YWJjZGVmZ2g=\",\"registered_key\":\"legacy\"}");
    assert(consoles_pair(path, &b, alice, NULL, NULL) && consoles_list(path, names, 4) == 1);
    assert(consoles_switch(path, 0));
    original = json_object_from_file(path);
    assert(!strcmp(json_object_get_string(json_object_object_get(original, "registered_key")), "legacy"));
    json_object_put(original);
    fixture("{\"profiles\":42}");
    original = json_object_from_file(path);
    assert(!consoles_pair(path, &b, alice, NULL, NULL));
    unchanged(original);
    fixture("{\"inactive_consoles\":[{\"unknown\":true}]}");
    original = json_object_from_file(path);
    assert(!consoles_switch(path, 0));
    unchanged(original);
    unlink(path);
    return 0;
}
