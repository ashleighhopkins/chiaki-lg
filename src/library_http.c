#include "library_private.h"

static size_t receive(char *p, size_t size, size_t n, void *ctx)
{
    Response *res = ctx;
    n *= size;
    if (n > 4194304 - res->size)
        return 0;
    char *buf = realloc(res->data, res->size + n + 1);
    if (!buf)
        return 0;
    res->data = buf;
    memcpy(buf + res->size, p, n);
    res->size += n;
    buf[res->size] = 0;
    return n;
}
static size_t header(char *p, size_t size, size_t n, void *ctx)
{
    Response *res = ctx;
    n *= size;
    char *colon = memchr(p, ':', n);
    if (!colon)
        return n;
    size_t len = colon - p;
    char *v = colon + 1, *end = p + n;
    while (v < end && (*v == ' ' || *v == '\t'))
        v++;
    while (end > v && (end[-1] == '\r' || end[-1] == '\n'))
        end--;
    size_t k = end - v;
    static const char frequency[] = "x-psn-can-frequency-control";
    if (len == sizeof(frequency) - 1 && !strncasecmp(p, frequency, len) && k && k <= 9) {
        unsigned seconds = 0;
        for (; v < end; ++v) {
            if (*v < '0' || *v > '9')
                return n;
            seconds = seconds * 10 + (*v - '0');
        }
        if (seconds)
            res->delay_ms = SDL_min(seconds, 10u) * 1000;
    }
    return n;
}
static int progress(void *p, curl_off_t a, curl_off_t b, curl_off_t c, curl_off_t d)
{
    (void)a;
    (void)b;
    (void)c;
    (void)d;
    return stopped(p);
}
void discard(Response *res)
{
    if (res->data) {
        OPENSSL_cleanse(res->data, res->size);
        free(res->data);
    }
    OPENSSL_cleanse(res, sizeof(*res));
}

Response library_http(Worker *w, const char *url, const char *body, const char *bearer)
{
    Response res = {0};
    if (stopped(w) || strncmp(url, "https://", 8))
        return res;
    long timeout = w->command_deadline ? (Sint32)(w->command_deadline - SDL_GetTicks()) : 10000;
    if (timeout <= 0)
        return res;
    CURL *c = curl_easy_init();
    if (!c)
        return res;
    struct curl_slist *headers = NULL;
    if (strstr(url, "/api/graphql/")) {
        headers = curl_slist_append(headers, "x-psn-store-locale-override: en-GB");
        headers = curl_slist_append(headers, "Content-Type: application/json");
        headers = curl_slist_append(headers, "Accept: application/json");
    }
    if (body && *body == '{')
        headers = curl_slist_append(headers, "Content-Type: application/json");
    if (!strncmp(url, NAV, strlen(NAV)))
        headers = curl_slist_append(headers, "X-Psn-Can-Mobile-App-Type: PSAPP");
    if (bearer) {
        headers = curl_slist_append(headers, "Accept: application/json");
        if (strpbrk(bearer, "\r\n"))
            goto out;
        curl_easy_setopt(c, CURLOPT_HTTPAUTH, CURLAUTH_BEARER);
        curl_easy_setopt(c, CURLOPT_XOAUTH2_BEARER, bearer);
    }
    if (body)
        curl_easy_setopt(c, CURLOPT_POSTFIELDS, body);
    curl_easy_setopt(c, CURLOPT_URL, url);
    curl_easy_setopt(c, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(c, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(c, CURLOPT_SSL_VERIFYHOST, 2L);
    if (getenv("CURL_CA_BUNDLE"))
        curl_easy_setopt(c, CURLOPT_CAINFO, getenv("CURL_CA_BUNDLE"));
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT_MS, 3500L);
    curl_easy_setopt(c, CURLOPT_TIMEOUT_MS, timeout);
    curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION, progress);
    curl_easy_setopt(c, CURLOPT_XFERINFODATA, w);
    curl_easy_setopt(c, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(c, CURLOPT_HEADERFUNCTION, header);
    curl_easy_setopt(c, CURLOPT_HEADERDATA, &res);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, receive);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &res);
    CURLM *multi = curl_multi_init();
    if (!multi)
        goto out;
    if (curl_multi_add_handle(multi, c) == CURLM_OK) {
        int active = 1;
        while (active && !stopped(w)) {
            if (curl_multi_perform(multi, &active) != CURLM_OK)
                break;
            if (active && curl_multi_poll(multi, NULL, 0, 40, NULL) != CURLM_OK)
                break;
        }
        int left;
        CURLMsg *msg = curl_multi_info_read(multi, &left);
        if (msg && msg->msg == CURLMSG_DONE && msg->data.result == CURLE_OK)
            curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &res.status);
        else
            discard(&res);
        curl_multi_remove_handle(multi, c);
    }
    curl_multi_cleanup(multi);
out:
    curl_slist_free_all(headers);
    curl_easy_cleanup(c);
    return res;
}
