#include "paint.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <signal.h>
#include <stdbool.h>
#include <inttypes.h>
#include <unistd.h>
#include <time.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <sys/select.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <errno.h>

#include <SDL2/SDL.h>
#include <SDL2/SDL_syswm.h>
#include <json-c/json.h>

#include <chiaki/session.h>
#include <chiaki/discovery.h>
#include <chiaki/log.h>
#include <chiaki/base64.h>
#include <curl/curl.h>
// For PSN Remote Play session nonces (data1/data2)
#include <openssl/rand.h>
#include <openssl/evp.h>
// chiaki/remote/holepunch.h no longer needed — PSN wakeup is done
// with direct curl calls to avoid the library's broken SSL paths.

#include <ss4s.h>

#include "config.h"
#include "video.h"
#include "audio.h"
#include "input.h"
#include "mic.h"
#include "ui.h"
#include "stats.h"
#include "quality.h"
#include "stream_menu.h"
#include "internet.h"
#include "players.h"
#include "config_import.h"

#define APP_DIR     "/media/developer/apps/usr/palm/applications/org.homebrew.chiaki"
#define CONFIG_PATH APP_DIR "/config.json"
#define LOG_PATH    "/tmp/chiaki.log"

// ── Global state ──────────────────────────────────────────────────────────────

// g_should_exit: set by SIGTERM — fully exit, no reconnect
// g_session_ended: set by CHIAKI_EVENT_QUIT — session finished, check reason for reconnect
static volatile bool g_should_exit   = false;
static volatile bool g_session_ended = false;
static volatile bool g_connected     = false;  // CHIAKI_EVENT_CONNECTED seen this session
static volatile bool g_pin_requested = false;  // console asked for its login passcode
static volatile bool g_pin_incorrect = false;  // ... after a wrong one
static volatile ChiakiQuitReason g_quit_reason = CHIAKI_QUIT_REASON_NONE;
static char g_quit_reason_str[128];             // copy: the session frees its own at fini
static volatile bool g_ps5_sleeping  = false;  // PS5 initiated Rest Mode

static ChiakiSession  g_session;
static SDL_Window    *g_window   = NULL;
static SDL_Renderer  *g_renderer = NULL;

// Set to true once we receive the first video sample.
// (Written from Chiaki's video callback thread; read from the SDL loop.)
volatile bool g_have_video_frame = false;

// Global log file — accessible via app_log() from audio.c / video.c
FILE *g_log_file   = NULL;
int   g_log_level  = CHIAKI_LOG_ERROR|CHIAKI_LOG_WARNING|CHIAKI_LOG_INFO;  // until config loads

// ── Shared log helpers ────────────────────────────────────────────────────────

static FILE *open_private_log(const char *path)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0)
        return NULL;
    (void)fchmod(fd, 0600);
    FILE *f = fdopen(fd, "w");
    if (!f)
        close(fd);
    return f;
}

// app_log_always: unconditional — bypasses log_level gate entirely.
// Use for wakeup/probe status, session lifecycle, and anything that must
// appear regardless of what level the user configured.
void app_log_always(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    if (g_log_file) {
        va_start(ap, fmt);
        vfprintf(g_log_file, fmt, ap);
        va_end(ap);
        fflush(g_log_file);
    }
}

// app_log: INFO-gated — for high-volume operational chatter.
void app_log(const char *fmt, ...)
{
    if (!(g_log_level & CHIAKI_LOG_INFO)) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    if (g_log_file) {
        va_start(ap, fmt);
        vfprintf(g_log_file, fmt, ap);
        va_end(ap);
        fflush(g_log_file);
    }
}

// ── Logging ───────────────────────────────────────────────────────────────────

// ChiakiLogLevel is a BITMASK: DEBUG=1, VERBOSE=2, INFO=4, WARNING=8, ERROR=16.
static const char *chiaki_level_str(ChiakiLogLevel level)
{
    switch (level) {
    case CHIAKI_LOG_DEBUG:   return "DEBUG";
    case CHIAKI_LOG_VERBOSE: return "VERBOSE";
    case CHIAKI_LOG_INFO:    return "INFO";
    case CHIAKI_LOG_WARNING: return "WARNING";
    case CHIAKI_LOG_ERROR:   return "ERROR";
    default:                 return "LOG";
    }
}

// Control and registration messages can include credentials at any log level.
void __wrap_chiaki_log_hexdump(ChiakiLog *log, ChiakiLogLevel level, const uint8_t *data, size_t size)
{
    (void)log; (void)level; (void)data; (void)size;
}

void __wrap_chiaki_log_hexdump_raw(ChiakiLog *log, ChiakiLogLevel level, const uint8_t *data, size_t size)
{
    __wrap_chiaki_log_hexdump(log, level, data, size);
}

static void log_cb(ChiakiLogLevel level, const char *msg, void *user)
{
    if (!msg || strstr(msg, "Session Id") || strstr(msg, "session Id") || strstr(msg, "LaunchSpec") || strstr(msg, "handshakeKey") || strstr(msg, "Authorization") || strstr(msg, "Cookie") ||
        strstr(msg, "token") || strstr(msg, "account_id") ||
        strstr(msg, "host-id") || strstr(msg, "user-credential"))
        return;
    for (const char *p = msg; *p; p++) {
        unsigned a, b, c, d;
        if (*p >= '0' && *p <= '9' && sscanf(p, "%u.%u.%u.%u", &a, &b, &c, &d) == 4)
            return;
    }
    const char *lvl = chiaki_level_str(level);
    fprintf(stderr, "[CHIAKI][%s] %s\n", lvl, msg);
    if (g_log_file) {
        fprintf(g_log_file, "[CHIAKI][%s] %s\n", lvl, msg);
        fflush(g_log_file);
    }
}

// ── Session callbacks ─────────────────────────────────────────────────────────

// Set while input is initialised; the session callback runs on a chiaki thread.
static InputContext *g_input_ctx;
static MicContext *g_mic;            // DualSense Bluetooth mic, NULL when off
static void haptics_frame_cb(uint8_t *buf, size_t buf_size, void *user)
{
    input_haptics_frame((InputContext *)user, buf, buf_size);
}

static unsigned g_ds_events_logged;   // one log line per DualSense event type

static void session_event_cb(ChiakiEvent *event, void *user)
{
    switch (event->type)
    {
    case CHIAKI_EVENT_CONNECTED:
        app_log_always("[APP] Connected to PS5, Remote Play protocol (Takion) version %u\n",
                       chiaki_session_get_takion_version(&g_session));
        atomic_store(&g_stream_stats.protocol, chiaki_session_get_takion_version(&g_session));
        atomic_store(&g_stream_stats.initial_rtt_us, (unsigned)g_session.rtt_us);
        g_connected = true;
        mic_session_connected(g_mic);
        break;
    case CHIAKI_EVENT_LOGIN_PIN_REQUEST:
        // The console wants its user's login passcode. This runs on the session
        // thread with the session locked, so only record it; the event loop acts.
        app_log_always("[APP] Console requested its login passcode%s\n",
                       event->login_pin_request.pin_incorrect ? " again (incorrect)" : "");
        g_pin_incorrect = event->login_pin_request.pin_incorrect;
        g_pin_requested = true;
        break;
    case CHIAKI_EVENT_COUCH:
        app_log_always("[PLAYERS] Console message %u for player %u, status %u\n",
                       (unsigned)event->couch.type, (unsigned)event->couch.pad + 1, (unsigned)event->couch.result);
        if (user) couch_event(user, event);
        break;
    case CHIAKI_EVENT_RUMBLE:
        input_seat_rumble(g_input_ctx, event->pad, event->rumble.left, event->rumble.right);
        break;
    case CHIAKI_EVENT_LED_COLOR:
        if (!(g_ds_events_logged & 1)) { g_ds_events_logged |= 1;
            app_log("[APP] First LED colour event: %u,%u,%u\n",
                    event->led_state[0], event->led_state[1], event->led_state[2]); }
        input_seat_lightbar(g_input_ctx, event->pad, event->led_state[0], event->led_state[1], event->led_state[2]);
        break;
    case CHIAKI_EVENT_PLAYER_INDEX:
        if (!(g_ds_events_logged & 2)) { g_ds_events_logged |= 2;
            app_log("[APP] First player index event: %u\n", event->player_index); }
        input_seat_player_index(g_input_ctx, event->pad, event->player_index);
        break;
    case CHIAKI_EVENT_TRIGGER_EFFECTS:
        if (!(g_ds_events_logged & 4)) { g_ds_events_logged |= 4;
            app_log("[APP] First trigger effect event: left type 0x%02x, right type 0x%02x\n",
                    event->trigger_effects.type_left, event->trigger_effects.type_right); }
        input_seat_triggers(g_input_ctx, event->pad, event->trigger_effects.type_left, event->trigger_effects.left,
                           event->trigger_effects.type_right, event->trigger_effects.right);
        break;
    case CHIAKI_EVENT_MOTION_RESET:
        app_log("[APP] Motion reset requested by PS5\n");
        input_motion_reset(g_input_ctx);
        break;
    case CHIAKI_EVENT_QUIT:
        // Log the reason so we can diagnose what triggered the disconnect.
        app_log_always("[APP] Session quit: reason=%d (%s)\n", event->quit.reason, chiaki_quit_reason_string(event->quit.reason));
        g_quit_reason  = event->quit.reason;
        snprintf(g_quit_reason_str, sizeof(g_quit_reason_str), "%s",
                 event->quit.reason_str ? event->quit.reason_str : "");
        // Detect PS5 Rest Mode via reason_str (no dedicated enum in this chiaki-ng version).
        // When the PS5 enters Rest Mode mid-stream it sends "Server shutting down".
        // We do not reconnect then.
        if (event->quit.reason_str &&
            (strstr(event->quit.reason_str, "sleep") ||
             strstr(event->quit.reason_str, "standby") ||
             strstr(event->quit.reason_str, "shutting down")))
        {
            app_log("[APP] PS5 entered Rest Mode (%s)\n", event->quit.reason_str);
            g_ps5_sleeping = true;
        }
        g_session_ended = true;
        break;
    default:
        break;
    }
}

// ── Signal handler ────────────────────────────────────────────────────────────
// SIGTERM is sent by webOS when the user force-closes the app.
// Treat it as a deliberate exit — no reconnect.
static void sig_handler(int sig)
{
    app_log_always("[APP] Signal %d received — exiting\n", sig);
    g_should_exit   = true;
    g_session_ended = true;
}

// ── Wakeup ────────────────────────────────────────────────────────────────────

static void do_wakeup(AppConfig *cfg, ChiakiLog *log)
{
    // The wakeup credential is the registration key: up to 8 hex digits as
    // ASCII, NUL-padded to 16 bytes (as chiaki-ng's DiscoveryManager reads it).
    char regist_key[CHIAKI_SESSION_AUTH_SIZE + 1] = {0};
    size_t decoded_len = CHIAKI_SESSION_AUTH_SIZE;
    char *end = NULL;
    uint64_t credential = 0;
    if (chiaki_base64_decode(cfg->registered_key_b64,
                             strlen(cfg->registered_key_b64),
                             (uint8_t *)regist_key, &decoded_len) == CHIAKI_ERR_SUCCESS
        && strlen(regist_key) >= 1 && strlen(regist_key) <= 8)
        credential = strtoull(regist_key, &end, 16);
    if (!end || *end)
    {
        app_log_always("[WAKEUP] registered_key is not usable for wakeup — check config\n");
        return;
    }

    // Send unicast to the PS5's IP address.
    ChiakiErrorCode err = chiaki_discovery_wakeup(log, NULL, cfg->host,
                                                  credential, cfg->ps5);
    if (err != CHIAKI_ERR_SUCCESS)
        app_log_always("[WAKEUP] Unicast failed: %s\n", chiaki_error_string(err));

    // Also send to the subnet broadcast address (x.x.x.255).
    // Some PS5 firmware/router combinations drop unicast UDP 987 in rest mode.
    char broadcast[32];
    strncpy(broadcast, cfg->host, sizeof(broadcast) - 1);
    broadcast[sizeof(broadcast) - 1] = '\0';
    char *last_dot = strrchr(broadcast, '.');
    if (last_dot)
    {
        strcpy(last_dot + 1, "255");
        err = chiaki_discovery_wakeup(log, NULL, broadcast, credential, cfg->ps5);
        if (err != CHIAKI_ERR_SUCCESS)
            app_log_always("[WAKEUP] Broadcast failed: %s\n", chiaki_error_string(err));
    }
}


