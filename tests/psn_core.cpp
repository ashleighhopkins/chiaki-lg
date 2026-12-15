#include "../src/psn_core.cpp"
#include <cassert>
#include <sys/stat.h>
#include <unistd.h>
#include <string>
#include <vector>

static int codes = 0;
void report(Worker *w, const char *msg, const char *code)
{
    if (*code) {
        assert(std::string_view(code).starts_with(
            "https://id.sonyentertainmentnetwork.com/id/PSsignin/?"));
        codes++;
    }
    COPY(w->message, msg);
    COPY(w->code, code);
}

class Fixture final : public HttpProvider
{
  public:
#include "qr_fixture.inc"
    int tickets = 0, polls = 0, grants = 0;
    bool decline = false, limited = false;
    int refresh_status = 200;
    auto perform(const HttpRequest &req, const StopToken &)
        -> Expected<HttpResponse, HttpError> override
    {
        HttpResponse r;
        auto url = req.url.view();
        r.status_code = 200;
        if (url == page_url)
            r.body.assign(page);
        else if (url == bundle_url)
            r.body.assign(bundle);
        else if (url == "https://auth.api.sonyentertainmentnetwork.com/2.0/oauth/token")
            r.body.assign(
                R"({"access_token":"sample-access","refresh_token":"sample-new","expires_in":3600,"token_type":"bearer"})");
        else if (url == ticket_url) {
            tickets++;
            r.status_code = 201;
            r.headers.push_back({"X-Psn-Correlation-Id", SecretString{"fixture"}});
            r.body.assign(
                R"({"authentication_ticket":"fixture","user_code":"000000","expires_in":60,"interval":1})");
        } else if (url == poll_url) {
            polls++;
            if (decline) {
                r.status_code = 400;
                r.body.assign(R"({"error_code":5106})");
            } else if (polls == 1) {
                r.status_code = 400;
                r.body.assign(R"({"error_code":4421})");
            } else if (polls == 2) {
                r.status_code = 400;
                r.body.assign(R"({"error_code":5104})");
            } else
                r.body.assign(R"({"npsso":"synthetic-npsso"})");
        } else if (url.starts_with("https://ca.account.sony.com/api/authz/v3/oauth/authorize?")) {
            r.status_code = 302;
            r.headers.push_back(
                {"Location",
                 SecretString{
                     "https://remoteplay.dl.playstation.net/remoteplay/redirect?code=fixture"}});
        } else if (url == "https://ca.account.sony.com/api/authz/v3/oauth/token") {
            if (refresh_status != 200) {
                r.status_code = refresh_status;
                r.body.assign(R"({"error":"invalid_grant"})");
                return r;
            }
            grants++;
            if (polls < 3)
                r.body.assign(
                    R"({"access_token":"synthetic-app-token","token_type":"bearer","expires_in":3599})");
            else if (grants == 2)
                r.body.assign(
                    R"({"access_token":"remote-access","refresh_token":"remote-refresh","expires_in":3600,"token_type":"bearer"})");
            else if (limited)
                r.body.assign(R"({"access_token":"mobile-access","expires_in":3600})");
            else
                r.body.assign(
                    R"({"access_token":"mobile-access","refresh_token":"mobile-refresh","expires_in":7200})");
        } else if (url.starts_with("https://auth.api.sonyentertainmentnetwork.com/2.0/oauth/token/"))
            r.body.assign(R"({"user_id":"1","online_id":"Sample"})");
        else
            return unexpected(HttpError::invalid_url);
        return r;
    }
};

