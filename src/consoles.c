#include "consoles.h"
#include "config.h"
#include <arpa/inet.h>
#include <ctype.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#define INACTIVE "inactive_consoles"

// Profile zero is embedded in the console. Other profiles move intact.
// Everything else at the root is a global preference, including future keys.
static const char *const fields[] = {
    "host", "ps5", "ps5_mac", "console_name", "console_duid",
    "name", "psn_account_id", "registered_key", "rp_key", "rp_key_type",
    "psn_refresh_token", "psn_session_v1", "library_token", "library_access",
    "library_until", "profiles", "last_profile", "last_account",
    "auto_next_kbps", "auto_sample_time", NULL
};

static const char *text(json_object *obj, const char *key)
{
    json_object *v = json_object_object_get(obj, key);
    return json_object_is_type(v, json_type_string) ? json_object_get_string(v) : "";
}

static bool put(json_object *obj, const char *key, json_object *value)
{
    if (!value) return false;
    if (!json_object_object_add(obj, key, value)) return true;
    json_object_put(value);
    return false;
}

static size_t length(json_object *a)
{
    return a ? json_object_array_length(a) : 0;
}

static bool valid_console(json_object *obj)
{
    if (!json_object_is_type(obj, json_type_object)) return false;
    json_object *list = NULL;
    if (!json_object_object_get_ex(obj, "profiles", &list)) return true;
    if (!json_object_is_type(list, json_type_array)) return false;
    for (size_t i = 0; i < length(list); ++i)
        if (!json_object_is_type(json_object_array_get_idx(list, i), json_type_object)) return false;
    return true;
}

static json_object *load(const char *path, struct stat *original)
{
    if (!path) return NULL;
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return NULL;
    json_object *root = NULL;
    if (!fstat(fd, original) && S_ISREG(original->st_mode)) root = json_object_from_fd(fd);
    close(fd);
    json_object *list = NULL;
    if (!valid_console(root)) goto invalid;
    if (json_object_object_get_ex(root, INACTIVE, &list)) {
        if (!json_object_is_type(list, json_type_array)) goto invalid;
        for (size_t i = 0; i < length(list); ++i) {
            json_object *item = json_object_array_get_idx(list, i);
            if (!valid_console(item)) goto invalid;
            // Never discard unknown data from a newer version during promotion.
            json_object_object_foreach(item, key, value) {
                (void)value;
                int j = 0;
                while (fields[j] && strcmp(fields[j], key)) ++j;
                if (!fields[j]) goto invalid;
            }
        }
    }
    return root;
invalid:
    json_object_put(root);
    return NULL;
}

static bool save(const char *path, json_object *root, const struct stat *original)
{
    // config_save commits via a private fsynced file and rename. Reject stale
    // snapshots if another writer already replaced the config during this edit.
    struct stat now;
    return !lstat(path, &now) && now.st_dev == original->st_dev && now.st_ino == original->st_ino &&
           now.st_size == original->st_size && now.st_mtime == original->st_mtime &&
           !config_save(path, root);
}

static bool has_registration(json_object *obj)
{
    return *text(obj, "psn_account_id") || *text(obj, "registered_key") || *text(obj, "rp_key") ||
           *text(obj, "psn_refresh_token") || *text(obj, "psn_session_v1") ||
           *text(obj, "library_token") || *text(obj, "library_access") ||
           length(json_object_object_get(obj, "profiles"));
}

// Swap only known console fields. For a new console append the outgoing
// registration. All edits are on an unpublished tree, discarded on any error.
static bool promote(json_object *root, int index)
{
    json_object *list = json_object_object_get(root, INACTIVE);
    if (index >= 0 && (size_t)index >= length(list)) return false;
    json_object *next = index < 0 ? NULL : json_object_array_get_idx(list, index);
    bool keep = has_registration(root);
    json_object *old = json_object_new_object();
    if (!old) return false;
    for (int i = 0; fields[i]; ++i) {
        const char *key = fields[i];
        json_object *v = NULL;
        if (keep && json_object_object_get_ex(root, key, &v) &&
            !put(old, key, json_object_get(v))) goto fail;
        json_object_object_del(root, key);
        if (next && json_object_object_get_ex(next, key, &v) &&
            !put(root, key, json_object_get(v))) goto fail;
    }
    if (!keep) {
        json_object_put(old);
        return !next || !json_object_array_del_idx(list, index, 1);
    }
    if (!list) {
        list = json_object_new_array();
        if (!put(root, INACTIVE, list)) goto fail;
    }
    if (next ? json_object_array_put_idx(list, index, old) : json_object_array_add(list, old)) goto fail;
    return true;
fail:
    json_object_put(old);
    return false;
}

bool consoles_switch(const char *path, int index)
{
    struct stat original;
    if (index < 0) return false;
    json_object *root = load(path, &original);
    bool ok = root && promote(root, index) && save(path, root, &original);
    json_object_put(root);
    return ok;
}

static const char *friendly(const char *name)
{
    // Manual and imported consoles may have no nickname. Never substitute an
    // address, DUID or account number for a missing human-readable label.
    int hex = 0, dots = 0;
    if (!name) return "";
    for (const unsigned char *s = (const unsigned char *)name; *s; ++s) {
        if (iscntrl(*s) || *s == ':' || (*s == '.' && ++dots >= 3)) return "";
        if (isxdigit(*s)) {
            if (++hex >= 12) return "";
        } else if (*s != '-') hex = 0;
    }
    return name;
}