// ── SSL / CA certificate setup ───────────────────────────────────────────────
static void setup_ssl_ca_bundle(void)
{
    static const char *ca_paths[] = {
        "/etc/ssl/certs/ca-certificates.crt",
        "/etc/pki/tls/certs/ca-bundle.crt",
        "/etc/ssl/cert.pem",
        "/usr/share/ca-certificates/ca-certificates.crt",
        "/media/developer/apps/usr/palm/applications/org.homebrew.chiaki/cacert.pem",
        NULL
    };
    const char *existing = getenv("CURL_CA_BUNDLE");
    if (existing && existing[0] && access(existing, R_OK) == 0) {
        app_log_always("[SSL] Using CURL_CA_BUNDLE=%s (preset)\n", existing);
        return;
    }
    for (int i = 0; ca_paths[i]; i++) {
        if (access(ca_paths[i], R_OK) == 0) {
            setenv("CURL_CA_BUNDLE", ca_paths[i], 1);
            setenv("SSL_CERT_FILE",  ca_paths[i], 1);
            app_log_always("[SSL] Found CA bundle: %s\n", ca_paths[i]);
            return;
        }
    }
    app_log_always("[SSL] WARNING: No CA bundle found\n");
}

// ── PSN cloud wakeup (direct HTTP — no chiaki holepunch library) ─────────────
// The chiaki-ng holepunch library creates its own internal curl handles with
// SSL verification pointed at build-time CA paths that don't exist on webOS.
// We can't fix the library's handles, so we implement the PSN wakeup API
// calls ourselves using curl handles we control.
//
// PSN OAuth credentials — public, baked into all chiaki-ng releases.
#define PSN_CLIENT_ID     "ba495a24-818c-472b-b12d-ff231c1b5745"
#define PSN_CLIENT_SECRET "mvaiZkRsAsI1IBkY"
#define PSN_TOKEN_URL     "https://ca.account.sony.com/api/authz/v3/oauth/token"
#define PSN_SCOPE \
    "psn:clientapp " \
    "referenceDataService:countryConfig.read " \
    "pushNotification:webSocket.desktop.connect " \
    "sessionManager:remotePlaySession.system.update"

// PSN API endpoints
#define PSN_DEVICES_URL \
    "https://web.np.playstation.com/api/cloudAssistedNavigation/v2/users/me/clients" \
    "?platform=PS5&includeFields=device&limit=10&offset=0"
#define PSN_SESSION_URL \
    "https://web.np.playstation.com/api/sessionManager/v1/remotePlaySessions"
#define PSN_COMMAND_URL \
    "https://web.np.playstation.com/api/cloudAssistedNavigation/v2/users/me/commands"


typedef struct { char *buf; size_t len; } CurlBuf;

// Generate a 16-byte random nonce and base64-encode it into out (NUL-terminated).
// Output length will be 24 chars + NUL.
static bool psn_make_b64_nonce(char out[32])
{
    unsigned char raw[16];
    if (RAND_bytes(raw, (int)sizeof(raw)) != 1)
        return false;
    int n = EVP_EncodeBlock((unsigned char *)out, raw, (int)sizeof(raw));
    if (n <= 0 || n >= 31)
        return false;
    out[n] = '\0';
    return true;
}

static size_t curl_write_cb(void *ptr, size_t size, size_t nmemb, void *userdata)
{
    CurlBuf *b = (CurlBuf *)userdata;
    size_t total = size * nmemb;
    char *tmp = realloc(b->buf, b->len + total + 1);
    if (!tmp) return 0;
    b->buf = tmp;
    memcpy(b->buf + b->len, ptr, total);
    b->len += total;
    b->buf[b->len] = '\0';
    return total;
}

// Helper: set common curl options for PSN HTTPS calls
static void psn_curl_common(CURL *curl, CurlBuf *resp)
{
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curl_write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA,     resp);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT,       15L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
    if (getenv("CURL_CA_BUNDLE"))
        curl_easy_setopt(curl, CURLOPT_CAINFO, getenv("CURL_CA_BUNDLE"));
}

// ── Token refresh ────────────────────────────────────────────────────────────
static char *psn_refresh_access_token(const char *refresh_token)
{
    CURL *curl = curl_easy_init();
    if (!curl) { app_log_always("[PSN] curl_easy_init failed\n"); return NULL; }

    char *enc_token = curl_easy_escape(curl, refresh_token, 0);
    char *enc_scope = curl_easy_escape(curl, PSN_SCOPE, 0);
    char *body = NULL;
    if (enc_token && enc_scope)
        SDL_asprintf(&body, "grant_type=refresh_token&refresh_token=%s&scope=%s", enc_token, enc_scope);
    if (enc_token) OPENSSL_cleanse(enc_token, strlen(enc_token));
    curl_free(enc_token);
    curl_free(enc_scope);
    if (!body) { curl_easy_cleanup(curl); return NULL; }

    CurlBuf resp = {0};
    struct curl_slist *hdrs = curl_slist_append(NULL,
        "Content-Type: application/x-www-form-urlencoded");
    curl_easy_setopt(curl, CURLOPT_URL,       PSN_TOKEN_URL);
    curl_easy_setopt(curl, CURLOPT_POST,      1L);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body);
    curl_easy_setopt(curl, CURLOPT_USERNAME,  PSN_CLIENT_ID);
    curl_easy_setopt(curl, CURLOPT_PASSWORD,  PSN_CLIENT_SECRET);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, hdrs);
    psn_curl_common(curl, &resp);

    CURLcode rc = curl_easy_perform(curl);
    OPENSSL_cleanse(body, strlen(body));
    SDL_free(body);
    long http_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);
    curl_slist_free_all(hdrs);
    curl_easy_cleanup(curl);

    if (rc != CURLE_OK) {
        app_log_always("[PSN] Token refresh curl error: %s\n", curl_easy_strerror(rc));
        if (resp.buf) OPENSSL_cleanse(resp.buf, resp.len);
        free(resp.buf);
        return NULL;
    }
    app_log_always("[PSN] Token endpoint HTTP %ld (%zu bytes)\n", http_code, resp.len);
    if (http_code != 200) {
        app_log_always("[PSN] Token refresh failed\n");
        if (resp.buf) OPENSSL_cleanse(resp.buf, resp.len);
        free(resp.buf);
        return NULL;
    }

    char *access_token = NULL;
    if (resp.buf) {
        struct json_object *root = json_tokener_parse(resp.buf);
        if (root) {
            struct json_object *tok;
            if (json_object_object_get_ex(root, "access_token", &tok) && json_object_is_type(tok, json_type_string))
                access_token = strdup(json_object_get_string(tok));
            json_object_put(root);
        }
        if (resp.buf) OPENSSL_cleanse(resp.buf, resp.len);
        free(resp.buf);
    }
    if (!access_token)
        app_log_always("[PSN] Could not parse access_token\n");
    return access_token;
}

// ── List PSN devices ─────────────────────────────────────────────────────────
// Returns the duid of the first PS5 with Remote Play enabled, or NULL.
static char *psn_list_devices(const char *access_token)
{
    CURL *curl = curl_easy_init();
    if (!curl) return NULL;

    char auth_hdr[512];
    snprintf(auth_hdr, sizeof(auth_hdr), "Authorization: Bearer %s", access_token);
    struct curl_slist *hdrs = NULL;
    hdrs = curl_slist_append(hdrs, auth_hdr);

    CurlBuf resp = {0};
    curl_easy_setopt(curl, CURLOPT_URL, PSN_DEVICES_URL);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, hdrs);
    psn_curl_common(curl, &resp);

    CURLcode rc = curl_easy_perform(curl);
    long http_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);
    curl_slist_free_all(hdrs);
    curl_easy_cleanup(curl);

    if (rc != CURLE_OK) {
        app_log_always("[PSN] list_devices curl error: %s\n", curl_easy_strerror(rc));
        free(resp.buf);
        return NULL;
    }
    app_log_always("[PSN] list_devices HTTP %ld (%zu bytes)\n", http_code, resp.len);

    if (http_code != 200 || !resp.buf) {
        free(resp.buf);
        return NULL;
    }

    // Parse device list — structure from API:
    // {"clients":[{"device":{"name":"PS5-616","enabledFeatures":["remotePlay"],...},"duid":"...","platform":"PS5"}]}
    char *duid = NULL;
    struct json_object *root = json_tokener_parse(resp.buf);
    if (root) {
        struct json_object *clients;
        if (json_object_object_get_ex(root, "clients", &clients)) {
            int n = json_object_array_length(clients);
            app_log_always("[PSN] Found %d device(s)\n", n);
            for (int i = 0; i < n; i++) {
                struct json_object *client = json_object_array_get_idx(clients, i);
                struct json_object *device_obj, *duid_obj;

                // Name is nested: client.device.name
                bool rp_enabled = false;
                if (json_object_object_get_ex(client, "device", &device_obj)) {
                    // Check enabledFeatures array for "remotePlay"
                    struct json_object *features;
                    if (json_object_object_get_ex(device_obj, "enabledFeatures", &features)) {
                        int nf = json_object_array_length(features);
                        for (int j = 0; j < nf; j++) {
                            const char *feat = json_object_get_string(
                                json_object_array_get_idx(features, j));
                            if (feat && strcmp(feat, "remotePlay") == 0) {
                                rp_enabled = true;
                                break;
                            }
                        }
                    }
                }


                if (rp_enabled && !duid) {
                    if (json_object_object_get_ex(client, "duid", &duid_obj))
                        duid = strdup(json_object_get_string(duid_obj));
                }
            }
        }
        json_object_put(root);
    }
    free(resp.buf);

    if (duid)
        app_log_always("[PSN] Selected a device\n");
    else
        app_log_always("[PSN] No suitable device found\n");
    return duid;
}

// ── Send wakeup via PSN session manager ──────────────────────────────────────
// ── Decode base64 PSN account ID to numeric string ───────────────────────────
// PSN stores account IDs as 8-byte big-endian values, base64-encoded.
// The API wants the decimal string representation.
static bool psn_decode_account_id(const char *b64, char *out, size_t out_sz)
{
    // base64 decode (simple inline — input is always 12 chars for 8 bytes)
    static const char t[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    uint8_t buf[8];
    size_t b64_len = strlen(b64);
    size_t pad = 0;
    if (b64_len > 0 && b64[b64_len-1] == '=') pad++;
    if (b64_len > 1 && b64[b64_len-2] == '=') pad++;

    size_t out_len = 0;
    uint32_t accum = 0;
    int bits = 0;
    for (size_t i = 0; i < b64_len && b64[i] != '='; i++) {
        const char *p = strchr(t, b64[i]);
        if (!p) continue;
        accum = (accum << 6) | (uint32_t)(p - t);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (out_len < sizeof(buf))
                buf[out_len++] = (uint8_t)(accum >> bits);
            accum &= (1u << bits) - 1;
        }
    }
    if (out_len != 8) {
        app_log_always("[PSN] account_id base64 decode: expected 8 bytes, got %zu\n", out_len);
        return false;
    }

    // Little-endian uint64 (PSN stores account ID as LE bytes in base64)
    uint64_t id = 0;
    for (int i = 7; i >= 0; i--)
        id = (id << 8) | buf[i];

    snprintf(out, out_sz, "%" PRIu64, id);
    return true;
}

