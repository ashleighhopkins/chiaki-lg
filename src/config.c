#include "config.h"
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <json-c/json.h>
#include <sys/stat.h>
#include <chiaki/log.h>

static char *json_get_str(struct json_object *obj, const char *key)
{
    struct json_object *val;
    if (!json_object_object_get_ex(obj, key, &val)) return NULL;
    const char *s = json_object_get_string(val);
    return s ? strdup(s) : NULL;
}

static int json_get_int(struct json_object *obj, const char *key, int def)
{
    struct json_object *val;
    if (!json_object_object_get_ex(obj, key, &val)) return def;
    return json_object_get_int(val);
}

static double json_get_double(struct json_object *obj, const char *key, double def)
{
    struct json_object *val;
    if (!json_object_object_get_ex(obj, key, &val)) return def;
    return json_object_get_double(val);
}

static bool json_get_bool(struct json_object *obj, const char *key, bool def)
{
    struct json_object *val;
    if (!json_object_object_get_ex(obj, key, &val)) return def;
    return json_object_get_boolean(val);
}

static void profile_load(AppProfile *p, struct json_object *obj)
{
    p->name               = json_get_str(obj, "name");
    p->psn_account_id_b64 = json_get_str(obj, "psn_account_id");
    p->registered_key_b64 = json_get_str(obj, "registered_key");
    p->rp_key_b64         = json_get_str(obj, "rp_key");
    p->rp_key_type        = json_get_int(obj, "rp_key_type", 0);

    // PSN cloud wakeup token — treat empty string as not set
    p->psn_refresh_token  = json_get_str(obj, "psn_refresh_token");
    if (p->psn_refresh_token && !p->psn_refresh_token[0]) {
        free(p->psn_refresh_token);
        p->psn_refresh_token = NULL;
    }
}

static int config_write_defaults(const char *path)
{
    char dir[256];
    snprintf(dir, sizeof(dir), "%s", path);
    char *slash = strrchr(dir, '/');
    if (slash) { *slash = '\0'; mkdir(dir, 0755); }

    int fd = open(path, O_CREAT | O_EXCL | O_WRONLY, 0600);
    if (fd < 0) return -1;
    FILE *f = fdopen(fd, "w");
    if (!f) { close(fd); return -1; }
    fprintf(f,
        "{\n"
        "  \"host\": \"\",\n"
        "  \"ps5\": true,\n"
        "  \"video_width\": 1920,\n"
        "  \"video_height\": 1080,\n"
        "  \"video_fps\": 60,\n"
        "  \"video_bitrate\": 15000,\n"
        "  \"video_codec\": \"h265\",\n"
        "  \"audio_volume\": 100,\n"
        "  \"wakeup\": true,\n"
        "  \"ps5_mac\": \"\",\n"
        "  \"wakeup_delay_ms\": 60000,\n"
        "  \"sleep_on_exit\": true,\n"
        "  \"auto_connect\": true,\n"
        "  \"auto_connect_delay_ms\": 5000,\n"
        "  \"hevc_rps_keep\": 4,\n"
        "  \"enable_dualsense\": false,\n"
        "  \"dualsense_haptics\": true,\n"
        "  \"dualsense_mic\": true,\n"
        "  \"log_level\": \"warning\",\n"
        "  \"psn_refresh_token\": \"\"\n"
        "}\n");
    if (fclose(f)) return -1;
    fprintf(stderr, "[CONFIG] Created default config at %s\n", path);
    return 0;
}

