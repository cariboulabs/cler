#pragma once

#include "cler.hpp"
#include "cler_desktop_utils.hpp"
#include "desktop_blocks/kernels/kernels.hpp"
#include "desktop_blocks/kernels/transform.hpp"
#include <atomic>
#include <random>
#include <type_traits>

template <typename T>
struct NoiseAWGNBlock : public cler::BlockBase {
    cler::Channel<T> in;

    using scalar_type = typename AWGNKernel<T>::scalar_type;

    NoiseAWGNBlock(const char* name, scalar_type noise_stddev, const size_t buffer_size = 0, uint32_t seed = 0)
        : cler::BlockBase(name), in(buffer_size == 0 ? cler::DOUBLY_MAPPED_MIN_SIZE / sizeof(T) : buffer_size), _kernel(noise_stddev, seed) {
    }

    // Thread-safe: applied at the top of the next procedure().
    void set_noise_stddev(scalar_type stddev) {
        _pending_stddev.store(stddev, std::memory_order_relaxed);
        _stddev_dirty.store(true, std::memory_order_release);
    }

    cler::Result<cler::Empty, cler::Error> procedure(cler::ChannelBase<T>* out) {
        if (_stddev_dirty.exchange(false, std::memory_order_acquire)) {
            _kernel.set_stddev(_pending_stddev.load(std::memory_order_relaxed));
        }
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
    AWGNKernel<T> _kernel;
    std::atomic<scalar_type> _pending_stddev{0};
    std::atomic<bool> _stddev_dirty{false};
};
