// Offline test of the patched ng transport. Include the C units to exercise
// their private decoders without publishing test-only production entry points.
#include "couch.h"
#include "ctrl.c"
#include "streamconnection.c"
#include "feedbacksender.c"
#include <stdatomic.h>

static ChiakiSession session;
static Couch couch;
static ChiakiEvent output;
static atomic_uint_fast64_t now_us;
static uint8_t connected;
static unsigned state_sequence, history_sequence;
static atomic_uint history_count, resend_count;
static uint8_t history_window[80];
static size_t history_size;
static uint8_t last_event[5];
static int16_t sticks[4];

uint64_t chiaki_time_now_monotonic_us(void) { return now_us; }
void chiaki_stop_pipe_stop(ChiakiStopPipe *pipe) { (void)pipe; }
void chiaki_session_send_event(ChiakiSession *owner, ChiakiEvent *event)
{
    assert(owner == &session);
    if (event->type == CHIAKI_EVENT_COUCH) couch_event(&couch, event);
    else output = *event;
}

ChiakiErrorCode chiaki_takion_send_message_data(ChiakiTakion *t, uint8_t flags, uint16_t channel,
                                                uint8_t *buf, size_t len, ChiakiSeqNum32 *seq)
{
    assert(t == &session.stream_connection.takion && flags == 1 && channel == 1 && !seq);
    tkproto_TakionMessage msg = {0};
    pb_istream_t in = pb_istream_from_buffer(buf, len);
    assert(pb_decode(&in, tkproto_TakionMessage_fields, &msg));
    assert(msg.type == tkproto_TakionMessage_PayloadType_CONTROLLERCONNECTION);
    assert(msg.has_controller_connection_payload);
    tkproto_ControllerConnectionPayload p = msg.controller_connection_payload;
    assert(p.has_connected && p.has_controller_type);
    assert(p.has_controller_id == (p.controller_id != 0));
    assert(p.controller_id >= 0 && p.controller_id <= 3);
    assert(p.controller_type == (p.connected ? 6 : 0));
    if (p.connected) connected |= 1 << p.controller_id;
    else connected &= ~(1 << p.controller_id);
    return CHIAKI_ERR_SUCCESS;
}

ssize_t capture_feedback(int socket, const void *bytes, size_t len, int flags)
{
    const uint8_t *buf = bytes;
    unsigned version = session.stream_connection.takion.version;
    size_t ext = version == 20 ? 8 : 0;
    assert(len > ext + 12);
    unsigned seq = buf[ext + 1] * 256 + buf[ext + 2];
    const uint8_t *payload = buf + ext + 12;
    size_t n = len - ext - 12;
    if (buf[0] == 6) {
        assert(n == 28 && seq == state_sequence++);
        assert((payload[0] & 0xfc) == 0xa0);
        sticks[payload[0] & 3] = payload[17] * 256 + payload[18];
    } else {
        assert(buf[0] == 1 && n >= 2 && n <= sizeof(history_window));
        if (history_sequence && seq == history_sequence - 1) {
            assert(n == history_size && !memcmp(history_window, payload, n));
            atomic_fetch_add(&resend_count, 1);
            return len;
        }
        assert(seq == history_sequence++);
        memcpy(history_window, payload, n);
        history_size = n;
        unsigned count = 0;
        for (size_t pos = 0; pos < n; count++) {
            assert((payload[pos] & 0xfc) == 0x80 && pos + 1 < n);
            pos += payload[pos + 1] == 0x88 ? 3 : 2;
            if (version >= 19) {
                assert(pos < n && payload[pos] == 0);
                pos++;
            }
            assert(pos <= n);
        }
        assert(buf[ext + 3] == (version == 12 ? 0 : count - 1));
        memset(last_event, 0, sizeof(last_event));
        memcpy(last_event, payload, n > sizeof(last_event) ? sizeof(last_event) : n);
        atomic_fetch_add(&history_count, 1);
    }
    return len;
}

static void frame(unsigned type, const uint8_t *expected, size_t len)
{
    ChiakiCtrlMessageQueue *q = session.ctrl.msg_queue;
    assert(q && q->type == type && q->payload_size == len);
    assert(!memcmp(q->payload, expected, len));
    session.ctrl.msg_queue = q->next;
    ctrl_message_queue_free(q);
}