int main()
{
    DefaultThreadingProvider threads;
    Fixture http;
    Worker w = {};
    w.needs_name = true;
    COPY(w.account, "AQAAAAAAAAA=");
    char *replacement = nullptr;
    char *access = remote_grant("sample-old", &replacement, http);
    assert(access && replacement && !strcmp(access, "sample-access") &&
           !strcmp(replacement, "sample-new"));
    free(access);
    free(replacement);
    puts("PASS Remote Play access renewal and rotation");
    bool accepted = login(&w, http, threads);
    std::printf("accepted=%d tickets=%d polls=%d grants=%d codes=%d\n", accepted, http.tickets,
                http.polls, http.grants, codes);
    std::fflush(stdout);
    assert(accepted && w.changed && w.remote[0] && w.access[0] && w.refresh[0] && !w.code[0]);
    assert(!strcmp(w.online_id, "Sample"));
    assert(http.tickets == 2 && http.polls == 3 && codes >= 2);
    Worker restored = {};
    COPY(restored.refresh, w.refresh);
    assert(refresh_session(&restored, http) && restored.access[0]);
    http.refresh_status = 503;
    assert(!refresh_session(&restored, http) && !restored.rejected);
    http.refresh_status = 401;
    assert(!refresh_session(&restored, http) && restored.rejected);
    puts("Mac core session renewal, temporary outage and rejection passed");
    Worker temporary = {};
    COPY(temporary.account, w.account);
    Fixture limited;
    limited.polls = 2;
    limited.limited = true;
    assert(login(&temporary, limited, threads) && temporary.changed && temporary.access[0] &&
           temporary.remote[0] && !temporary.refresh[0]);
    puts("Optional refresh absent: approval passed");
    char temp[] = "session-test.XXXXXX";
    assert(mkdtemp(temp));
    snprintf(temporary.path, sizeof(temporary.path), "%s/config.json", temp);
    json_object *entry = json_object_new_object();
    json_object_object_add(entry, "psn_account_id", json_object_new_string(temporary.account));
    temporary.expires = SDL_GetTicks() - 1;
    assert(temporary.session[0] && temporary.device[0] && seal_session(&temporary, entry));
    auto path = std::string(temporary.path);
    auto key = path + ".private/key";
    struct stat st;
    assert(!stat(key.c_str(), &st) && (st.st_mode & 0777) == 0600);
    std::string encoded = json_object_to_json_string(entry);
    assert(encoded.find("synthetic-npsso") == std::string::npos &&
           encoded.find("mobile-access") == std::string::npos);
    json_object_put(entry);
    entry = json_tokener_parse(encoded.c_str());
    Worker resumed = {};
    COPY(resumed.path, temporary.path);
    COPY(resumed.account, temporary.account);
    OPENSSL_cleanse(&temporary, sizeof(temporary));
    assert(restore_session(&resumed, entry));
    assert((Sint32)(resumed.expires - SDL_GetTicks()) <= 0);
    int ticket_count = limited.tickets, code_count = codes;
    limited.refresh_status = 503;
    assert(!refresh_session(&resumed, limited) && !resumed.rejected && resumed.session[0]);
    limited.refresh_status = 200;
    assert(refresh_session(&resumed, limited) && resumed.changed && !resumed.refresh[0]);
    assert(limited.tickets == ticket_count && code_count == codes &&
           (Sint32)(resumed.expires - SDL_GetTicks()) > 0);
    assert(seal_session(&resumed, entry));
    Worker reloaded = {};
    COPY(reloaded.path, resumed.path);
    COPY(reloaded.account, resumed.account);
    assert(restore_session(&reloaded, entry) && (Sint32)(reloaded.expires - SDL_GetTicks()) > 0);
    limited.refresh_status = 401;
    assert(!refresh_session(&reloaded, limited) && reloaded.rejected);
    Worker swapped = {};
    COPY(swapped.path, resumed.path);
    COPY(swapped.account, "AgAAAAAAAAA=");
    json_object_object_add(entry, "psn_account_id", json_object_new_string(swapped.account));
    assert(!restore_session(&swapped, entry) && !swapped.session[0]);
    json_object_object_add(entry, "psn_account_id", json_object_new_string(resumed.account));
    auto text = std::string(field(entry, "psn_session_v1"));
    text[24] = text[24] == 'X' ? 'Y' : 'X';
    json_object_object_add(entry, "psn_session_v1", json_object_new_string(text.c_str()));
    COPY(swapped.account, resumed.account);
    assert(!restore_session(&swapped, entry) && !swapped.session[0]);
    json_object_put(entry);
    unlink(key.c_str());
    rmdir((path + ".private").c_str());
    rmdir(temp);
    puts("Encrypted save, reopen after expiry, silent renewal without app refresh, outage, revocation, "
         "account binding and tamper checks passed");
    Worker newcomer = {};
    newcomer.adding = true;
    newcomer.needs_name = true;
    Fixture new_account;
    new_account.polls = 2;
    assert(login(&newcomer, new_account, threads));
    assert(!strcmp(newcomer.account, w.account) && !strcmp(newcomer.online_id, "Sample"));
    puts("Approved new account available for pairing");
    Worker other = {};
    COPY(other.account, "AgAAAAAAAAA=");
    Fixture mismatch;
    mismatch.polls = 2;
    assert(!login(&other, mismatch, threads) && !other.changed && !other.access[0] && !other.remote[0]);
    Fixture refusal;
    refusal.decline = true;
    assert(!login(&other, refusal, threads) && !other.changed && !other.code[0]);
    SDL_AtomicSet(&other.stop, 1);
    Fixture cancelled;
    assert(!login(&other, cancelled, threads) && !cancelled.grants);
    puts("Mac core offline approval, replacement, cancellation, refusal and profile mismatch passed");
}
