#pragma once

#include "cler.hpp"
#include <algorithm>

// Runs fn(const In* src, Out* dst, size_t n) in place over everything that is both
// readable and writable, and returns the number of samples moved. It works on peeked
// segments, not dbf spans, so it takes channels of any size on either side.
template <typename In, typename Out, typename Fn>
size_t transform_available(cler::ChannelBase<In>& in, cler::ChannelBase<Out>* out, Fn&& fn) {
    const In *src, *src_wrapped;
    Out *dst, *dst_wrapped;
    size_t src_size, src_wrapped_size, dst_size, dst_wrapped_size;
    const size_t readable = in.peek_read(src, src_size, src_wrapped, src_wrapped_size);
    if (readable == 0) return 0;
    const size_t total = std::min(readable, out->peek_write(dst, dst_size, dst_wrapped, dst_wrapped_size));
    if (total == 0) return 0;

    for (size_t done = 0; done < total;) {
        const size_t n = std::min({src_size, dst_size, total - done});
        fn(src, dst, n);
        done += n;
        src += n;
        dst += n;
        if ((src_size -= n) == 0) { src = src_wrapped; src_size = src_wrapped_size; }
        if ((dst_size -= n) == 0) { dst = dst_wrapped; dst_size = dst_wrapped_size; }
    }
    in.commit_read(total);
    out->commit_write(total);
    return total;
}