// ── Generate a client device UID ─────────────────────────────────────────────
// chiaki-ng client DUIDs are 48 hex chars starting with "0000000700410080".
// We generate a deterministic one from a seed so it's stable across runs.
static void psn_make_client_duid(char *out, size_t out_sz)
{
    // Simple hash of our app identity for the random portion
    const char *seed = "org.homebrew.chiaki-webos-client-001";
    uint8_t hash[16] = {0};
    for (size_t i = 0; seed[i]; i++)
        hash[i % 16] ^= (uint8_t)seed[i];
    // Standard prefix (0000000700410080) + 32 hex chars from hash
    snprintf(out, out_sz,
        "0000000700410080"
        "%02x%02x%02x%02x%02x%02x%02x%02x"
        "%02x%02x%02x%02x%02x%02x%02x%02x",
        hash[0], hash[1], hash[2], hash[3], hash[4], hash[5],
        hash[6], hash[7], hash[8], hash[9], hash[10], hash[11],
        hash[12], hash[13], hash[14], hash[15]);
}

// ── Step 1: Create a Remote Play session on PSN ──────────────────────────────
// Returns the sessionId on success, or NULL on failure.
// Creating the session triggers a PSN notification to the PS5.
static char *psn_create_session(const char *access_token, const char *account_id,
                                const char *client_duid, char **out_member_device_uid)
{
    CURL *curl = curl_easy_init();
    if (!curl) return NULL;

    if (out_member_device_uid)
        *out_member_device_uid = NULL;

    char auth_hdr[512];
    snprintf(auth_hdr, sizeof(auth_hdr), "Authorization: Bearer %s", access_token);
    struct curl_slist *hdrs = NULL;
    hdrs = curl_slist_append(hdrs, auth_hdr);
    hdrs = curl_slist_append(hdrs, "Content-Type: application/json");

    // Match the exact body format from chiaki-ng logs:
    // {"remotePlaySessions":[{"members":[{"accountId":"me","deviceUniqueId":"me","platform":"me","pushContexts":[{"pushContextId":"<uuid>"}]}]}]}
    // Note: accountId/deviceUniqueId/platform are all "me" — server resolves from bearer token.
    // pushContexts is REQUIRED — we generate a random UUID since we don't have a WebSocket.
    // The session creation itself triggers PSN to send an SQS wakeup to the PS5.
    char push_uuid[64];
    snprintf(push_uuid, sizeof(push_uuid),
        "%08x-%04x-%04x-%04x-%08x%04x",
        (unsigned)time(NULL), (unsigned)(rand() & 0xFFFF),
        0x4000 | (rand() & 0x0FFF),
        0x8000 | (rand() & 0x3FFF),
        (unsigned)rand(), (unsigned)(rand() & 0xFFFF));

    char body[2048];
    snprintf(body, sizeof(body),
        "{\"remotePlaySessions\":[{\"members\":[{"
            "\"accountId\":\"me\","
            "\"deviceUniqueId\":\"me\","
            "\"platform\":\"me\","
            "\"pushContexts\":[{\"pushContextId\":\"%s\"}]"
        "}]}]}",
        push_uuid);

    CurlBuf resp = {0};
    curl_easy_setopt(curl, CURLOPT_URL, PSN_SESSION_URL);
    curl_easy_setopt(curl, CURLOPT_POST, 1L);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, hdrs);
    psn_curl_common(curl, &resp);

    CURLcode rc = curl_easy_perform(curl);
    long http_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);
    curl_slist_free_all(hdrs);
    curl_easy_cleanup(curl);

    if (rc != CURLE_OK) {
        app_log_always("[PSN] Session create curl error: %s\n", curl_easy_strerror(rc));
        free(resp.buf);
        return NULL;
    }
    app_log_always("[PSN] Session create HTTP %ld (%zu bytes)\n", http_code, resp.len);

    if (http_code < 200 || http_code >= 300 || !resp.buf) {
        free(resp.buf);
        return NULL;
    }

    // Parse sessionId from response:
    // {"remotePlaySessions":[{"sessionId":"...", ...}]}
    char *session_id = NULL;
    struct json_object *root = json_tokener_parse(resp.buf);
    if (root) {
        struct json_object *sessions;
        if (json_object_object_get_ex(root, "remotePlaySessions", &sessions) &&
            json_object_array_length(sessions) > 0)
        {
            struct json_object *first = json_object_array_get_idx(sessions, 0);
            struct json_object *sid;
            if (json_object_object_get_ex(first, "sessionId", &sid))
                session_id = strdup(json_object_get_string(sid));
            if (out_member_device_uid) {
                struct json_object *members;
                if (json_object_object_get_ex(first, "members", &members) &&
                    json_object_array_length(members) > 0)
                {
                    struct json_object *m0 = json_object_array_get_idx(members, 0);
                    struct json_object *mdu;
                    if (json_object_object_get_ex(m0, "deviceUniqueId", &mdu))
                        *out_member_device_uid = strdup(json_object_get_string(mdu));
                }
            }
        }
        json_object_put(root);
    }
    free(resp.buf);

    if (session_id)
        app_log_always("[PSN] Session created\n");
    else
        app_log_always("[PSN] Could not parse sessionId from response\n");
    return session_id;
}

// ── Step 2: Start session — sends SQS wakeup to the PS5 ─────────────────────
static bool psn_start_session(const char *access_token,
                              const char *duid,
                              const char *account_id,
                              const char *session_id)
{
    CURL *curl = curl_easy_init();
    if (!curl)
        return false;

    // IMPORTANT:
    // The "start session / wake" request is sent to the CAN (cloudAssistedNavigation) commands
    // endpoint, NOT to the sessionManager sessionMessage endpoint.
    //
    // chiaki-ng uses:
    //   https://web.np.playstation.com/api/cloudAssistedNavigation/v2/users/me/commands
    //
    // Posting to /remotePlaySessions/<id>/sessionMessage expects a message envelope (to/payload)
    // and will return 4xx/202 but won't reliably wake the console.

    const char *url = PSN_COMMAND_URL;

    char auth_hdr[512];
    snprintf(auth_hdr, sizeof(auth_hdr), "Authorization: Bearer %s", access_token);

    struct curl_slist *hdrs = NULL;
    hdrs = curl_slist_append(hdrs, auth_hdr);
    hdrs = curl_slist_append(hdrs, "Content-Type: application/json");

    // Build initialParams exactly like chiaki-ng (JSON-as-string with escaped quotes)
    char data1_b64[32], data2_b64[32];
    if (!psn_make_b64_nonce(data1_b64) || !psn_make_b64_nonce(data2_b64))
    {
        app_log_always("[PSN] Failed to generate random nonces for initialParams\n");
        curl_slist_free_all(hdrs);
        curl_easy_cleanup(curl);
        return false;
    }
    char initial_params[1024];
    snprintf(initial_params, sizeof(initial_params),
            "{\\\"accountId\\\":%s,"
            "\\\"roomId\\\":0,"
            "\\\"sessionId\\\":\\\"%s\\\","
            "\\\"clientType\\\":\\\"Windows\\\","
            "\\\"data1\\\":\\\"%s\\\","
            "\\\"data2\\\":\\\"%s\\\"}",
            account_id, session_id, data1_b64, data2_b64);

    // Command envelope (this is what yields HTTP 200 + {"commandId":...} in chiaki-ng logs)
    char body[2048];
    snprintf(body, sizeof(body),
            "{"
              "\"commandDetail\":{"
                "\"commandType\":\"remotePlay\","
                "\"duid\":\"%s\","
                "\"messageDestination\":\"SQS\","
                "\"parameters\":{"
                  "\"initialParams\":\"%s\""
                "},"
                "\"platform\":\"PS5\""
              "}"
            "}",
            duid, initial_params);

    CurlBuf resp = {0};
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_POST, 1L);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, hdrs);
    psn_curl_common(curl, &resp);

    CURLcode rc = curl_easy_perform(curl);
    long http_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);

    if (rc != CURLE_OK)
        app_log_always("[PSN] Session command curl error: %s\n", curl_easy_strerror(rc));

    app_log_always("[PSN] Session command HTTP %ld (%zu bytes)\n", http_code, resp.len);

    curl_slist_free_all(hdrs);
    curl_easy_cleanup(curl);
    free(resp.buf);

    return (rc == CURLE_OK) && (http_code >= 200 && http_code < 300);
}


// ── Cleanup: delete session ──────────────────────────────────────────────────
static void psn_delete_session(const char *access_token, const char *session_id)
{
    CURL *curl = curl_easy_init();
    if (!curl) return;

    char url[1024];
    snprintf(url, sizeof(url), "%s/%s/members/me", PSN_SESSION_URL, session_id);

    char auth_hdr[512];
    snprintf(auth_hdr, sizeof(auth_hdr), "Authorization: Bearer %s", access_token);
    struct curl_slist *hdrs = NULL;
    hdrs = curl_slist_append(hdrs, auth_hdr);

    CurlBuf resp = {0};
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, "DELETE");
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, hdrs);
    psn_curl_common(curl, &resp);

    CURLcode rc = curl_easy_perform(curl);
    long http_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);
    curl_slist_free_all(hdrs);
    curl_easy_cleanup(curl);

    app_log_always("[PSN] Session delete HTTP %ld\n", http_code);
    free(resp.buf);
}

// ── PSN wakeup orchestrator ──────────────────────────────────────────────────
static void do_psn_wakeup(AppConfig *cfg, ChiakiLog *log)
{
    app_log_always("[PSN] Starting PSN cloud wakeup sequence\n");

    // Step 0: Decode PSN account ID from base64 to numeric string
    char account_id[32];
    if (!cfg->psn_account_id_b64 || !cfg->psn_account_id_b64[0] ||
        !psn_decode_account_id(cfg->psn_account_id_b64, account_id, sizeof(account_id)))
    {
        app_log_always("[PSN] No valid psn_account_id — falling back to UDP wakeup\n");
        do_wakeup(cfg, log);
        return;
    }

    // Step 1: Refresh access token
    char *access_token = psn_refresh_access_token(cfg->psn_refresh_token);
    if (!access_token) {
        app_log_always("[PSN] No access_token — falling back to UDP wakeup\n");
        do_wakeup(cfg, log);
        return;
    }

    // Step 2: List devices to find PS5's duid
    char *duid = psn_list_devices(access_token);
    if (!duid) {
        app_log_always("[PSN] Could not find PS5 device — falling back to UDP wakeup\n");
        free(access_token);
        do_wakeup(cfg, log);
        return;
    }

    // Step 3: Generate our client device UID
    char client_duid[128];
    psn_make_client_duid(client_duid, sizeof(client_duid));

    // Step 4: Create Remote Play session on PSN
    char *session_id = psn_create_session(access_token, account_id, client_duid, NULL);
    if (!session_id) {
        app_log_always("[PSN] Session creation failed — falling back to UDP wakeup\n");
        free(duid);
        free(access_token);
        do_wakeup(cfg, log);
        return;
    }

    // Step 5: Start session — sends SQS wakeup push to PS5
    bool ok = psn_start_session(access_token, duid, account_id, session_id);

    // Step 6: Clean up the session (best-effort)
    psn_delete_session(access_token, session_id);
    free(session_id);
    free(duid);
    free(access_token);

    if (ok) {
        app_log_always("[PSN] Cloud wakeup sent successfully — waiting for PS5\n");
    } else {
        app_log_always("[PSN] Cloud wakeup command failed — falling back to UDP wakeup\n");
        do_wakeup(cfg, log);
    }
}