int consoles_list(const char *path, char names[][128], int capacity)
{
    if (!names || capacity <= 0) return 0;
    struct stat original;
    json_object *root = load(path, &original);
    if (!root) return 0;
    json_object *list = json_object_object_get(root, INACTIVE);
    int count = 0;
    while (count < capacity && (size_t)count < length(list)) {
        json_object *item = json_object_array_get_idx(list, count);
        const char *name = friendly(text(item, "console_name"));
        json_object *type = json_object_object_get(item, "ps5");
        const char *model = !type || json_object_get_boolean(type) ? "PS5" : "PS4";
        if (*name) snprintf(names[count], 128, "%s  ·  %s", model, name);
        else snprintf(names[count], 128, "%s  ·  Saved console %d", model, count + 1);
        ++count;
    }
    json_object_put(root);
    return count;
}

static bool activate(json_object *root, const PairingHost *host)
{
    // An address can be reassigned. No MAC (legacy import) means no match.
    json_object *list = json_object_object_get(root, INACTIVE);
    int match = -2;
    for (int i = -1; i < (int)length(list); ++i) {
        json_object *obj = i < 0 ? root : json_object_array_get_idx(list, i);
        if (strcasecmp(host->mac, text(obj, "ps5_mac"))) continue;
        json_object *type = json_object_object_get(obj, "ps5");
        if (match != -2 || (type && !!json_object_get_boolean(type) != host->ps5)) return false;
        match = i;
    }
    if (match != -1 && !promote(root, match == -2 ? -1 : match)) return false;
    const char *name = friendly(host->name);
    return put(root, "host", json_object_new_string(host->host)) &&
           put(root, "ps5", json_object_new_boolean(host->ps5)) &&
           put(root, "ps5_mac", json_object_new_string(host->mac)) &&
           (!*name || put(root, "console_name", json_object_new_string(name)));
}

static json_object *select_user(json_object *root, const char *account, int *index)
{
    json_object *list = json_object_object_get(root, "profiles");
    json_object *found = NULL;
    for (int i = 0; i <= (int)length(list); ++i) {
        json_object *entry = i ? json_object_array_get_idx(list, i - 1) : root;
        if (strcmp(text(entry, "psn_account_id"), account)) continue;
        if (found) return NULL;
        found = entry;
        *index = i;
    }
    if (found) return found;
    if (!has_registration(root)) { *index = 0; return root; }
    if (!list) {
        list = json_object_new_array();
        if (!put(root, "profiles", list)) return NULL;
    }
    json_object *entry = json_object_new_object();
    if (!entry || json_object_array_add(list, entry)) {
        json_object_put(entry);
        return NULL;
    }
    *index = (int)length(list);
    return entry;
}

static bool update_session(json_object *user, json_object *session, const char *account)
{
    if (!session) return true;
    if (!json_object_is_type(session, json_type_object)) return false;
    const char *owner = text(session, "psn_account_id");
    if (*owner && strcmp(owner, account)) return false;
    const char *sealed = text(session, "psn_session_v1");
    const char *token = text(session, "psn_refresh_token");
    if (*sealed) {
        json_object_object_del(user, "library_token");
        json_object_object_del(user, "library_access");
        json_object_object_del(user, "library_until");
        if (!put(user, "psn_session_v1", json_object_new_string(sealed))) return false;
    }
    return !*token || put(user, "psn_refresh_token", json_object_new_string(token));
}

// Only canonical padded encodings of 8-byte account IDs and 16-byte keys.
// Reject incomplete data before replacing any stored registration.
static bool encoded(const char *s, size_t bytes)
{
    static const char alphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t n = bytes == 8 ? 11 : 22;
    if (!s || strnlen(s, bytes == 8 ? 13 : 25) != (bytes == 8 ? 12u : 24u) ||
        strspn(s, alphabet) != n || strcmp(s + n, bytes == 8 ? "=" : "==")) return false;
    size_t last = (size_t)(strchr(alphabet, s[n - 1]) - alphabet);
    return !(last & (bytes == 8 ? 3 : 15)) && strspn(s, "A") != n;
}

bool consoles_pair(const char *path, const PairingResult *r, const char *account,
                   const char *online_name, json_object *session_fields)
{
    struct in_addr ip;
    if (!r || !encoded(account, 8) ||
        !encoded(r->registered_key_b64, 16) || !encoded(r->rp_key_b64, 16) ||
        !memchr(r->console.name, 0, sizeof(r->console.name)) ||
        !memchr(r->console.host, 0, sizeof(r->console.host)) ||
        inet_pton(AF_INET, r->console.host, &ip) != 1 ||
        strnlen(r->console.mac, 18) != 17 || !strcmp(r->console.mac, "00:00:00:00:00:00")) return false;
    unsigned first = ntohl(ip.s_addr) >> 24;
    if (!first || first == 127 || first >= 224) return false;
    for (int i = 0; i < 17; ++i)
        if (i % 3 == 2 ? r->console.mac[i] != ':' : !isxdigit((unsigned char)r->console.mac[i])) return false;
    struct stat original;
    json_object *root = load(path, &original);
    int index = 0;
    json_object *user = root && activate(root, &r->console) ? select_user(root, account, &index) : NULL;
    bool ok = user && update_session(user, session_fields, account) &&
        (!online_name || !*online_name || put(user, "name", json_object_new_string(online_name))) &&
        put(user, "psn_account_id", json_object_new_string(account)) &&
        put(user, "registered_key", json_object_new_string(r->registered_key_b64)) &&
        put(user, "rp_key", json_object_new_string(r->rp_key_b64)) &&
        put(user, "rp_key_type", json_object_new_int(r->rp_key_type)) &&
        put(root, "last_profile", json_object_new_int(index)) &&
        put(root, "last_account", json_object_new_string(account)) &&
        save(path, root, &original);
    json_object_put(root);
    return ok;
}
