// SPDX-License-Identifier: AGPL-3.0-only
#include "library_private.h"
#include "src/core/users/signed_in_users_core.hpp"
#include "src/core/psn/auth/sign_in.hpp"
#include <libchiaking/platform/http/curl/provider.hpp>
#include <libchiaking/platform/runtime/clock_provider.hpp>
#include <libchiaking/platform/runtime/random_provider.hpp>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>

namespace
{
using namespace libchiaking;
using namespace libchiaking::users;
using namespace libchiaking::platform;

class Random final : public SecureRandomProvider
{
  public:
    auto fill_bytes(std::span<std::byte> output) -> Expected<void, PlatformError> override
    {
        if (output.size() > INT_MAX ||
            RAND_bytes(reinterpret_cast<unsigned char *>(output.data()), output.size()) != 1)
            return unexpected(PlatformError::io_failure);
        return {};
    }
};

class Cancellation final : public StopState
{
    Worker *worker;

  public:
    explicit Cancellation(Worker *worker) : worker(worker) {}
    bool stop_requested() const noexcept override
    {
        return stopped(worker);
    }
};

class Https final : public HttpProvider
{
    CurlHttpProvider transport;
    std::vector<std::byte> roots;

  public:
    explicit Https(ThreadingProvider &threads) : transport(threads)
    {
        auto path = getenv("CURL_CA_BUNDLE");
        if (!path)
            return;
        size_t size = 0;
        auto pem = static_cast<std::byte *>(SDL_LoadFile(path, &size));
        if (pem && size <= 1024 * 1024)
            roots.assign(pem, pem + size);
        SDL_free(pem);
    }

    auto perform(const HttpRequest &input, const StopToken &stop)
        -> Expected<HttpResponse, HttpError> override
    {
        auto url = input.url.view();
        if (!url.starts_with("https://my.account.sony.com/") &&
            !url.starts_with("https://ca.account.sony.com/") &&
            !url.starts_with("https://auth.api.sonyentertainmentnetwork.com/"))
            return unexpected(HttpError::invalid_url);
        auto req = input.clone();
        req.redirect_policy = HttpRedirectPolicy::deny;
        req.tls_configuration.proxy_policy = HttpProxyPolicy::disabled;
        if (!roots.empty()) {
            req.tls_configuration.trust_mode = TlsTrustMode::custom_ca_pem;
            req.tls_configuration.custom_ca_pem = roots;
        }
        req.total_timeout = std::min(req.total_timeout, std::chrono::milliseconds{12000});
        return transport.perform(req, stop);
    }
};

template <size_t N> bool fits(char (&)[N], std::string_view v)
{
    return !v.empty() && v.size() < N && v.find_first_of("\r\n") == v.npos && v.find('\0') == v.npos;
}
template <size_t N> void assign(char (&dest)[N], std::string_view value)
{
    OPENSSL_cleanse(dest, N);
    std::memcpy(dest, value.data(), value.size());
}
void expires(Worker *w, long seconds)
{
    w->expires = SDL_GetTicks() + 1000 * std::clamp(seconds - 30, 1L, 86370L);
}

class Profile final : public CredentialStore
{
    Worker *w;