// ── webOS version detection ───────────────────────────────────────────────────
// Reads /var/run/nyx/os_info.json (always present on webOS) and returns the
// correct SS4S module name for the detected webOS major version:
//   webOS 5+  →  "ndl-webos5"  (NDL_DirectMedia_DL_Initialize / dlopen-based API)
//   webOS 4.x →  "ndl-webos4"  (NDL_DirectMediaInit / direct-link API)
//
// Falls back through two secondary checks if the primary file is unreadable,
// then defaults to "ndl-webos5" (the most common case for recent LG TVs).
static const char *detect_webos_ss4s_module(void)
{
    // ── Primary: /var/run/nyx/os_info.json ───────────────────────────────────
    // Present on every webOS device. Contains "core_os_release":"X.Y.Z".
    static const char *nyx_paths[] = {
        "/var/run/nyx/os_info.json",
        "/etc/nyx/os_info.json",
        NULL
    };
    for (int pi = 0; nyx_paths[pi]; pi++) {
        FILE *f = fopen(nyx_paths[pi], "r");
        if (!f) continue;
        char buf[512];
        size_t n = fread(buf, 1, sizeof(buf) - 1, f);
        fclose(f);
        buf[n] = '\0';

        // Look for "core_os_release":"X..." or "webos_release":"X..."
        static const char *keys[] = {
            "core_os_release", "webos_release", "release", NULL
        };
        for (int ki = 0; keys[ki]; ki++) {
            char *p = strstr(buf, keys[ki]);
            if (!p) continue;
            p = strchr(p, ':');
            if (!p) continue;
            // Skip : whitespace "
            while (*p && (*p == ':' || *p == ' ' || *p == '"')) p++;
            int major = atoi(p);
            if (major >= 5) {
                app_log_always("[AUTO] webOS %d detected via %s — using ndl-webos5\n",
                               major, nyx_paths[pi]);
                return "ndl-webos5";
            }
            if (major == 4) {
                app_log_always("[AUTO] webOS %d detected via %s — using ndl-webos4\n",
                               major, nyx_paths[pi]);
                return "ndl-webos4";
            }
            if (major > 0) {
                // webOS 3 or unknown old version — ndl-webos4 is the safer bet
                // (esplayer backend is not supported in this build)
                app_log_always("[AUTO] webOS %d detected via %s — defaulting ndl-webos4\n",
                               major, nyx_paths[pi]);
                return "ndl-webos4";
            }
        }
        app_log_always("[AUTO] Could not parse version from %s\n", nyx_paths[pi]);
    }

    // ── Secondary: probe NDL shared library version ──────────────────────────
    // webOS 5+ ships libndl-directmedia2.so; webOS 4 has libndl-directmedia.so only.
    static const char *ndl2_paths[] = {
        "/usr/lib/libndl-directmedia2.so",
        "/usr/lib/libndl-directmedia2.so.1",
        "/usr/local/lib/libndl-directmedia2.so",
        NULL
    };
    for (int i = 0; ndl2_paths[i]; i++) {
        if (access(ndl2_paths[i], F_OK) == 0) {
            app_log_always("[AUTO] Found %s — using ndl-webos5\n", ndl2_paths[i]);
            return "ndl-webos5";
        }
    }
    static const char *ndl1_paths[] = {
        "/usr/lib/libndl-directmedia.so",
        "/usr/lib/libndl-directmedia.so.1",
        NULL
    };
    for (int i = 0; ndl1_paths[i]; i++) {
        if (access(ndl1_paths[i], F_OK) == 0) {
            app_log_always("[AUTO] Found %s (no v2) — using ndl-webos4\n", ndl1_paths[i]);
            return "ndl-webos4";
        }
    }

    // ── Final fallback ───────────────────────────────────────────────────────
    app_log_always("[AUTO] webOS version unknown — defaulting to ndl-webos5\n");
    return "ndl-webos5";
}

// ── Reconnect policy ──────────────────────────────────────────────────────────
// A lost stream is retried through the same path as Connect. Attempts that end
// before the console accepts the stream count towards the limit; a stream that
// connected resets the count, so each new drop gets the full set of attempts.
#define RECONNECT_MAX_ATTEMPTS 5
static const Uint32 reconnect_backoff_ms[] = { 2000, 4000, 8000, 16000 };

// Returns NULL if the session should be retried, else the reason to show.
static const char *quit_reason_final(ChiakiQuitReason reason, const char *reason_str)
{
    if (g_ps5_sleeping)
        return "The console went to rest mode.";
    switch (reason) {
    case CHIAKI_QUIT_REASON_STOPPED:
        return "The stream was stopped.";
    case CHIAKI_QUIT_REASON_STREAM_CONNECTION_REMOTE_SHUTDOWN:
        return "The console went to rest mode.";
    case CHIAKI_QUIT_REASON_SESSION_REQUEST_RP_IN_USE:
        return "The console is in use by another Remote Play device.";
    case CHIAKI_QUIT_REASON_SESSION_REQUEST_RP_VERSION_MISMATCH:
        return "The console's Remote Play version is not supported.";
    case CHIAKI_QUIT_REASON_PSN_REGIST_FAILED:
        return "Registration failed. Register the console again.";
    case CHIAKI_QUIT_REASON_SESSION_REQUEST_UNKNOWN:
        // With a reason the console answered and refused; without one the
        // request did not reach it, which is worth another try.
        if (!reason_str[0])
            return NULL;
        static char refused[160];
        snprintf(refused, sizeof(refused), "Console refused: %s", reason_str);
        return refused;
    default:
        return NULL;
    }
}

// ── User input while not streaming ───────────────────────────────────────────

typedef enum {
    USER_NONE,
    USER_CANCEL,   // Back: stop connecting, return to the launcher
    USER_EXIT,     // Home or SIGTERM: close the app
} UserAction;

static bool is_back_key(SDL_Keycode k)
{
    return k == (SDL_Keycode)1073742094 /* WEBOS_KEY_BACK */ || k == SDLK_ESCAPE;
}

static UserAction poll_user_action(void)
{
    SDL_Event ev;
    UserAction action = USER_NONE;
    while (SDL_PollEvent(&ev)) {
        if (ev.type == SDL_QUIT)
            action = USER_EXIT;
        else if (ev.type == SDL_KEYDOWN && is_back_key(ev.key.keysym.sym) && action == USER_NONE)
            action = USER_CANCEL;
    }
    return g_should_exit ? USER_EXIT : action;
}

// Show a status screen for ms milliseconds, or until the user cancels.
static UserAction wait_with_status(Uint32 ms, const char *title, const char *detail)
{
    Uint32 deadline = SDL_GetTicks() + ms;
    for (;;) {
        UserAction action = poll_user_action();
        if (action != USER_NONE)
            return action;
        if ((Sint32)(SDL_GetTicks() - deadline) >= 0)
            return USER_NONE;
        ui_render_status(g_renderer, title, detail);
        SDL_RenderPresent(g_renderer);
        SDL_Delay(16);
    }
}

// ── Wake the console and wait until it accepts connections ───────────────────
// Ask the console for its state first. Only a console in rest mode gets the
// wakeup and the long wait (wakeup_delay_ms); one that is awake or does not
// answer gets a short wait, so a dead network fails an attempt quickly.
// Poll until the PS5 becomes reachable (TCP connect to port 9295) rather than
// using a fixed delay. Resend the wakeup packet every 5s in case the first UDP was lost.
#define CONSOLE_STATE_TIMEOUT_MS 2000
#define CONSOLE_READY_WAIT_MS    5000

static void console_state_cb(ChiakiDiscoveryHost *host, void *user)
{
    *(volatile ChiakiDiscoveryHostState *)user = host->state;
}

static ChiakiDiscoveryHostState console_state(AppConfig *cfg, ChiakiLog *log, const char *title,
                                              const char *detail)
{
    volatile ChiakiDiscoveryHostState state = CHIAKI_DISCOVERY_HOST_STATE_UNKNOWN;
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port   = htons(cfg->ps5 ? CHIAKI_DISCOVERY_PORT_PS5 : CHIAKI_DISCOVERY_PORT_PS4);
    if (inet_pton(AF_INET, cfg->host, &sa.sin_addr) != 1)
        return state;

    ChiakiDiscovery discovery;
    if (chiaki_discovery_init(&discovery, log, AF_INET) != CHIAKI_ERR_SUCCESS)
        return state;
    ChiakiDiscoveryThread thread;
    if (chiaki_discovery_thread_start_oneshot(&thread, &discovery, console_state_cb, (void *)&state) == CHIAKI_ERR_SUCCESS)
    {
        ChiakiDiscoveryPacket packet;
        memset(&packet, 0, sizeof(packet));
        packet.cmd = CHIAKI_DISCOVERY_CMD_SRCH;
        packet.protocol_version = cfg->ps5 ? CHIAKI_DISCOVERY_PROTOCOL_VERSION_PS5 : CHIAKI_DISCOVERY_PROTOCOL_VERSION_PS4;
        Uint32 start = SDL_GetTicks(), next_send = start;
        while (state == CHIAKI_DISCOVERY_HOST_STATE_UNKNOWN
               && SDL_GetTicks() - start < CONSOLE_STATE_TIMEOUT_MS)
        {
            if ((Sint32)(SDL_GetTicks() - next_send) >= 0)
            {
                chiaki_discovery_send(&discovery, &packet, (struct sockaddr *)&sa, sizeof(sa));
                next_send = SDL_GetTicks() + 500;
            }
            ui_render_status(g_renderer, title, detail);
            SDL_RenderPresent(g_renderer);
            SDL_Delay(16);
        }
        chiaki_discovery_thread_stop(&thread);
    }
    chiaki_discovery_fini(&discovery);
    return state;
}

static UserAction wake_console(AppConfig *cfg, ChiakiLog *log, const char *title, const char *detail)
{
    ChiakiDiscoveryHostState state = console_state(cfg, log, title, detail);
    bool standby = state == CHIAKI_DISCOVERY_HOST_STATE_STANDBY;
    app_log_always("[WAKEUP] Console state: %s\n",
                   state == CHIAKI_DISCOVERY_HOST_STATE_UNKNOWN ? "no answer" : chiaki_discovery_host_state_string(state));
    if (standby && cfg->psn_refresh_token && cfg->psn_refresh_token[0])
        do_psn_wakeup(cfg, log);
    else if (state != CHIAKI_DISCOVERY_HOST_STATE_READY)
        do_wakeup(cfg, log);

    Uint32 wait_ms = standby ? (Uint32)cfg->wakeup_delay_ms : CONSOLE_READY_WAIT_MS;
    Uint32 deadline      = SDL_GetTicks() + wait_ms;
    Uint32 next_wakeup   = SDL_GetTicks() + 5000;
    app_log_always("[WAKEUP] Waiting up to %ums for PS5 to become ready...\n", (unsigned)wait_ms);

    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port   = htons(9295);
    inet_pton(AF_INET, cfg->host, &sa.sin_addr);

    while (SDL_GetTicks() < deadline)
    {
        UserAction action = poll_user_action();
        if (action != USER_NONE)
            return action;

        ui_render_status(g_renderer, standby ? "Waking console" : title, detail);
        SDL_RenderPresent(g_renderer);

        if (standby && SDL_GetTicks() >= next_wakeup)
        {
            do_wakeup(cfg, log);
            next_wakeup = SDL_GetTicks() + 5000;
        }

        int probe = socket(AF_INET, SOCK_STREAM, 0);
        if (probe < 0)
        {
            app_log("[WAKEUP] probe: socket() failed: %s\n", strerror(errno));
            SDL_Delay(500);
            continue;
        }
        int flags = fcntl(probe, F_GETFL, 0);
        fcntl(probe, F_SETFL, flags | O_NONBLOCK);

        int rc = connect(probe, (struct sockaddr *)&sa, sizeof(sa));
        if (rc == 0)
        {
            close(probe);
            app_log_always("[WAKEUP] PS5 is ready (port 9295 open)\n");
            return USER_NONE;
        }
        else if (errno == EINPROGRESS)
        {
            fd_set wfds;
            FD_ZERO(&wfds);
            FD_SET(probe, &wfds);
            struct timeval tv = { .tv_sec = 1, .tv_usec = 0 };
            int sel = select(probe + 1, NULL, &wfds, NULL, &tv);
            if (sel > 0)
            {
                int err2 = 0;
                socklen_t len = sizeof(err2);
                getsockopt(probe, SOL_SOCKET, SO_ERROR, &err2, &len);
                if (err2 == 0)
                {
                    close(probe);
                    app_log_always("[WAKEUP] PS5 is ready (port 9295 open)\n");
                    return USER_NONE;
                }
                app_log("[WAKEUP] probe: %s (errno=%d)\n",
                        err2 == ECONNREFUSED ? "ECONNREFUSED — PS5 NIC up, port 9295 closed"
                                             : strerror(err2), err2);
            }
            else if (sel == 0)
            {
                app_log("[WAKEUP] probe: select timeout — PS5 not yet reachable\n");
            }
            else
            {
                app_log("[WAKEUP] probe: select error: %s\n", strerror(errno));
            }
        }
        else
        {
            app_log("[WAKEUP] probe: connect immediate error: %s (errno=%d)\n",
                    strerror(errno), errno);
        }
        close(probe);
        SDL_Delay(500);
    }
    app_log_always("[WAKEUP] Deadline reached — attempting connection anyway\n");
    return USER_NONE;
}

