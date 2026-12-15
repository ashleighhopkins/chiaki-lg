#include "couch.h"
#include <chiaki/base64.h>
#include <assert.h>
#include <string.h>

static unsigned char sent[16];
static uint16_t kind;
static size_t size;
uint64_t chiaki_time_now_monotonic_us(void) { return 1; }

ChiakiErrorCode chiaki_ctrl_send_message(ChiakiCtrl *ctrl, uint16_t type, const uint8_t *data, size_t len)
{
    (void)ctrl;
    assert(len <= sizeof(sent));
    memcpy(sent,data,len);
    kind=type;size=len;
    return CHIAKI_ERR_SUCCESS;
}
ChiakiErrorCode chiaki_session_couch_connection(ChiakiSession *s, uint8_t pad, bool active)
{
    (void)s;(void)pad;(void)active;
    return CHIAKI_ERR_SUCCESS;
}

void test_tv_join(unsigned pad,const char *test_id,unsigned expected_type,const void *payload,size_t n)
{
    ChiakiSession session={0};
    Couch couch;
    uint8_t id[8];
    size_t len=sizeof(id);
    assert(!chiaki_base64_decode(test_id,strlen(test_id),id,&len)&&len==sizeof(id));
    couch_init(&couch,&session,NULL);
    assert(couch_join(&couch,pad,id));
    assert(kind==expected_type&&size==n&&!memcmp(payload,sent,n));
    ChiakiEvent e={.type=CHIAKI_EVENT_COUCH,.couch={0x8068,pad,6}};
    couch_event(&couch,&e);couch_tick(&couch);
    assert(couch_status(&couch,pad)==COUCH_REFUSED);
    assert(couch.seats[pad].refusal_code==6);
    assert(couch_join(&couch,pad,id));
    assert(!couch.seats[pad].refusal_code);
    couch_fini(&couch);
}