int config_load(AppConfig *cfg, const char *path)
{
    memset(cfg, 0, sizeof(*cfg));

    struct stat st;
    bool exists = lstat(path, &st) == 0;
    if (exists && (!S_ISREG(st.st_mode) || chmod(path, 0600) ||
                   stat(path, &st) || (st.st_mode & 0777) != 0600)) return -1;
    if (!exists && errno != ENOENT) return -1;
    struct json_object *root = json_object_from_file(path);
    if (exists && !root) return -1;
    if (!root)
    {
        fprintf(stderr, "[CONFIG] Config not found at %s — creating defaults\n", path);
        if (config_write_defaults(path) != 0) {
            fprintf(stderr, "[CONFIG] Could not create config directory at %s\n", path);
            return -1;
        }
        root = json_object_from_file(path);
        if (!root) {
            fprintf(stderr, "[CONFIG] Still cannot parse %s after creation\n", path);
            return -1;
        }
    }

    cfg->host               = json_get_str(root, "host");

    // Profiles: the top-level keys first, then each entry of "profiles"
    struct json_object *list = NULL;
    size_t extra = 0;
    if (json_object_object_get_ex(root, "profiles", &list) &&
        json_object_is_type(list, json_type_array))
        extra = json_object_array_length(list);
    cfg->profiles = calloc(1 + extra, sizeof(*cfg->profiles));
    if (!cfg->profiles) {
        json_object_put(root);
        return -1;
    }
    profile_load(&cfg->profiles[cfg->profile_count++], root);
    for (size_t i = 0; i < extra; i++) {
        struct json_object *entry = json_object_array_get_idx(list, i);
        if (json_object_is_type(entry, json_type_object))
            profile_load(&cfg->profiles[cfg->profile_count++], entry);
    }
    int selected = json_get_int(root, "last_profile", 0);
    struct json_object *identity;
    if (selected >= 0 && selected < cfg->profile_count &&
        json_object_object_get_ex(root, "last_account", &identity) &&
        (!cfg->profiles[selected].psn_account_id_b64 || !json_object_get_string(identity) ||
         strcmp(cfg->profiles[selected].psn_account_id_b64, json_object_get_string(identity)))) {
        cfg->last_profile_changed = true;
        selected = 0;
    }
    if (selected < 0 || selected >= cfg->profile_count) cfg->last_profile_changed = true;
    config_use_profile(cfg, selected);

    cfg->video_width      = json_get_int(root,  "video_width",      1920);
    cfg->video_height     = json_get_int(root,  "video_height",     1080);
    cfg->video_fps        = json_get_int(root,  "video_fps",        60);
    cfg->video_bitrate    = json_get_int(root,  "video_bitrate",    15000);
    cfg->auto_bitrate     = json_get_bool(root, "auto_bitrate", false);
    cfg->auto_next_kbps   = json_get_int(root, "auto_next_kbps", 0);
    cfg->auto_sample_time = json_object_get_int64(json_object_object_get(root, "auto_sample_time"));
    cfg->vibration = json_get_int(root, "vibration", 100);
    cfg->deadzone = json_get_int(root, "stick_deadzone", 0);
    cfg->brightness = json_get_int(root, "lightbar_brightness", 100);
    cfg->touchpad_click_only = json_get_bool(root, "touchpad_click_only", false);
    cfg->trigger_effects = json_get_bool(root, "trigger_effects", true);
    if (cfg->vibration < 0 || cfg->vibration > 100) cfg->vibration = 100;
    if (cfg->deadzone < 0 || cfg->deadzone > 30) cfg->deadzone = 0;
    if (cfg->brightness < 0 || cfg->brightness > 100) cfg->brightness = 100;
    cfg->audio_volume     = json_get_int(root,  "audio_volume",     100);
    cfg->ps5              = json_get_bool(root, "ps5",              true);
    cfg->hw_decode        = json_get_bool(root, "hw_decode",        false);
    cfg->video_codec      = json_get_str(root,  "video_codec");
    cfg->wakeup           = json_get_bool(root, "wakeup",           true);
    cfg->ps5_mac          = json_get_str(root,  "ps5_mac");
    cfg->wakeup_delay_ms  = json_get_int(root,  "wakeup_delay_ms",  60000);
    cfg->sleep_on_exit    = json_get_bool(root, "sleep_on_exit",    true);
    cfg->auto_connect     = json_get_bool(root, "auto_connect",     true);
    cfg->auto_connect_delay_ms = json_get_int(root, "auto_connect_delay_ms", 5000);
    if (cfg->auto_connect_delay_ms < 0)     cfg->auto_connect_delay_ms = 0;
    if (cfg->auto_connect_delay_ms > 60000) cfg->auto_connect_delay_ms = 60000;
    cfg->enable_dualsense = json_get_bool(root, "enable_dualsense", false);
    cfg->dualsense_haptics = json_get_bool(root, "dualsense_haptics", true);
    cfg->dualsense_mic    = json_get_bool(root, "dualsense_mic",    true);
    cfg->dualsense_mic_unmuted = json_get_bool(root, "dualsense_mic_unmuted", false);
    cfg->takion_version   = json_get_int(root,  "takion_version",   0);
    if (cfg->takion_version != 12 && cfg->takion_version != 15 && cfg->takion_version != 20)
        cfg->takion_version = 0;
    cfg->hevc_rps_keep    = json_get_int(root,  "hevc_rps_keep",    4);
    cfg->packet_loss_max  = json_get_double(root, "packet_loss_max", 0.05);
    if (!(cfg->packet_loss_max >= 0.0 && cfg->packet_loss_max <= 1.0))
        cfg->packet_loss_max = 0.05;
    if (cfg->hevc_rps_keep < 0)  cfg->hevc_rps_keep = 0;
    if (cfg->hevc_rps_keep > 16) cfg->hevc_rps_keep = 16;

    // log_level: string or legacy bool
    {
        struct json_object *lv;
        if (json_object_object_get_ex(root, "log_level", &lv))
        {
            if (json_object_get_type(lv) == json_type_boolean) {
                cfg->log_level = json_object_get_boolean(lv) ? (CHIAKI_LOG_ERROR|CHIAKI_LOG_WARNING) : 0;
            } else {
                const char *s = json_object_get_string(lv);
                if      (!s || !strcmp(s,"off"))     cfg->log_level = 0;
                else if (!strcmp(s,"error"))         cfg->log_level = CHIAKI_LOG_ERROR;
                else if (!strcmp(s,"warning"))       cfg->log_level = CHIAKI_LOG_ERROR|CHIAKI_LOG_WARNING;
                else if (!strcmp(s,"info"))          cfg->log_level = CHIAKI_LOG_ERROR|CHIAKI_LOG_WARNING|CHIAKI_LOG_INFO;
                else if (!strcmp(s,"verbose"))       cfg->log_level = CHIAKI_LOG_ALL & ~CHIAKI_LOG_DEBUG;
                else if (!strcmp(s,"debug"))         cfg->log_level = CHIAKI_LOG_ALL;
                else                                 cfg->log_level = CHIAKI_LOG_ERROR|CHIAKI_LOG_WARNING;
            }
        }
        else if (json_object_object_get_ex(root, "logging", &lv))
            cfg->log_level = json_object_get_boolean(lv) ? (CHIAKI_LOG_ERROR|CHIAKI_LOG_WARNING) : 0;
        else
            cfg->log_level = CHIAKI_LOG_ERROR|CHIAKI_LOG_WARNING;
    }

    cfg->ss4s_module = json_get_str(root, "ss4s_module");
    if (!cfg->ss4s_module || !cfg->ss4s_module[0]) {
        free(cfg->ss4s_module);
        // "auto" triggers runtime webOS version detection in main.c.
        // Users can override by setting ss4s_module explicitly in config.json
        // ("ndl-webos5" or "ndl-webos4").
        cfg->ss4s_module = strdup("auto");
    }

    if (cfg->wakeup && (!cfg->host || !cfg->host[0])) {
        fprintf(stderr, "[CONFIG] Warning: wakeup=true but host not set — wakeup disabled\n");
        cfg->wakeup = false;
    }

    json_object_put(root);

    fprintf(stderr, "[CONFIG] Loaded: ps5=%d %dx%d@%dfps %dkbps "
            "wakeup=%d psn_wakeup=%s profiles=%d sleep_on_exit=%d auto_connect=%d/%dms hevc_rps_keep=%d enable_dualsense=%d dualsense_haptics=%d dualsense_mic=%d log_level=0x%x\n",
            cfg->ps5,
            cfg->video_width, cfg->video_height,
            cfg->video_fps, cfg->video_bitrate,
            cfg->wakeup,
            cfg->psn_refresh_token ? "YES" : "NO", cfg->profile_count,
            cfg->sleep_on_exit, cfg->auto_connect, cfg->auto_connect_delay_ms,
            cfg->hevc_rps_keep, cfg->enable_dualsense, cfg->dualsense_haptics, cfg->dualsense_mic,
            cfg->log_level);
    return 0;
}