// ── Media pipeline (one per session, so each stream starts from a clean decoder) ──

typedef struct {
    SS4S_Player  *player;
    VideoContext *video;
    AudioContext *audio;
} Media;

static bool media_open(Media *m, const AppConfig *cfg, int codec)
{
    memset(m, 0, sizeof(*m));
    m->player = SS4S_PlayerOpen();
    if (!m->player)
    {
        app_log("[APP] SS4S_PlayerOpen failed\n");
        return false;
    }
    SS4S_PlayerSetWaitAudioVideoReady(m->player, true);
    SS4S_PlayerSetViewportSize(m->player, cfg->video_width, cfg->video_height);

    // ── Exported window (webOS 5+) ─────────────────────────────────────────
    // On webOS 5+, NDL requires the app to pass its SDL window's native webOS
    // window ID to the NDL backend so that UMS (User Media Service) grants
    // foreground video-plane access.  Without this the video plane is either
    // not shown or gets background priority (black screen).
    //
    // SDL_GetWindowWMInfo() returns a webOS-specific SDL_SysWMinfo struct.
    // On the webosbrew SDL2 port, info.info.dummy (or a webOS-specific field)
    // may contain the exported window ID.  We pass it via the SS4S env var
    // that the NDL module reads, OR via a direct SS4S API if available.
    {
        SDL_SysWMinfo wm_info;
        SDL_VERSION(&wm_info.version);
        if (SDL_GetWindowWMInfo(g_window, &wm_info)) {
            app_log("[APP] SDL_GetWindowWMInfo OK — subsystem=%d\n",
                    (int)wm_info.subsystem);
        } else {
            app_log("[APP] SDL_GetWindowWMInfo FAILED: %s\n", SDL_GetError());
        }
    }
    app_log("[APP] SS4S player opened\n");

    app_log("[APP] Calling video_init...\n");
    m->video = video_init(m->player, cfg->video_width, cfg->video_height, cfg->video_fps, codec,
                          cfg->hevc_rps_keep);
    if (!m->video)
    {
        app_log("[APP] video_init failed\n");
        SS4S_PlayerClose(m->player);
        m->player = NULL;
        return false;
    }
    app_log("[APP] video_init OK\n");

    m->audio = audio_init(m->player);
    if (!m->audio)
    {
        app_log("[APP] audio_init failed\n");
        video_fini(m->video);
        SS4S_PlayerClose(m->player);
        memset(m, 0, sizeof(*m));
        return false;
    }
    app_log("[APP] audio_init OK\n");
    return true;
}

static void media_close(Media *m)
{
    video_fini(m->video);
    audio_fini(m->audio);
    if (m->player)
        SS4S_PlayerClose(m->player);
    memset(m, 0, sizeof(*m));
}

// ── Console login passcode ───────────────────────────────────────────────────
// Asked for on the main thread when the session reports the request; the reply
// goes to libchiaki from here, never from inside its event callback.

static bool pin_prompt_abort(void)
{
    return g_session_ended || g_should_exit;
}

static UserAction prompt_login_pin(InputContext *input_ctx, bool incorrect)
{
    char pin[4];
    input_set_paused(input_ctx, true);
    UIResult r = ui_run_pin_prompt(g_renderer, incorrect, pin, pin_prompt_abort);
    input_set_paused(input_ctx, false);

    if (r == UI_RESULT_CONNECT)
    {
        app_log_always("[APP] Sending the login passcode to the console\n");
        chiaki_session_set_login_pin(&g_session, (const uint8_t *)pin, sizeof(pin));
        for (volatile char *p = pin; p < pin + sizeof(pin); p++)
            *p = 0;
        return USER_NONE;
    }
    if (r == UI_RESULT_QUIT)
    {
        app_log_always("[APP] Login passcode prompt cancelled\n");
        return USER_CANCEL;
    }
    return g_should_exit ? USER_EXIT : USER_NONE;   // the session ended meanwhile
}

static void apply_controller(InputContext *input, const AppConfig *cfg)
{
    input_set_tuning(input, cfg->vibration, cfg->trigger_effects, cfg->deadzone, cfg->brightness,
                     cfg->touchpad_click_only);
}

static void save_controller(StreamMenu *menu, const AppConfig *cfg, const char *path)
{
    if (!menu->dirty) return;
    struct json_object *root = json_object_from_file(path);
    if (root) {
        json_object_object_add(root, "vibration", json_object_new_int(cfg->vibration));
        json_object_object_add(root, "touchpad_click_only", json_object_new_boolean(cfg->touchpad_click_only));
        json_object_object_add(root, "trigger_effects", json_object_new_boolean(cfg->trigger_effects));
        json_object_object_add(root, "stick_deadzone", json_object_new_int(cfg->deadzone));
        json_object_object_add(root, "lightbar_brightness", json_object_new_int(cfg->brightness));
        menu->dirty = config_save(path, root) != 0;
        json_object_put(root);
    }
    if (menu->dirty) SDL_strlcpy(menu->notice, "Changes could not be saved.", sizeof(menu->notice));
}

static void control_centre(void)
{
    ChiakiControllerState pad;
    chiaki_controller_state_set_idle(&pad);
    pad.buttons = CHIAKI_CONTROLLER_BUTTON_PS;
    chiaki_session_set_controller_state(&g_session, &pad);
    SDL_Delay(85);
    pad.buttons = 0;
    chiaki_session_set_controller_state(&g_session, &pad);
}

static void keep_remote_renewal(AppConfig *cfg, const char *path, char *renewal)
{
    if (!renewal) return;
    json_object *root = json_object_from_file(path);
    json_object *list = json_object_object_get(root, "profiles");
    size_t count = json_object_is_type(list, json_type_array) ? json_object_array_length(list) : 0;
    bool saved = false;
    for (size_t i = 0; i <= count; i++) {
        json_object *entry = i ? json_object_array_get_idx(list, i - 1) : root;
        const char *id = json_object_get_string(json_object_object_get(entry, "psn_account_id"));
        const char *old = json_object_get_string(json_object_object_get(entry, "psn_refresh_token"));
        if (id && old && !strcmp(id, cfg->psn_account_id_b64) && !strcmp(old, cfg->psn_refresh_token)) {
            json_object_object_add(entry, "psn_refresh_token", json_object_new_string(renewal));
            saved = config_save(path, root) == 0;
            break;
        }
    }
    json_object_put(root);
    if (!saved) app_log_always("[PSN] Could not persist Remote Play renewal\n");
    AppProfile *p = &cfg->profiles[cfg->profile];
    OPENSSL_cleanse(p->psn_refresh_token, strlen(p->psn_refresh_token));
    free(p->psn_refresh_token);
    cfg->psn_refresh_token = p->psn_refresh_token = renewal;
}

static UserAction internet_action;

static bool poll_internet(const char *status)
{
    if (internet_action == USER_NONE)
        internet_action = poll_user_action();
    ui_render_status(g_renderer, status, "Internet Remote Play • Back to cancel");
    SDL_RenderPresent(g_renderer);
    return internet_action == USER_NONE;
}

// ── One session attempt ───────────────────────────────────────────────────────

typedef struct {
    UserAction user;        // what the user did, if anything
    bool connected;         // the console accepted the stream
    ChiakiQuitReason reason;
    bool retry_sdr;
    const char *internet_error;
} SessionResult;

