#pragma once

#include <chiaki/session.h>
#include <pthread.h>

typedef enum {
    COUCH_EMPTY, COUCH_JOINING, COUCH_PASSCODE, COUCH_RETRY, COUCH_ACTIVE,
    COUCH_REFUSED, COUCH_UNKNOWN_ACCOUNT, COUCH_TIMEOUT, COUCH_DROPPED, COUCH_FAILED
} CouchStatus;

typedef struct {
    CouchStatus status;
    uint8_t account[8];
    uint8_t refusal_code;
    unsigned attempts;
    uint64_t deadline_ms;
    // Only the notice queue crosses threads. The stream loop owns all other state.
    struct { uint16_t type; uint8_t result; } notices[8];
    unsigned pending;
} CouchSeat;

typedef struct {
    ChiakiSession *session;
    pthread_mutex_t lock;
    CouchSeat seats[4];
} Couch;

// One per stream. Account IDs are the eight bytes decoded from PSN base64.
void couch_init(Couch *c, ChiakiSession *session, const uint8_t host_id[8]);
void couch_event(Couch *c, const ChiakiEvent *event); // session callback only
void couch_tick(Couch *c);
CouchStatus couch_status(const Couch *c, unsigned pad);
bool couch_join(Couch *c, unsigned pad, const uint8_t id[8]);
bool couch_passcode(Couch *c, unsigned pad, const char *digits);
void couch_leave(Couch *c, unsigned pad);
void couch_fini(Couch *c); // after session join
