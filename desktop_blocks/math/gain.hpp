#include "cler.hpp"
#include "cler_desktop_utils.hpp"
#include "desktop_blocks/kernels/kernels.hpp"
#include "desktop_blocks/kernels/transform.hpp"

template <typename T>
struct GainBlock : public cler::BlockBase {
    cler::Channel<T> in;

    GainBlock(const char* name, const T gain_value, const size_t buffer_size = 0)
        : cler::BlockBase(name), in(buffer_size == 0 ? cler::DOUBLY_MAPPED_MIN_SIZE / sizeof(T) : buffer_size), _kernel{gain_value} {
    }

    cler::Result<cler::Empty, cler::Error> procedure(cler::ChannelBase<T>* out) {
        const size_t moved = transform_available<T, T>(in, out, [this](const T* src, T* dst, size_t n) {
            for (size_t i = 0; i < n; ++i) dst[i] = _kernel(src[i]);
        });
        if (moved == 0) {
            return cler::Error::NotEnoughSpaceOrSamples;
        }
        return cler::Empty{};
    }

    T processOne(T x) { return _kernel(x); }

    private:
        GainKernel<T> _kernel;
};