static SessionResult run_session(AppConfig *cfg, ChiakiConnectInfo *info, ChiakiLog *chiaki_log,
                                 InputContext *input_ctx, StatsOverlay *stats_overlay,
                                 const char *title, const char *starting_title, const char *detail,
                                 const char *config_path)
{
    SessionResult res = { .user = USER_NONE, .reason = CHIAKI_QUIT_REASON_NONE };

    // Reset per-session flags before every attempt.
    g_session_ended = false;
    g_connected     = false;
    g_pin_requested = false;
    g_quit_reason   = CHIAKI_QUIT_REASON_NONE;
    g_quit_reason_str[0] = '\0';
    g_ps5_sleeping  = false;
    g_have_video_frame = false;

    // Reset per-session stats counters
    stats_reset(&g_stream_stats);
    quality_begin(cfg->auto_bitrate, cfg->video_height, info->video_profile.bitrate, cfg->packet_loss_max);
    bool stats_enabled = stats_overlay->enabled;
    stats_overlay_init(stats_overlay);
    stats_overlay->enabled = stats_enabled;
    stats_overlay->automatic = cfg->auto_bitrate;
    stats_set_video_format(&g_stream_stats, cfg->video_width, cfg->video_height, cfg->video_fps,
                         info->video_profile.codec);

    app_log_always("[VIDEO] Request %dx%d %s\n", cfg->video_width, cfg->video_height,
                   info->video_profile.codec == CHIAKI_CODEC_H265_HDR ? "HDR Auto" : "SDR");
    // Show a minimal loading screen immediately.
    ui_render_status(g_renderer, title, detail);
    SDL_RenderPresent(g_renderer);

    if (cfg->internet_once) {
        internet_action = USER_NONE;
        char *renewal = NULL;
        bool ready = internet_prepare(info, cfg->psn_refresh_token, cfg->internet_duid, NULL,
                                      poll_internet, &res.internet_error, &renewal);
        keep_remote_renewal(cfg, config_path, renewal);
        if (!ready) {
            res.user = internet_action == USER_EXIT ? USER_EXIT : USER_CANCEL;
            if (internet_action != USER_NONE) res.internet_error = NULL;
            return res;
        }
    } else if (cfg->wakeup)
    {
        res.user = wake_console(cfg, chiaki_log, title, detail);
        if (res.user != USER_NONE)
            return res;
    }

    Media media;
    if (!media_open(&media, cfg, info->video_profile.codec)) {
        internet_discard(info);
        res.retry_sdr = info->video_profile.codec == CHIAKI_CODEC_H265_HDR;
        return res;
    }

    static ChiakiLog internet_log = { .level_mask = 0 };
    ChiakiErrorCode err = chiaki_session_init(&g_session, info, cfg->internet_once ? &internet_log : chiaki_log);
    info->holepunch_session = NULL; // owned by libchiaki from init, including its failure paths
    if (err != CHIAKI_ERR_SUCCESS)
    {
        app_log("[APP] chiaki_session_init failed: %s\n", chiaki_error_string(err));
        media_close(&media);
        return res;
    }

    Couch couch = {0};
    Players players = {0};
    if (cfg->ps5) couch_init(&couch, &g_session, (const uint8_t *)&info->psn_account_id);
    chiaki_session_set_event_cb(&g_session, session_event_cb, &couch);
    chiaki_session_set_video_sample_cb(&g_session,
        video_sample_cb, media.video);
    app_log("[APP] Video callback registered\n");

    if (info->enable_dualsense) {
        ChiakiAudioSink haptics_sink = { .user = input_ctx, .header_cb = NULL, .frame_cb = haptics_frame_cb };
        chiaki_session_set_haptics_sink(&g_session, &haptics_sink);
    }

    ChiakiAudioSink audio_sink = audio_make_sink(media.audio);
    chiaki_session_set_audio_sink(&g_session, &audio_sink);
    app_log("[APP] Audio sink registered: header_cb=%p frame_cb=%p user=%p\n",
            (void *)audio_sink.header_cb,
            (void *)audio_sink.frame_cb,
            audio_sink.user);

    err = chiaki_session_start(&g_session);
    if (err != CHIAKI_ERR_SUCCESS)
    {
        app_log("[APP] chiaki_session_start failed: %s\n", chiaki_error_string(err));
        chiaki_session_fini(&g_session);
        couch_fini(&couch);
        media_close(&media);
        return res;
    }

    // Wire the evdev reader thread to this session so it can push
    // controller state updates. The reader thread was started in
    // input_init() and waits for a non-NULL session pointer.
    input_set_session(input_ctx, &g_session);
    if (couch.session) players_init(&players, &couch, input_ctx, cfg);
    Uint32 last_players_ms = 0;
    mic_session_start(g_mic, &g_session);
    app_log_always("[APP] Session started — entering event loop\n");

    // ── Per-session event loop ────────────────────────────────────────────
    SDL_Event ev;

    // Track when the first video frame arrives so we can show a
    // brief startup hint ("Press UP for stats overlay").
    uint32_t stream_start_ms = 0;
    StreamMenu menu = {0};
    bool explicit_sleep = false;
    CouchStatus previous[4] = {0};
    char player_notice[96] = "";
    Uint32 player_notice_until = 0;
    Uint32 last_pointer_click = 0;

    while (!g_session_ended && res.user == USER_NONE)
    {
        input_set_menu_keys(input_ctx, !g_have_video_frame || menu.page != MENU_CLOSED);
        if (players.couch && g_have_video_frame && SDL_GetTicks() - last_players_ms >= 16) {
            players_tick(&players);
            last_players_ms = SDL_GetTicks();
            for (int pad = 1; pad <= 3; ++pad) {
                CouchStatus state = couch_status(&couch, pad);
                if (state == previous[pad]) continue;
                previous[pad] = state;
                snprintf(player_notice, sizeof(player_notice), "Player %d • %s", pad + 1,
                         players_status_text(&players, pad));
                app_log_always("[PLAYERS] %s\n", player_notice);
                player_notice_until = last_players_ms + 3500;
            }
            if (players.pin_pad && !g_pin_requested && menu.page != MENU_PLAYERS) {
                save_controller(&menu, cfg, config_path);
                input_set_paused(input_ctx, true);
                stream_menu_open(&menu, cfg->ps5, true);
                menu.page = MENU_PLAYERS;
            }
        }
        if (g_should_exit)
            res.user = USER_EXIT;
        if (res.user == USER_NONE && g_pin_requested)
        {
            if (menu.page == MENU_PLAYERS) players_close(&players);
            if (menu.page != MENU_CLOSED) {
                save_controller(&menu, cfg, config_path);
                menu.page = MENU_CLOSED;
                input_set_paused(input_ctx, false);
            }
            g_pin_requested = false;
            res.user = prompt_login_pin(input_ctx, g_pin_incorrect);
            continue;
        }
        while (res.user == USER_NONE && SDL_PollEvent(&ev))
        {
            if (ev.type == SDL_QUIT)
            {
                // SDL_QUIT arrives when the user presses Home on webOS.
                // Treat it as a deliberate exit — no reconnect.
                app_log("[APP] SDL_QUIT received (Home button?) — exiting\n");
                res.user = USER_EXIT;
                break;
            }
            bool pointer = ev.type == SDL_MOUSEBUTTONDOWN && ev.button.button == SDL_BUTTON_LEFT;
            if (g_have_video_frame && (pointer || ev.type == SDL_MOUSEMOTION)) {
                if (!pointer && menu.page == MENU_CLOSED) continue;
                int x = pointer ? ev.button.x : ev.motion.x;
                int y = pointer ? ev.button.y : ev.motion.y;
                SDL_Keycode target = menu.page == MENU_PLAYERS ?
                    players_pointer(&players, x, y, pointer) : stream_menu_pointer(&menu, x, y, pointer);
                if (!pointer) {
                    SDL_ShowCursor(SDL_ENABLE);
                    continue;
                }
                last_pointer_click = SDL_GetTicks();
                if (!target) continue;
                ev = (SDL_Event){.type = SDL_KEYDOWN};
                ev.key.keysym.sym = target;
            }
            if (g_have_video_frame && ev.type == SDL_KEYDOWN) {
                SDL_Keycode key = ev.key.keysym.sym;
                if (!pointer && last_pointer_click && SDL_GetTicks() - last_pointer_click < 150 &&
                    (key == SDLK_RETURN || key == SDLK_KP_ENTER || key == 1073741912)) continue;
                if (!pointer) SDL_ShowCursor(SDL_DISABLE);
                bool from_pad = ev.key.windowID == INPUT_MENU_WINDOW;
                if (menu.page == MENU_CLOSED && from_pad) continue;
                if (menu.page == MENU_CLOSED && !ev.key.repeat &&
                    (key == SDLK_RETURN || key == SDLK_KP_ENTER || key == 1073741912)) {
                    input_set_paused(input_ctx, true);
                    stream_menu_open(&menu, cfg->ps5, players.couch != NULL);
                    menu.mic = mic_state(g_mic);
                    continue;
                }
                if (menu.page != MENU_CLOSED) {
                    if (menu.page == MENU_PLAYERS) {
                        if (players_key(&players, key, ev.key.repeat)) {
                            stream_menu_key(&menu, cfg, SDLK_ESCAPE, false);
                        } else if (players_resume(&players)) {
                            // The PS5 may display a prompt. Preserve the pending join but release the UI.
                            menu.page = MENU_CLOSED;
                            SDL_ShowCursor(SDL_DISABLE);
                            input_set_paused(input_ctx, false);
                            app_log_always("[PLAYERS] Join sent for player %d, game resumed\n", players.row + 1);
                        }
                        continue;
                    }
                    StreamCommand action = stream_menu_key(&menu, cfg, key, ev.key.repeat);
                    switch (action) {
                    case MENU_MIC: mic_toggle(g_mic); break;
                    case MENU_ADJUST: apply_controller(input_ctx, cfg); break;
                    case MENU_SAVE: save_controller(&menu, cfg, config_path); break;
                    case MENU_STATS: stats_overlay_toggle(stats_overlay); break;
                    case MENU_SLEEP:
                    case MENU_DISCONNECT:
                        explicit_sleep = action == MENU_SLEEP;
                        res.user = USER_CANCEL;
                        break;
                    case MENU_HOME:
                    case MENU_CENTRE:
                    case MENU_RESUME:
                        if (action == MENU_HOME) chiaki_session_go_home(&g_session);
                        if (action == MENU_CENTRE) control_centre();
                        save_controller(&menu, cfg, config_path);
                        menu.page = MENU_CLOSED;
                        SDL_ShowCursor(SDL_DISABLE);
                        input_set_paused(input_ctx, false);
                        break;
                    default: break;
                    }
                    continue;
                }
            }
            if (menu.page != MENU_CLOSED) continue;
            // TV remote Back button → exit the app (not forwarded to PS5).
            // Before the first frame it only cancels the connection attempt.
            // All gamepad buttons are handled in input.c's evdev reader thread
            // via EVIOCGRAB — the system never sees them.
            if (ev.type == SDL_KEYDOWN && is_back_key(ev.key.keysym.sym))
            {
                app_log("[APP] Remote Back/Escape — %s\n", g_have_video_frame ? "exiting" : "cancelling");
                res.user = g_have_video_frame ? USER_EXIT : USER_CANCEL;
                break;
            }
            // ── Block TV remote navigation keys during streaming ─────────
            // During an active stream, the TV remote should not send any
            // input to the PS5 — only the gamepad (via evdev in input.c)
            // controls the console.  Remote keys we handle here:
            //   UP (short press) → toggle stats overlay
            //   All other nav keys → swallowed silently
            // Volume, Power, Mute are handled by webOS at the system level
            // and never arrive as SDL events.  Back and Home are handled
            // above before this block.
            if (g_have_video_frame && (ev.type == SDL_KEYDOWN || ev.type == SDL_KEYUP))
            {
                SDL_Keycode k = ev.key.keysym.sym;
                bool is_up = (k == SDLK_UP || (int)k == 1073741906);    // WEBOS_KEY_UP

                // Block ALL remote directional / navigation keys from
                // reaching the PS5.  Gamepad D-pad is handled exclusively
                // through the evdev reader thread in input.c.
                bool is_remote_nav = is_up
                    || k == SDLK_DOWN   || (int)k == 1073741905   // WEBOS_KEY_DOWN
                    || k == SDLK_LEFT   || (int)k == 1073741904   // WEBOS_KEY_LEFT
                    || k == SDLK_RIGHT  || (int)k == 1073741903   // WEBOS_KEY_RIGHT
                    || k == SDLK_RETURN || (int)k == 1073741912   // WEBOS_KEY_ENTER / OK
                    || (int)k == 1073742093                        // WEBOS_KEY_RED
                    || (int)k == 1073742089                        // WEBOS_KEY_GREEN
                    || (int)k == 1073742090                        // WEBOS_KEY_YELLOW
                    || (int)k == 1073742091;                       // WEBOS_KEY_BLUE

                if (is_remote_nav)
                {
                    // Toggle stats overlay on short press of UP (KEYDOWN, no repeat)
                    if (is_up && ev.type == SDL_KEYDOWN && !ev.key.repeat)
                    {
                        stats_overlay_toggle(stats_overlay);
                        app_log_always("[UI] Stats overlay %s (UP to toggle)\n",
                                       stats_overlay->enabled ? "ON" : "OFF");
                    }
                    // Swallow all remote nav keys — don't forward to PS5
                    continue;
                }
            }
            input_handle_event(&ev, input_ctx, &g_session);
        }
        if (res.user != USER_NONE)
            break;

        if (info->video_profile.codec == CHIAKI_CODEC_H265_HDR && video_hdr_failed(media.video)) {
            res.retry_sdr = true;
            break;
        }

        // While we're waiting for the first video sample, show an opaque
        // loading screen. Once video starts, switch back to transparent
        // frames so the NDL plane underneath shows through.
        if (!g_have_video_frame)
        {
            ui_render_status(g_renderer, starting_title, detail);
            SDL_RenderPresent(g_renderer);
            SDL_Delay(16);
        }
        else
        {
            // Capture the moment the first video frame appeared.
            if (stream_start_ms == 0)
                stream_start_ms = SDL_GetTicks();

            // Present a transparent frame each tick.
            // This does two things: (1) keeps the webOS compositor seeing
            // active frame production so it won't terminate the app for
            // inactivity, and (2) ensures the NDL video plane underneath
            // is composited and visible on screen.
            SDL_SetRenderDrawBlendMode(g_renderer, SDL_BLENDMODE_NONE);
            SDL_SetRenderDrawColor(g_renderer, 0, 0, 0, 0);
            SDL_RenderClear(g_renderer);

            // Update + draw stats overlay (if enabled)
            stats_overlay->inspecting = menu.page == MENU_GRAPH;
            if (stats_overlay->enabled || stats_overlay->inspecting)
            {
                int lat_us = 0;
                if (SS4S_PlayerGetVideoLatency(media.player, 1000000, &lat_us))
                    atomic_store_explicit(&g_stream_stats.video_latency_ms,
                                         (lat_us + 500) / 1000,
                                         memory_order_relaxed);
                else
                    atomic_store_explicit(&g_stream_stats.video_latency_ms, -1, memory_order_relaxed);
            }
            stats_overlay_update(stats_overlay, &g_stream_stats, SDL_GetTicks());
            if (menu.page != MENU_CLOSED) {
                menu.mic = mic_state(g_mic);
                if (menu.page == MENU_PLAYERS)
                    players_render(g_renderer, &players);
                else
                    stream_menu_render(g_renderer, &menu, cfg, stats_overlay);
            } else if (stats_overlay->enabled)
                ui_render_stats_overlay(g_renderer, stats_overlay->text);

            // Show a brief startup hint for 6 seconds (with 1s fade-out)
            // so users know they can press UP for the stats overlay.
            // Skip the hint if the stats overlay is already visible.
            if (menu.page == MENU_CLOSED && player_notice[0] &&
                (Sint32)(player_notice_until - SDL_GetTicks()) > 0) {
                ui_render_hint(g_renderer, player_notice, 1.0f);
            } else if (menu.page == MENU_CLOSED && !stats_overlay->enabled && stream_start_ms != 0)
            {
                const uint32_t hint_duration_ms = 6000;
                const uint32_t fade_ms = 1000;
                uint32_t elapsed = (uint32_t)(SDL_GetTicks() - stream_start_ms);
                if (elapsed < hint_duration_ms)
                {
                    float opacity = 1.0f;
                    if (elapsed > hint_duration_ms - fade_ms)
                        opacity = (float)(hint_duration_ms - elapsed) / (float)fade_ms;
                    ui_render_hint(g_renderer, "OK   Controls     •     Up   Stream statistics", opacity);
                }
            }

            SDL_RenderPresent(g_renderer);
            SDL_Delay(4);   // ~250Hz loop; keeps compositor alive without adding input latency
        }
    }

    if (g_should_exit)
        res.user = USER_EXIT;
    res.connected = g_connected;
    res.reason    = g_quit_reason;

    // The stream is gone: say so while the session shuts down.
    if (res.user == USER_NONE && g_connected && !res.retry_sdr)
    {
        ui_render_status(g_renderer, "Disconnected", "Connection to the console was lost");
        SDL_RenderPresent(g_renderer);
    }

    // ── Session teardown ──────────────────────────────────────────────────
    // Only send the sleep command if WE are the one exiting (Home button etc).
    // If the PS5 itself went to Rest Mode, it already sent the goodbye — skip it.
    if ((explicit_sleep || (cfg->sleep_on_exit && res.user == USER_EXIT)) && g_connected
        && !g_ps5_sleeping)
    {
        app_log("[APP] Sending PS5 to rest mode\n");
        chiaki_session_goto_bed(&g_session);
        SDL_Delay(500);
    }

    // Detach session from evdev reader before tearing down the session.
    save_controller(&menu, cfg, config_path);
    SDL_ShowCursor(SDL_DISABLE);
    players_fini(&players);
    mic_session_stop(g_mic);
    input_set_session(input_ctx, NULL);
    input_set_paused(input_ctx, false);
    app_log_always("[APP] Stopping session (reason=%d)\n", (int)g_quit_reason);
    chiaki_session_stop(&g_session);
    chiaki_session_join(&g_session);
    couch_fini(&couch);
    chiaki_session_fini(&g_session);
    QualityReading final_quality = quality_read();
    if (final_quality.stream_width)
        app_log_always("[VIDEO] Requested %dx%d, received %ux%u\n", cfg->video_width, cfg->video_height,
                       final_quality.stream_width, final_quality.stream_height);
    media_close(&media);
    return res;
}