void config_use_profile(AppConfig *cfg, int profile)
{
    if (!cfg->profile_count) return;
    if (profile < 0 || profile >= cfg->profile_count) profile = 0;
    const AppProfile *p = &cfg->profiles[profile];
    cfg->profile            = profile;
    cfg->psn_account_id_b64 = p->psn_account_id_b64;
    cfg->registered_key_b64 = p->registered_key_b64;
    cfg->rp_key_b64         = p->rp_key_b64;
    cfg->rp_key_type        = p->rp_key_type;
    cfg->psn_refresh_token  = p->psn_refresh_token;
}

void config_free(AppConfig *cfg)
{
    free(cfg->host);
    for (int i = 0; i < cfg->profile_count; i++) {
        AppProfile *p = &cfg->profiles[i];
        free(p->name);
        free(p->psn_account_id_b64);
        free(p->registered_key_b64);
        free(p->rp_key_b64);
        free(p->psn_refresh_token);
    }
    free(cfg->profiles);
    free(cfg->ps5_mac);
    free(cfg->ss4s_module);
    free(cfg->video_codec);
    memset(cfg, 0, sizeof(*cfg));
}
int config_save(const char *path, struct json_object *root)
{
    char temp[1024];
    if (snprintf(temp, sizeof(temp), "%s.XXXXXX", path) >= (int)sizeof(temp)) return -1;
    int fd = mkstemp(temp);
    if (fd < 0) return -1;
    struct stat st;
    int rc = fchmod(fd, 0600) || fstat(fd, &st) || (st.st_mode & 0777) != 0600 ||
             json_object_to_fd(fd, root, JSON_C_TO_STRING_PRETTY) || fsync(fd);
    if (close(fd) || rc || rename(temp, path)) {
        unlink(temp);
        return -1;
    }
    return 0;
}