  public:
    bool mismatch = false;
    explicit Profile(Worker *w) : w(w) {}
    auto load_saved_users() -> Expected<std::vector<SavedSignIn>, Error> override
    {
        return std::vector<SavedSignIn>{};
    }
    auto load_home_users() -> Expected<std::vector<SavedHomeUser>, Error> override
    {
        return std::vector<SavedHomeUser>{};
    }
    auto remove(AccountId) -> Expected<void, Error> override
    {
        return unexpected(Error::unavailable);
    }
    auto save(const SavedHomeUser &) -> Expected<void, Error> override
    {
        return unexpected(Error::unavailable);
    }
    auto save(const SavedSignIn &user) -> Expected<void, Error> override
    {
        auto bytes = user.account.bytes();
        unsigned char encoded[16] = {};
        EVP_EncodeBlock(encoded, reinterpret_cast<const unsigned char *>(bytes.data()), bytes.size());
        if (w->adding && !w->account[0])
            COPY(w->account, reinterpret_cast<const char *>(encoded));
        mismatch = strcmp(reinterpret_cast<const char *>(encoded), w->account) != 0;
        if (mismatch || stopped(w) || !user.store || !user.remote_play_refresh)
            return unexpected(Error::unavailable);
        auto access = user.store->token.view(),
             refresh = user.store_refresh ? user.store_refresh->token.view() : std::string_view{};
        auto remote = user.remote_play_refresh->token.view();
        if (!fits(w->access, access) || (!refresh.empty() && !fits(w->refresh, refresh)) ||
            !fits(w->remote, remote))
            return unexpected(Error::unavailable);
        if (!user.device || !fits(w->device, user.device->view()) ||
            !fits(w->session, user.npsso.view()))
            return unexpected(Error::unavailable);
        assign(w->device, user.device->view());
        assign(w->session, user.npsso.view());
        OPENSSL_cleanse(w->refresh, sizeof(w->refresh));
        if (w->needs_name && fits(w->online_id, user.online_id))
            assign(w->online_id, user.online_id);
        assign(w->access, access);
        if (!refresh.empty())
            assign(w->refresh, refresh);
        assign(w->remote, remote);
        expires(w, std::chrono::duration_cast<std::chrono::seconds>(user.store->expires_at -
                                                                    std::chrono::system_clock::now())
                       .count());
        w->changed = true;
        return {};
    }
};

void display(Worker *w, const QrSignInState &state)
{
    switch (state.step()) {
    case QrSignInStep::preparing:
        report(w, state.attempt() > 1 ? "Replacing expired code…" : "Preparing code…", "");
        break;
    case QrSignInStep::awaiting_approval: {
        auto url = state.approval_url();
        char text[sizeof(w->code)] = {};
        if (!fits(text, url) ||
            !url.starts_with("https://id.sonyentertainmentnetwork.com/id/PSsignin/?")) {
            SDL_AtomicSet(&w->stop, 1);
            report(w, "Cannot display the approval link.", "");
            break;
        }
        assign(text, url);
        report(w, "Scan the code and approve on your phone.", text);
        OPENSSL_cleanse(text, sizeof(text));
        break;
    }
    case QrSignInStep::signing_in:
        report(w, "Checking this profile…", "");
        break;
    default:
        report(w, "", "");
        break;
    }
}

bool login(Worker *w, HttpProvider &http, ThreadingProvider &threading)
{
    SteadyClock clock;
    SystemClock wall;
    Random random;
    Profile profile(w);
    auto device = DeviceId::generate(random);
    unsigned char bytes[16];
    if (!device || RAND_bytes(bytes, sizeof(bytes)) != 1)
        return false;
    bytes[6] = (bytes[6] & 15) | 64;
    bytes[8] = (bytes[8] & 63) | 128;
    char cid[37];
    int j = 0;
    for (int i = 0; i < 16; i++) {
        if (i == 4 || i == 6 || i == 8 || i == 10)
            cid[j++] = '-';
        snprintf(cid + j, 3, "%02x", bytes[i]);
        j += 2;
    }
    SignedInUsers::Core users(http, profile, threading, clock, wall, random, nullptr);
    auto result = users.qr_sign_in().run(
        *device, cid, StopToken{std::make_shared<Cancellation>(w)},
        [w](const QrSignInState &state) { display(w, state); },
        QrSignInOptions{}.device_name("Chiaki on LG TV"));
    if (!result || !w->changed || profile.mismatch || stopped(w)) {
        w->changed = false;
        OPENSSL_cleanse(w->session, sizeof(w->session));
        OPENSSL_cleanse(w->device, sizeof(w->device));
        OPENSSL_cleanse(w->access, sizeof(w->access));
        OPENSSL_cleanse(w->refresh, sizeof(w->refresh));
        OPENSSL_cleanse(w->remote, sizeof(w->remote));
        if (profile.mismatch)
            report(w, "Use the account registered to this profile.", "");
        else if (!result) {
            const auto &error = result.error();
            auto step = error.step();
            const char *stage = step.ends_with(".page")                ? "Sign-in page"
                                : step.ends_with(".bundle")            ? "Sign-in setup"
                                : step.ends_with(".application_token") ? "App approval"
                                : step.ends_with(".ticket")            ? "QR request"
                                : step.ends_with(".poll")              ? "Phone approval"
                                : step.ends_with(".authorize")         ? "Console authorisation"
                                : step.ends_with(".token")             ? "Session exchange"
                                : step.ends_with(".account")           ? "Account verification"
                                                                       : "Sign-in";
            char message[128];
            auto kind = error.name();
            snprintf(message, sizeof(message), "%s • %.*s", stage, (int)kind.size(), kind.data());
            if (error.http_status())
                snprintf(message + strlen(message), sizeof(message) - strlen(message), " (HTTP %u)",
                         unsigned(error.http_status()));
            report(w, message, "");
        } else
            report(w, "Profile was approved but could not be saved.", "");
        return false;
    }
    report(w, "Signed in", "");
    return true;
}
} // namespace
bool sign_in_available(void)
{
    return true;
}
bool sign_in(Worker *w)
try {
    DefaultThreadingProvider threads;
    Https http(threads);
    return login(w, http, threads);
} catch (...) {
    report(w, "Sign-in unavailable. Use local Play.", "");
    return false;
}