static void reply(uint16_t type, uint8_t pad, uint8_t result)
{
    uint8_t data[2] = {pad, result};
    assert(ctrl_message_received_couch(&session.ctrl, type, data, type == 0x8068 ? 2 : 1));
    couch_tick(&couch);
}

static void join(unsigned pad)
{
    uint8_t account[16] = {1,2,3,4,5,6,7,pad, pad,3};
    assert(couch_join(&couch, pad, account));
    frame(0x68, account, 16);
    assert(couch_status(&couch, pad) == COUCH_JOINING);
}

static void check_control(void)
{
    uint8_t host[8] = {99};
    couch_init(&couch, &session, host);
    assert(!couch_join(&couch, 1, host));
    assert(!couch_join(&couch, 0, (uint8_t[8]){5}));
    assert(!couch_join(&couch, 4, (uint8_t[8]){5}));
    join(1);
    assert(!couch_join(&couch, 2, (uint8_t[]){1,2,3,4,5,6,7,1}));
    assert(ctrl_message_received_couch(&session.ctrl, 0x8068, (uint8_t[]){1}, 1));
    reply(0x8068, 0, 0);
    assert(couch_status(&couch, 1) == COUCH_JOINING);
    reply(0x8068, 1, 3);
    reply(0x64, 1, 0);
    assert(couch_status(&couch, 1) == COUCH_PASSCODE);
    assert(!couch_passcode(&couch, 1, "000x"));
    assert(!couch_passcode(&couch, 1, "000"));
    for (int i = 0; i < 3; i++) {
        assert(couch_passcode(&couch, 1, "0123"));
        frame(0x8064, (uint8_t[]){1,'0','1','2','3',0,0,0}, 8);
        reply(0x64, 1, 0);
        assert(couch_status(&couch, 1) == (i < 2 ? COUCH_RETRY : COUCH_REFUSED));
    }
    frame(9, (uint8_t[]){1}, 1);
    join(2);
    now_us += 10000000;
    couch_tick(&couch);
    assert(couch_status(&couch, 2) == COUCH_JOINING);
    now_us += 20000000;
    couch_tick(&couch);
    reply(0x8068, 2, 0);
    assert(couch_status(&couch, 2) == COUCH_TIMEOUT);
    frame(9, (uint8_t[]){2}, 1);
    join(3);
    reply(0x61, 3, 0);
    assert(couch_status(&couch, 3) == COUCH_UNKNOWN_ACCOUNT);
    frame(9, (uint8_t[]){3}, 1);
}

static void wait_event(unsigned target, unsigned selector, unsigned code)
{
    for (int i = 0; i < 1000 && atomic_load(&history_count) < target; i++) usleep(1000);
    assert(atomic_load(&history_count) == target);
    assert(last_event[0] == selector && last_event[1] == code);
}

