#pragma once
#include <stdbool.h>
#include <stdint.h>

// One PSN user registered with the console.
typedef struct {
    char    *name;
    char    *psn_account_id_b64;
    char    *registered_key_b64;
    char    *rp_key_b64;
    int      rp_key_type;
    char    *psn_refresh_token; // PSN cloud wakeup for this user only (optional)
} AppProfile;

typedef struct {
    char    *host;
    bool internet_once;  // set only by an explicit launcher choice
    char internet_duid[256];
    // Keys of the selected profile; they point into profiles[profile].
    char    *psn_account_id_b64;
    char    *registered_key_b64;
    char    *rp_key_b64;
    int      rp_key_type;
    int      video_width;
    int      video_height;
    int      video_fps;
    int      video_bitrate;
    bool     auto_bitrate;
    int      auto_next_kbps;
    int64_t  auto_sample_time;
    bool     ps5;
    bool     hw_decode;
    char    *video_codec;       // "h265" (default), "h265_hdr" (PS5 HDR/HEVC), or "h264"
    int      vibration, deadzone, brightness;
    bool     trigger_effects, touchpad_click_only;
    int      audio_volume;
    bool     wakeup;
    char    *ps5_mac;
    int      wakeup_delay_ms;
    bool     sleep_on_exit;
    bool     auto_connect;      // connect automatically after a countdown (once per launch)
    int      auto_connect_delay_ms; // countdown length; any input cancels it
    bool     enable_dualsense;  // DualSense mode: PS5 sends haptics, trigger effects, player LEDs
    bool     dualsense_mic_unmuted; // start each session with the mic on (default: muted)
    bool     dualsense_haptics; // with DualSense mode: true haptics over Bluetooth (false: rumble)
    bool     dualsense_mic;     // with DualSense mode: the controller mic over Bluetooth (mic button unmutes)
    int      takion_version;    // Remote Play protocol: 0 = try 20, fall back to 12; 12/15/20 = pin
    int      hevc_rps_keep;     // H.265: max short-term refs kept per slice (0 = off)
    double   packet_loss_max;   // highest packet loss share reported to the console
    char    *ss4s_module;
    int      log_level;         // ChiakiLogLevel bitmask (chiaki/log.h)
    // PSN cloud wakeup — needed when PS5 ignores local UDP wakeup (port 987).
    // Copy from: %APPDATA%\Roaming\Chiaki\Chiaki.conf  →  psn_refresh_token = v3.xxxxx
    char    *psn_refresh_token; // selected profile's long-lived OAuth2 refresh token (optional)
    AppProfile *profiles;       // [0] = the top-level keys, then the "profiles" array
    int      profile_count;
    bool     last_profile_changed;
    int      profile;           // selected profile
} AppConfig;

int  config_load(AppConfig *cfg, const char *path);
void config_free(AppConfig *cfg);
// Select a profile (out of range = the first one) and point the key fields at it.
void config_use_profile(AppConfig *cfg, int profile);

struct json_object;
int config_save(const char *path, struct json_object *root);