static bool refresh_session(Worker *w, HttpProvider &http)
{
    SteadyClock clock;
    psn::auth::SignIn auth(http, clock, StopToken{std::make_shared<Cancellation>(w)});
    auto token = AppRefreshToken::admit(SecretString{std::string_view{w->refresh}});
    auto session = Npsso::admit(SecretString{std::string_view{w->session}});
    auto device = DeviceId::parse(w->device);
    if (!(session && device) && !token) {
        w->rejected = true;
        return false;
    }
    auto result = session && device ? auth.app_tokens(session.value(), device->view())
                                    : auth.refresh(token.value());
    if (!result && session && device && token && result.error().kind() == SignInErrorKind::rejected &&
        !stopped(w))
        result = auth.refresh(token.value());
    if (!result) {
        w->rejected = result.error().kind() == SignInErrorKind::rejected;
        return false;
    }
    auto access = result.value().access.view(), refresh = result.value().refresh.view();
    if (!fits(w->access, access) || (!refresh.empty() && !fits(w->refresh, refresh)))
        return false;
    assign(w->access, access);
    if (!refresh.empty())
        assign(w->refresh, refresh);
    else if (w->session[0])
        OPENSSL_cleanse(w->refresh, sizeof(w->refresh));
    w->changed = true;
    expires(w, result.value().expires_in.count());
    return true;
}
bool renew(Worker *w)
try {
    DefaultThreadingProvider threads;
    Https http(threads);
    return refresh_session(w, http);
} catch (...) {
    return false;
}

static char *remote_grant(const char *refresh, char **replacement, HttpProvider &http)
{
    auto token = RemotePlayRefreshToken::admit(SecretString{std::string_view{refresh}});
    if (!token)
        return nullptr;
    SteadyClock clock;
    psn::auth::SignIn auth(http, clock);
    auto issued = auth.refresh(token.value());
    if (!issued)
        return nullptr;
    auto access = issued.value().access.view(), rotated = issued.value().refresh.view();
    if (access.empty() || access.find_first_of("\r\n") != access.npos)
        return nullptr;
    if (!rotated.empty() && rotated != refresh) {
        *replacement = strndup(rotated.data(), rotated.size());
        if (!*replacement)
            return nullptr;
    }
    return strndup(access.data(), access.size());
}

extern "C" char *remote_access(const char *refresh, char **replacement)
try {
    DefaultThreadingProvider threads;
    Https http(threads);
    return remote_grant(refresh, replacement, http);
} catch (...) {
    return nullptr;
}