// ── Stream: connect, and reconnect after a drop, until the stream is over ────
// Returns USER_EXIT to close the app; otherwise the launcher is shown again,
// with notice set to the reason the stream ended (empty if the user cancelled).

static UserAction run_stream(AppConfig *cfg, ChiakiLog *chiaki_log, InputContext *input_ctx,
                             StatsOverlay *stats_overlay, char *notice, size_t notice_size,
                             const char *config_path)
{
    notice[0] = '\0';

    // Determine codec once - used by both video_init (SS4S) and info.video_profile.codec (Chiaki).
    bool force_h264    = cfg->video_codec && strcmp(cfg->video_codec, "h264") == 0;
    bool want_h265_hdr = cfg->video_codec && strcmp(cfg->video_codec, "h265_hdr") == 0;

    int requested_codec = CHIAKI_CODEC_H264;
    if(cfg->ps5)
    {
        if(force_h264)
            requested_codec = CHIAKI_CODEC_H264;
        else if(want_h265_hdr && cfg->takion_version != 12 && video_hdr_supported())
            requested_codec = CHIAKI_CODEC_H265_HDR;
        else
            requested_codec = CHIAKI_CODEC_H265;
    }
    else
    {
        // PS4 sessions do not support HEVC/HDR in Chiaki; force H.264.
        requested_codec = CHIAKI_CODEC_H264;
        if(want_h265_hdr)
            app_log_always("[APP] video_codec=h265_hdr requested but ps5=false - forcing H.264\n");
    }

    if (want_h265_hdr && requested_codec != CHIAKI_CODEC_H265_HDR)
        app_log_always("[VIDEO] HDR unavailable for this display or protocol, using SDR\n");

    // ── Build connect info (done once, reused across reconnects) ──────────────
    ChiakiConnectInfo info;
    memset(&info, 0, sizeof(info));
    info.host = cfg->host;
    info.ps5  = cfg->ps5;

    size_t decoded_len;
    uint8_t account_id_raw[8];
    bool keys_ok = true;

    decoded_len = sizeof(info.regist_key);
    if (chiaki_base64_decode(cfg->registered_key_b64,
                             strlen(cfg->registered_key_b64),
                             info.regist_key, &decoded_len) != CHIAKI_ERR_SUCCESS)
    {
        app_log("[APP] Failed to decode registered_key\n");
        keys_ok = false;
    }
    decoded_len = sizeof(info.morning);
    if (keys_ok && chiaki_base64_decode(cfg->rp_key_b64,
                             strlen(cfg->rp_key_b64),
                             info.morning, &decoded_len) != CHIAKI_ERR_SUCCESS)
    {
        app_log("[APP] Failed to decode rp_key\n");
        keys_ok = false;
    }
    decoded_len = sizeof(account_id_raw);
    if (keys_ok && chiaki_base64_decode(cfg->psn_account_id_b64,
                             strlen(cfg->psn_account_id_b64),
                             account_id_raw, &decoded_len) != CHIAKI_ERR_SUCCESS)
    {
        app_log("[APP] Failed to decode psn_account_id\n");
        keys_ok = false;
    }
    if (!keys_ok)
    {
        snprintf(notice, notice_size, "The registration in config.json could not be read.");
        return USER_CANCEL;
    }
    memcpy(&info.psn_account_id, account_id_raw, sizeof(info.psn_account_id));

    info.video_profile.width   = cfg->video_width;
    info.video_profile.height  = cfg->video_height;
    info.video_profile.max_fps = cfg->video_fps;
    info.video_profile.bitrate = cfg->auto_bitrate
        ? quality_start(cfg->video_height, cfg->auto_next_kbps, cfg->internet_once ? 0 : cfg->auto_sample_time, time(NULL))
        : cfg->video_bitrate;

    info.video_profile.codec = requested_codec;
    info.packet_loss_max = cfg->packet_loss_max;
    info.takion_version = (uint8_t)cfg->takion_version;

    // DualSense mode only with a DualSense whose output reports work: the PS5 then sends
    // haptics as audio instead of rumble events.
    info.enable_dualsense = cfg->enable_dualsense && input_has_dualsense_output(input_ctx);
    app_log("[APP] DualSense mode: %s\n", info.enable_dualsense ? "on" :
            cfg->enable_dualsense ? "off (no DualSense with Bluetooth output)" : "off (config)");
    apply_controller(input_ctx, cfg);
    input_set_bt_haptics(input_ctx, info.enable_dualsense && cfg->dualsense_haptics);
    if (info.enable_dualsense && cfg->dualsense_mic)
        g_mic = mic_new(input_ctx, chiaki_log, cfg->dualsense_mic_unmuted);
    app_log("[APP] DualSense mic: %s\n", g_mic ? "on (mic button unmutes)" :
            info.enable_dualsense && cfg->dualsense_mic ? "off (init failed)" : "off");

    // ── Session / reconnect loop ──────────────────────────────────────────────
    UserAction user = USER_NONE;
    int failures = 0;      // attempts in a row that ended before the stream connected
    bool lost = false;     // a stream was lost: later attempts are reconnects
    for (int attempt = 1; ; attempt++)
    {
        char detail[128];
        snprintf(detail, sizeof(detail), "Attempt %d of %d - press BACK to cancel",
                 failures + 1, RECONNECT_MAX_ATTEMPTS);
        const char *title = lost ? "Reconnecting" : "Connecting";
        app_log_always("[APP] Session attempt %d (%s %d of %d)\n", attempt,
                       lost ? "reconnect" : "connect", failures + 1, RECONNECT_MAX_ATTEMPTS);

        input_set_menu_keys(input_ctx, true);
        app_log_always("[VIDEO] %s request %u kbps\n", cfg->auto_bitrate ? "Auto" : "Manual",
                       info.video_profile.bitrate);
        SessionResult res = run_session(cfg, &info, chiaki_log, input_ctx, stats_overlay,
                                        title, lost ? title : "Starting stream",
                                        failures || lost ? detail : "Please wait", config_path);
        if (res.internet_error) SDL_strlcpy(notice, res.internet_error, notice_size);
        if (cfg->auto_bitrate && res.connected) {
            QualityReading q = quality_read();
            if (q.samples) {
                if (!cfg->internet_once) {
                    cfg->auto_next_kbps = q.next_kbps;
                    cfg->auto_sample_time = time(NULL);
                }
                info.video_profile.bitrate = q.next_kbps;
                app_log_always("[VIDEO] Auto next request %d kbps after %u samples\n", q.next_kbps, q.samples);
            }
        }
        if (res.user != USER_NONE)
        {
            user = res.user;
            break;
        }

        if (res.retry_sdr && !g_ps5_sleeping && info.video_profile.codec == CHIAKI_CODEC_H265_HDR) {
            info.video_profile.codec = CHIAKI_CODEC_H265;
            lost |= res.connected;
            app_log_always("[VIDEO] HDR unavailable, retrying once in SDR\n");
            input_set_menu_keys(input_ctx, true);
            user = wait_with_status(1800, "Switching to SDR", "HDR unavailable • Back to cancel");
            if (user != USER_NONE) break;
            continue;
        }

        const char *final = quit_reason_final(res.reason, g_quit_reason_str);
        // After our own stream was lost the console holds that session for a while
        // and answers "in use"; retry it like a network error.
        if (lost && res.reason == CHIAKI_QUIT_REASON_SESSION_REQUEST_RP_IN_USE)
            final = NULL;
        if (final)
        {
            app_log_always("[APP] Session ended: %s\n", final);
            snprintf(notice, notice_size, "%s", final);
            break;
        }

        if (res.connected)
        {
            lost = true;
            failures = 0;
        }
        else if (++failures >= RECONNECT_MAX_ATTEMPTS)
        {
            app_log_always("[APP] Giving up after %d attempts (last reason %s)\n",
                           failures, chiaki_quit_reason_string(res.reason));
            snprintf(notice, notice_size, "Could not %s (%s).",
                     lost ? "reconnect" : "connect", chiaki_quit_reason_string(res.reason));
            break;
        }

        int idx = failures ? failures - 1 : 0;
        Uint32 delay = reconnect_backoff_ms[idx < 4 ? idx : 3];
        app_log_always("[APP] Session ended (%s) — retrying in %u ms\n",
                       chiaki_quit_reason_string(res.reason), (unsigned)delay);
        snprintf(detail, sizeof(detail), "Retrying in %u s - press BACK to cancel",
                 (unsigned)(delay / 1000));
        input_set_menu_keys(input_ctx, true);
        user = wait_with_status(delay, lost ? "Disconnected" : "Could not connect", detail);
        if (user != USER_NONE)
            break;
    }

    if (!cfg->internet_once && cfg->auto_bitrate && cfg->auto_sample_time > 0) {
        struct json_object *root = json_object_from_file(config_path);
        if (root && json_object_get_boolean(json_object_object_get(root, "auto_bitrate")) &&
            json_object_get_int(json_object_object_get(root, "video_height")) == cfg->video_height) {
            json_object_object_add(root, "auto_next_kbps", json_object_new_int(cfg->auto_next_kbps));
            json_object_object_add(root, "auto_sample_time", json_object_new_int64(cfg->auto_sample_time));
            if (config_save(config_path, root))
                app_log_always("[VIDEO] Could not save Auto estimate\n");
        }
        json_object_put(root);
    }
    input_set_menu_keys(input_ctx, false);
    mic_free(g_mic);
    g_mic = NULL;
    return user == USER_EXIT ? USER_EXIT : USER_CANCEL;
}

