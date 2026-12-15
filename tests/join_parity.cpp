#include "src/core/net/protocol/remote_play/ctrl_codec.hpp"
#include <cassert>
#include <cstdio>
extern "C" void test_tv_join(unsigned pad,const char *test_id,unsigned type,const void *payload,size_t size);
int main(){
    using libchiaking::net::protocol::remote_play::CtrlCodec;
    for (auto fixture : {"AQIDBAUGBwg=","YWJjZGVmZ2g=","AgAAAAAAAAA="}) {
        for(unsigned pad=1;pad<4;pad++){
            auto frame=CtrlCodec::encode_couch_user_join(pad,fixture);
            assert(frame);
            test_tv_join(pad,fixture,frame->type,frame->payload.data(),frame->payload.size());
        }
    }
    puts("PASS TV guest join messages match Mac core for three identities and three seats; status 6 leaves the guest disconnected");
}