static void check_delivery(unsigned version)
{
    ChiakiStreamConnection *sc = &session.stream_connection;
    sc->takion.version = version;
    assert(!chiaki_mutex_init(&sc->takion.gkcrypt_local_mutex, true));
    memset(&sc->feedback_sender, 0, sizeof(sc->feedback_sender));
    history_sequence = state_sequence = 0;
    assert(chiaki_feedback_sender_init(&sc->feedback_sender, &sc->takion) == CHIAKI_ERR_SUCCESS);
    sc->feedback_sender_active = true;
    assert(!stream_connection_send_controller_connection(sc, 0, true));
    ChiakiControllerState state = {0};
    chiaki_controller_state_set_idle(&state);
    assert(chiaki_session_set_couch_state(&session, 1, &state) == CHIAKI_ERR_UNINITIALIZED);
    unsigned target = atomic_load(&history_count);
    for (unsigned i = 1; i <= 3; i++) {
        join(i);
        reply(0x8068, i, 0);
        assert(couch_status(&couch, i) == COUCH_ACTIVE);
        state.buttons = CHIAKI_CONTROLLER_BUTTON_CROSS;
        state.l2_state = 123;
        assert(!chiaki_session_set_couch_state(&session, i, &state));
        state.buttons = state.l2_state = 0;
        assert(!chiaki_session_set_couch_state(&session, i, &state));
        state.buttons = CHIAKI_CONTROLLER_BUTTON_CROSS;
        state.left_x = i * 500;
        assert(!chiaki_session_set_couch_state(&session, i, &state));
        wait_event(++target, 0x80 | i, 0x88);
        assert(sticks[i] == i * 500 && last_event[2] == 255);
    }
    assert(connected == 15);
    // Simulate two lost windows by advancing the mock clock with no new
    // input. Retries must carry the same edge number and identical records.
    unsigned repeats = atomic_load(&resend_count);
    for (unsigned i = 1; i <= 2; i++) {
        atomic_fetch_add(&now_us, 20000);
        for (int j = 0; j < 1000 && atomic_load(&resend_count) < repeats + i; j++) usleep(1000);
        assert(atomic_load(&resend_count) == repeats + i);
    }
    assert(!chiaki_feedback_sender_set_controller_state(&sc->feedback_sender, &state));
    wait_event(++target, 0x80, 0x88);
    uint8_t rumble[] = {0x32, 20, 30};
    stream_connection_takion_data_rumble(sc, rumble, sizeof(rumble));
    assert(output.pad == 2 && output.rumble.left == 20);
    uint8_t effects[33] = {[8]=3,[9]=12,[10]=16,[13]=7};
    stream_connection_takion_data_trigger_effects(sc, effects, sizeof(effects));
    assert(output.pad == 3 && output.trigger_effects.type_left == 12 && output.trigger_effects.left[0] == 7);
    uint8_t light[12] = {[8]=1,[9]=42};
    stream_connection_takion_data_pad_info(sc, light, sizeof(light));
    assert(output.pad == 1 && sc->led_state[0] == 0);
    for (unsigned i = 1; i <= 3; i++) {
        if (i == 2) reply(0xa, i, 0);
        else couch_leave(&couch, i);
        assert(couch_status(&couch, i) == (i == 2 ? COUCH_DROPPED : COUCH_EMPTY));
        frame(9, (uint8_t[]){i}, 1);
        wait_event(++target, 0x80 | i, 0x9f);
        // Leaving appends a presence edge without renumbering older history.
        assert(history_size == i * (version == 20 ? 3 : 2) + 4 * (version == 20 ? 4 : 3));
        assert(chiaki_session_set_couch_state(&session, i, &state) == CHIAKI_ERR_UNINITIALIZED);
    }
    assert(connected == 1 && !session.ctrl.msg_queue);
    // Reusing a slot must not replay its previous disconnect or held buttons.
    join(2);
    reply(0x64, 2, 0);
    assert(couch_passcode(&couch, 2, "0000"));
    frame(0x8064, (uint8_t[]){2,'0','0','0','0',0,0,0}, 8);
    reply(0x8068, 2, 0);
    chiaki_controller_state_set_idle(&state);
    assert(!chiaki_session_set_couch_state(&session, 2, &state));
    state.buttons = CHIAKI_CONTROLLER_BUTTON_CROSS;
    assert(!chiaki_session_set_couch_state(&session, 2, &state));
    wait_event(++target, 0x82, 0x88);
    assert(last_event[version == 20 ? 4 : 3] == 0x83);
    assert(history_size == (version == 20 ? 7 : 5));
    couch_leave(&couch, 2);
    frame(9, (uint8_t[]){2}, 1);
    wait_event(++target, 0x82, 0x9f);
    sc->feedback_sender_active = false;
    chiaki_feedback_sender_fini(&sc->feedback_sender);
    chiaki_mutex_fini(&sc->takion.gkcrypt_local_mutex);
}

int main(void)
{
    ChiakiLog quiet = {0};
    session.stream_connection.log = &quiet;
    session.connect_info.ps5 = session.connect_info.enable_dualsense = true;
    session.stream_connection.session = session.ctrl.session = &session;
    assert(!chiaki_mutex_init(&session.ctrl.notif_mutex, false));
    assert(!chiaki_mutex_init(&session.stream_connection.feedback_sender_mutex, false));
    check_control();
    check_delivery(12);
    check_delivery(15);
    check_delivery(20);
    couch_fini(&couch);
    chiaki_mutex_fini(&session.ctrl.notif_mutex);
    chiaki_mutex_fini(&session.stream_connection.feedback_sender_mutex);
    puts("couch CTRL, Takion 12/15/20 feedback, seat reuse and output routing passed");
}