// ── Main ──────────────────────────────────────────────────────────────────────

int main(int argc, char *argv[])
{
    // Disable core dumps — a crashing 1080p stream process can produce a
    // 400MB core file and quickly fill the TV's limited storage.
    { struct rlimit rl = {0, 0}; setrlimit(RLIMIT_CORE, &rl); }

    /* ===== REQUIRED WEBOS SS4S ENV SETUP ===== */
    chdir("/media/developer/apps/usr/palm/applications/org.homebrew.chiaki");
    setenv("SS4S_CONFIG_FILE", "./lib/ss4s_modules.ini", 1);
    // SS4S_MODULE is set after config load — auto-detection picks ndl-webos4 or ndl-webos5.
    setenv("SS4S_APP_ID",      "org.homebrew.chiaki",    1);
    /* ========================================= */

    // Open log unconditionally first — once cfg is loaded we'll close it
    // if logging=false. This lets us capture any early startup errors.
    // The log can hold session details: owner-only, also when an older run left it readable.
    g_log_file = open_private_log(LOG_PATH);
    if (!g_log_file)
        g_log_file = open_private_log("/tmp/chiaki-debug.log");

    // Stamp each launch clearly so we can count restarts in the log.
    {
        time_t t = time(NULL);
        char tbuf[64];
        strftime(tbuf, sizeof(tbuf), "%Y-%m-%d %H:%M:%S", localtime(&t));
        app_log("\n\n========== NEW LAUNCH %s ==========\n", tbuf);
    }

    app_log("[APP] SS4S_MODULE=%s\n",      getenv("SS4S_MODULE"));
    app_log("[APP] SS4S_CONFIG_FILE=%s\n", getenv("SS4S_CONFIG_FILE"));
    app_log("[APP] SS4S_APP_ID=%s\n",      getenv("SS4S_APP_ID"));

    const char *config_path = CONFIG_PATH;
    if (argc > 1 && argv[1][0] != '{' && argv[1][0] != '\0')
        config_path = argv[1];

    app_log("[APP] config_path = %s\n", config_path);

    signal(SIGINT,  sig_handler);
    signal(SIGTERM, sig_handler);


    // ── Load config ──────────────────────────────────────────────────────────
    AppConfig cfg;
    if (config_load(&cfg, config_path) != 0)
    {
        app_log("[APP] Failed to load config from %s\n", config_path);
        return 1;
    }
    // Honour log_level=0 (off): close the log file we opened early for startup errors.
    g_log_level = cfg.log_level;
    if (!cfg.log_level && g_log_file) {
        fclose(g_log_file);
        g_log_file = NULL;
    }

    app_log_always("[APP] Connecting  ps5=%d  %dx%d@%dfps\n",
            cfg.ps5, cfg.video_width, cfg.video_height, cfg.video_fps);

    // ── SS4S module auto-detection ───────────────────────────────────────────
    // If config says "auto" (the default), detect the webOS version now and
    // replace with the appropriate module name before anything touches SS4S.
    if (cfg.ss4s_module && strcmp(cfg.ss4s_module, "auto") == 0) {
        free(cfg.ss4s_module);
        cfg.ss4s_module = strdup(detect_webos_ss4s_module());
    }
    // SS4S reads SS4S_MODULE from the environment internally — keep it in sync.
    setenv("SS4S_MODULE", cfg.ss4s_module, 1);
    app_log_always("[APP] SS4S module: %s\n", cfg.ss4s_module);

    // ── SSL / cURL init ──────────────────────────────────────────────────────
    curl_global_init(CURL_GLOBAL_DEFAULT);
    setup_ssl_ca_bundle();

    // ── SDL2 init ────────────────────────────────────────────────────────────
    // We use direct evdev + EVIOCGRAB for the gamepad (in input.c), so we
    // do NOT need SDL_INIT_GAMECONTROLLER.  The grab at the kernel level
    // prevents webOS from seeing B→Back / A→OK / Guide→Home at all.
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO) < 0)
    {
        app_log("[APP] SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }

    // NDL renders video on a hardware plane BELOW the app's GL surface.
    // To make the video visible we need our GL surface to be transparent.
    //
    // Strategy:
    //   1. Request an EGL surface with an 8-bit alpha channel BEFORE creating
    //      the window, so the webOS compositor allocates a compositable surface.
    //   2. Create a fullscreen OpenGL window (not SOFTWARE — that's always
    //      opaque on webOS because there is no compositor blending path).
    //   3. Each frame: clear to RGBA(0,0,0,0) and call SDL_RenderPresent so
    //      the compositor sees fresh transparent frames and keeps the app alive.
    //
    // Do NOT call SDL_HideWindow — webOS kills hidden-window processes.
    // Do NOT use SDL_RENDERER_SOFTWARE — can't composite-transparent on webOS.
    SDL_GL_SetAttribute(SDL_GL_ALPHA_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_RED_SIZE,   8);
    SDL_GL_SetAttribute(SDL_GL_GREEN_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_BLUE_SIZE,  8);

    g_window = SDL_CreateWindow(
        "Chiaki",
        SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
        1920, 1080,
        SDL_WINDOW_OPENGL | SDL_WINDOW_FULLSCREEN_DESKTOP | SDL_WINDOW_SHOWN);

    if (!g_window)
    {
        // Fallback: try without FULLSCREEN_DESKTOP in case the webOS SDL
        // build doesn't support that flag in combination with OpenGL.
        app_log("[APP] Fullscreen+GL window failed (%s), trying borderless\n",
                SDL_GetError());
        g_window = SDL_CreateWindow(
            "Chiaki",
            SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
            1920, 1080,
            SDL_WINDOW_OPENGL | SDL_WINDOW_BORDERLESS | SDL_WINDOW_SHOWN);
    }

    if (!g_window)
    {
        app_log("[APP] SDL_CreateWindow failed: %s\n", SDL_GetError());
        SDL_Quit();
        return 1;
    }
    app_log("[APP] SDL window created OK\n");

    // We don't need SDL_SetWindowGrab for the gamepad because we use EVIOCGRAB
    // directly on the evdev fd in input.c.  Window grab is still useful to keep
    // the webOS compositor from stealing keyboard focus from the TV remote path.
    SDL_SetWindowGrab(g_window, SDL_TRUE);

    // Accelerated renderer — uses OpenGL ES on webOS, which respects the
    // EGL surface alpha channel we requested above.
    g_renderer = SDL_CreateRenderer(g_window, -1, SDL_RENDERER_ACCELERATED);
    if (!g_renderer)
    {
        app_log("[APP] Accelerated renderer failed (%s), trying software\n",
                SDL_GetError());
        g_renderer = SDL_CreateRenderer(g_window, -1, SDL_RENDERER_SOFTWARE);
    }
    if (!g_renderer)
    {
        app_log("[APP] SDL_CreateRenderer failed: %s\n", SDL_GetError());
        SDL_DestroyWindow(g_window);
        SDL_Quit();
        return 1;
    }

    // Clear to fully transparent black immediately so the NDL plane is
    // visible as soon as the first frame is presented.
    SDL_SetRenderDrawBlendMode(g_renderer, SDL_BLENDMODE_NONE);
    SDL_SetRenderDrawColor(g_renderer, 0, 0, 0, 0);
    SDL_RenderClear(g_renderer);
    SDL_RenderPresent(g_renderer);

    SDL_ShowCursor(SDL_DISABLE);

    // ── Stats overlay state (toggled at runtime) ─────────────────────────────
    StatsOverlay stats_overlay;
    stats_overlay_init(&stats_overlay);


    // ── Chiaki logging ───────────────────────────────────────────────────────
    // Pass the configured bitmask so chiaki-ng itself filters at the source.
    ChiakiLog chiaki_log;
    chiaki_log_init(&chiaki_log, cfg.log_level, log_cb, NULL);

    // ── Launcher UI and streams ──────────────────────────────────────────────
    // The launcher is shown on every launch and again whenever a stream ends
    // without the user closing the app, so Connect works without a restart.
    char notice[192] = "";
    bool ss4s_ready = false;
    InputContext *input_ctx = input_init();
    g_input_ctx = input_ctx;
    while (!g_should_exit)
    {
        app_log("[APP] Showing launcher UI\n");
        SDL_SetRenderDrawColor(g_renderer, 0, 0, 0, 255);  // opaque for UI
        SDL_RenderClear(g_renderer);
        SDL_RenderPresent(g_renderer);
        SDL_SetWindowSize(g_window, cfg.video_width, cfg.video_height);
        SDL_RenderSetLogicalSize(g_renderer, 1920, 1080);
        input_set_menu_keys(input_ctx, true);
        UIResult ui_result = ui_run_registration(g_renderer, &cfg, config_path, &chiaki_log,
                                                 notice[0] ? notice : NULL);
        input_set_menu_keys(input_ctx, false);

        // Back to transparent so NDL plane shows through during stream
        SDL_SetRenderDrawBlendMode(g_renderer, SDL_BLENDMODE_NONE);
        SDL_SetRenderDrawColor(g_renderer, 0, 0, 0, 0);
        SDL_RenderClear(g_renderer);
        SDL_RenderPresent(g_renderer);

        if (ui_result != UI_RESULT_CONNECT)
        {
            app_log("[APP] Launcher dismissed\n");
            break;
        }

        if (g_should_exit)
            break;

        // ── SS4S init ─────────────────────────────────────────────────────────
        if (!ss4s_ready)
        {
            app_log("[APP] Initialising SS4S (module: %s)\n", cfg.ss4s_module);
            SS4S_Config ss4s_cfg = {
                .audioDriver = cfg.ss4s_module,
                .videoDriver = cfg.ss4s_module,
            };
            SS4S_Init(argc, argv, &ss4s_cfg);
            SS4S_PostInit(argc, argv);
            ss4s_ready = true;
        }
        if (!input_ctx)
        {
            input_ctx = input_init();
            g_input_ctx = input_ctx;
        }

        app_log_always("[APP] Profile %d of %d\n", cfg.profile + 1, cfg.profile_count);
        if (run_stream(&cfg, &chiaki_log, input_ctx, &stats_overlay, notice, sizeof(notice), config_path) == USER_EXIT)
            break;
    }

    g_input_ctx = NULL;
    input_fini(input_ctx);
    if (ss4s_ready)
        SS4S_Quit();

    paint_free();
    SDL_DestroyRenderer(g_renderer);
    SDL_DestroyWindow(g_window);
    SDL_Quit();

    config_free(&cfg);
    curl_global_cleanup();
    if (g_log_file) fclose(g_log_file);
    return 0;
}
