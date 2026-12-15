#include "couch.h"

#include <chiaki/time.h>
#include <string.h>

enum {
    DROP = 0x0a, UNKNOWN_ACCOUNT = 0x61, PIN_REQUEST = 0x64, JOIN = 0x68,
    JOIN_RESPONSE = 0x8068, PIN_RESPONSE = 0x8064, LEAVE = 9,
    PIN_REQUIRED = 3, MAX_ATTEMPTS = 3, JOIN_MS = 30000
};

static bool guest(unsigned pad) { return pad >= 1 && pad <= 3; }

static bool occupied(CouchStatus status)
{
    return status == COUCH_JOINING || status == COUCH_PASSCODE ||
           status == COUCH_RETRY || status == COUCH_ACTIVE;
}

void couch_init(Couch *c, ChiakiSession *session, const uint8_t host_id[8])
{
    memset(c, 0, sizeof(*c));
    if (!session || pthread_mutex_init(&c->lock, NULL)) return;
    c->session = session;
    if (host_id) memcpy(c->seats[0].account, host_id, 8);
}

void couch_fini(Couch *c)
{
    if (c->session) pthread_mutex_destroy(&c->lock);
    memset(c, 0, sizeof(*c));
}

CouchStatus couch_status(const Couch *c, unsigned pad)
{
    return guest(pad) ? c->seats[pad].status : COUCH_EMPTY;
}

static void release(Couch *c, uint8_t pad, CouchStatus status)
{
    CouchSeat *s = &c->seats[pad];
    if (s->status == COUCH_ACTIVE)
        chiaki_session_couch_connection(c->session, pad, false);
    if (occupied(s->status))
        chiaki_ctrl_send_message(&c->session->ctrl, LEAVE, &pad, 1);
    memset(s->account, 0, sizeof(s->account));
    s->refusal_code = 0;
    s->status = status;
}

void couch_leave(Couch *c, unsigned pad)
{
    if (guest(pad)) release(c, pad, COUCH_EMPTY);
}

bool couch_join(Couch *c, unsigned pad, const uint8_t id[8])
{
    if (!c->session || !guest(pad) || !id || !memcmp(id, (uint8_t[8]){0}, 8)
        || occupied(c->seats[pad].status)) return false;
    for (unsigned i = 0; i < 4; i++)
        if (!memcmp(c->seats[i].account, id, 8)) return false;

    CouchSeat *s = &c->seats[pad];
    pthread_mutex_lock(&c->lock);
    s->pending = 0;
    pthread_mutex_unlock(&c->lock);
    s->refusal_code = 0;
    uint8_t msg[16] = {0};
    memcpy(msg, id, 8);
    msg[8] = pad;
    msg[9] = 3; // PS5 CTRL default controller type
    if (chiaki_ctrl_send_message(&c->session->ctrl, JOIN, msg, sizeof(msg))) {
        s->status = COUCH_FAILED;
        return false;
    }
    memcpy(s->account, id, 8);
    s->attempts = 0;
    s->deadline_ms = chiaki_time_now_monotonic_ms() + JOIN_MS;
    s->status = COUCH_JOINING;
    return true;
}

bool couch_passcode(Couch *c, unsigned pad, const char *digits)
{
    CouchStatus status = couch_status(c, pad);
    if ((status != COUCH_PASSCODE && status != COUCH_RETRY) ||
        !digits || strlen(digits) != 4 || strspn(digits, "0123456789") != 4)
        return false;
    uint8_t msg[8] = {pad};
    memcpy(msg + 1, digits, 4);
    ChiakiErrorCode err = chiaki_ctrl_send_message(&c->session->ctrl, PIN_RESPONSE, msg, sizeof(msg));
    for (unsigned i = 0; i < sizeof(msg); i++) ((volatile uint8_t *)msg)[i] = 0;
    if (err) {
        release(c, pad, COUCH_FAILED);
        return false;
    }
    CouchSeat *s = &c->seats[pad];
    s->attempts++;
    s->deadline_ms = chiaki_time_now_monotonic_ms() + JOIN_MS;
    s->status = COUCH_JOINING;
    return true;
}

#define CAPACITY(s) (sizeof((s)->notices) / sizeof((s)->notices[0]))

void couch_event(Couch *c, const ChiakiEvent *event)
{
    if (!c->session || event->type != CHIAKI_EVENT_COUCH || !guest(event->couch.pad)) return;
    CouchSeat *s = &c->seats[event->couch.pad];
    pthread_mutex_lock(&c->lock);
    if (s->pending < CAPACITY(s)) {
        s->notices[s->pending].type = event->couch.type;
        s->notices[s->pending].result = event->couch.result;
    }
    if (s->pending <= CAPACITY(s)) s->pending++; // overflow fails closed
    pthread_mutex_unlock(&c->lock);
}

static void notice(Couch *c, unsigned pad, uint16_t type, uint8_t result)
{
    CouchSeat *s = &c->seats[pad];
    if (!occupied(s->status)) return;
    if (type == DROP) {
        release(c, pad, COUCH_DROPPED);
    } else if (s->status == COUCH_ACTIVE) {
        return;
    } else if (type == UNKNOWN_ACCOUNT) {
        release(c, pad, COUCH_UNKNOWN_ACCOUNT);
    } else if (type == PIN_REQUEST || (type == JOIN_RESPONSE && result == PIN_REQUIRED)) {
        if (s->attempts >= MAX_ATTEMPTS) release(c, pad, COUCH_REFUSED);
        else s->status = s->attempts ? COUCH_RETRY : COUCH_PASSCODE;
    } else if (type == JOIN_RESPONSE) {
        if (result) {
            release(c, pad, COUCH_REFUSED);
            s->refusal_code = result;
        } else if (chiaki_session_couch_connection(c->session, pad, true))
            release(c, pad, COUCH_FAILED);
        else s->status = COUCH_ACTIVE;
    }
}

void couch_tick(Couch *c)
{
    if (!c->session) return;
    for (unsigned pad = 1; pad <= 3; pad++) {
        CouchSeat *s = &c->seats[pad];
        CouchSeat batch;
        pthread_mutex_lock(&c->lock);
        batch.pending = s->pending;
        memcpy(batch.notices, s->notices, sizeof(s->notices));
        s->pending = 0;
        pthread_mutex_unlock(&c->lock);
        if (batch.pending > CAPACITY(s)) {
            if (occupied(s->status)) release(c, pad, COUCH_FAILED);
            continue;
        }
        for (unsigned i = 0; i < batch.pending; i++)
            notice(c, pad, batch.notices[i].type, batch.notices[i].result);
        if (s->status == COUCH_JOINING && chiaki_time_now_monotonic_ms() >= s->deadline_ms)
            release(c, pad, COUCH_TIMEOUT);
    }
}
