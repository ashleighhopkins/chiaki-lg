#include "library_private.h"
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <time.h>
#include <stdint.h>

// This key belongs to one app installation. Replacing a lost key would leave
// every other profile unreadable, so only a new phone approval can create it.
static bool load_key(const char *config, unsigned char key[32], bool create)
{
    char directory[1100];
    if (snprintf(directory, sizeof(directory), "%s.private", config) >= (int)sizeof(directory))
        return false;
    if (create && mkdir(directory, 0700) != 0 && errno != EEXIST)
        return false;
    int dir = open(directory, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dir < 0)
        return false;
    struct stat st;
    bool ok = false;
    if (fstat(dir, &st) || st.st_uid != geteuid() || fchmod(dir, 0700) || fstat(dir, &st) ||
        (st.st_mode & 0777) != 0700)
        goto out;
    int fd = openat(dir, "key", O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0 && errno == ENOENT && create) {
        if (RAND_bytes(key, 32) != 1)
            goto out;
        fd = openat(dir, "key", O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (fd < 0)
            goto out;
        ok = !fchmod(fd, 0600) && !fstat(fd, &st) && (st.st_mode & 0777) == 0600 &&
             write(fd, key, 32) == 32 && !fsync(fd);
        if (close(fd))
            ok = false;
        if (!ok)
            unlinkat(dir, "key", 0);
    } else if (fd >= 0) {
        ok = !fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_uid == geteuid() && st.st_nlink == 1 &&
             st.st_size == 32 && !fchmod(fd, 0600) && !fstat(fd, &st) && (st.st_mode & 0777) == 0600 &&
             read(fd, key, 32) == 32;
        close(fd);
    }
out:
    close(dir);
    return ok;
}

enum {
    NONCE = 12,
    TAG = 16,
    HEAD = NONCE + TAG,
    MAX_PLAIN = 22000,
    MAX_TEXT = 4 * ((MAX_PLAIN + HEAD + 2) / 3) + 1
};
typedef struct {
    unsigned char key[32], plain[MAX_PLAIN], packet[MAX_PLAIN + HEAD + 4], text[MAX_TEXT];
} Envelope;

static bool crypt_session(Worker *w, json_object *profile, bool seal)
{
    if (!profile || !w->account[0] || strcmp(field(profile, "psn_account_id"), w->account))
        return false;
    bool ok = false;
    Envelope *e = calloc(1, sizeof(*e));
    EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
    if (!e || !ctx || !load_key(w->path, e->key, seal && w->remote[0]))
        goto end;
    char until[32] = {0};
    char *parts[] = {w->device, w->session, w->refresh, w->access, until};
    const size_t sizes[] = {sizeof(w->device), sizeof(w->session), sizeof(w->refresh),
                            sizeof(w->access), sizeof(until)};
    int len = 0, n = 0;
    if (seal) {
        if (!w->device[0] || !w->session[0] || RAND_bytes(e->packet, NONCE) != 1)
            goto end;
        int left = (Sint32)(w->expires - SDL_GetTicks()) / 1000;
        snprintf(until, sizeof(until), "%lld", (long long)time(NULL) + SDL_max(0, left));
        for (size_t i = 0; i < SDL_arraysize(parts); i++) {
            size_t size = strlen(parts[i]) + 1;
            if (size > sizes[i] || size > (size_t)(MAX_PLAIN - len))
                goto end;
            memcpy(e->plain + len, parts[i], size);
            len += size;
        }
    } else {
        const char *encoded = field(profile, "psn_session_v1");
        size_t size = strlen(encoded);
        if (size < 4 || size >= MAX_TEXT || size % 4)
            goto end;
        len = EVP_DecodeBlock(e->packet, (const unsigned char *)encoded, size);
        len -= HEAD + (encoded[size - 1] == '=') + (encoded[size - 2] == '=');
        if (len < 1 || len > MAX_PLAIN)
            goto end;
    }
    unsigned char *src = seal ? e->plain : e->packet + HEAD;
    unsigned char *dst = seal ? e->packet + HEAD : e->plain;
    if (EVP_CipherInit_ex(ctx, EVP_aes_256_gcm(), NULL, e->key, e->packet, seal) != 1 ||
        EVP_CipherUpdate(ctx, NULL, &n, (unsigned char *)w->account, strlen(w->account)) != 1 ||
        EVP_CipherUpdate(ctx, dst, &n, src, len) != 1 || n != len)
        goto end;
    if (!seal && EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_TAG, TAG, e->packet + NONCE) != 1)
        goto end;
    unsigned char tail[EVP_MAX_BLOCK_LENGTH];
    if (EVP_CipherFinal_ex(ctx, tail, &n) != 1 || n != 0)
        goto end;
    if (seal) {
        if (EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_GET_TAG, TAG, e->packet + NONCE) != 1)
            goto end;
        int count = EVP_EncodeBlock(e->text, e->packet, HEAD + len);
        if (count <= 0)
            goto end;
        json_object *value = json_object_new_string_len((char *)e->text, count);
        if (!value || json_object_object_add(profile, "psn_session_v1", value))
            goto end;
    } else {
        size_t offsets[5], pos = 0;
        for (size_t i = 0; i < SDL_arraysize(parts); i++) {
            offsets[i] = pos;
            unsigned char *zero = memchr(e->plain + pos, 0, len - pos);
            if (!zero || zero - e->plain - pos >= sizes[i])
                goto end;
            pos = zero - e->plain + 1;
        }
        if (pos != (size_t)len || !e->plain[0] || !e->plain[offsets[1]])
            goto end;
        for (size_t i = 0; i < SDL_arraysize(parts); i++)
            SDL_strlcpy(parts[i], (char *)e->plain + offsets[i], sizes[i]);
        int64_t expires = strtoll(until, NULL, 10), now = time(NULL);
        w->expires =
            SDL_GetTicks() + (expires > now && expires <= now + 86400 ? (expires - now) * 1000 : 0);
    }
    ok = true;
end:
    EVP_CIPHER_CTX_free(ctx);
    if (e) {
        OPENSSL_cleanse(e, sizeof(*e));
        free(e);
    }
    return ok;
}

bool seal_session(Worker *w, json_object *profile)
{
    return crypt_session(w, profile, true);
}
bool restore_session(Worker *w, json_object *profile)
{
    return crypt_session(w, profile, false);
}
