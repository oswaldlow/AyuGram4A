#pragma once
#include <zlib.h>

#include <cassert>

#include "tg3ds/calls/api.hpp"
#include "tg3ds/mtproto/tl.hpp"
inline tg3ds::calls::Bytes call_test_gzip(const tg3ds::calls::Bytes& input) {
    z_stream s{};
    assert(deflateInit2(&s, 6, Z_DEFLATED, MAX_WBITS + 16, 8, Z_DEFAULT_STRATEGY) == Z_OK);
    tg3ds::calls::Bytes output(deflateBound(&s, input.size()));
    s.next_in = const_cast<Bytef*>(input.data());
    s.avail_in = input.size();
    s.next_out = output.data();
    s.avail_out = output.size();
    assert(deflate(&s, Z_FINISH) == Z_STREAM_END);
    output.resize(s.total_out);
    deflateEnd(&s);
    tg3ds::mtproto::TlWriter w;
    w.put_u32(0x3072cfa1);
    w.put_bytes(output);
    return w.take();
}
