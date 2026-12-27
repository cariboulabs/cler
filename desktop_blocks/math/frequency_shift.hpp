#pragma once

#include "cler.hpp"
#include "cler_desktop_utils.hpp"
#include "desktop_blocks/kernels/transform.hpp"
#include <array>
#include <atomic>
#include <cmath>
#include <complex>

struct FrequencyShiftBlock : public cler::BlockBase {
    cler::Channel<std::complex<float>> in;

    FrequencyShiftBlock(const char* name, const double frequency_shift_hz, const double sample_rate_hz,
        const size_t buffer_size = 0)
        : cler::BlockBase(name), in(buffer_size == 0 ? cler::DOUBLY_MAPPED_MIN_SIZE / sizeof(std::complex<float>) : buffer_size), _frequency_shift(frequency_shift_hz), _sample_rate(sample_rate_hz) {

        update_rotation();
        _pending_shift.store(frequency_shift_hz, std::memory_order_relaxed);
    }

    // Thread-safe: applied at the top of the next procedure().
    void set_frequency_shift(double frequency_shift_hz) {
        _pending_shift.store(frequency_shift_hz, std::memory_order_relaxed);
        _shift_dirty.store(true, std::memory_order_release);
    }

    // Only while the graph is stopped.
    void set_sample_rate(double sample_rate_hz) {
        _sample_rate = sample_rate_hz;
        _shift_dirty.store(true, std::memory_order_release);
    }

    cler::Result<cler::Empty, cler::Error> procedure(cler::ChannelBase<std::complex<float>>* out) {
        if (_shift_dirty.exchange(false, std::memory_order_acquire)) {
            _frequency_shift = _pending_shift.load(std::memory_order_relaxed);
            update_rotation();
        }
        const size_t moved = transform_available<std::complex<float>, std::complex<float>>(
            in, out, [this](const std::complex<float>* src, std::complex<float>* dst, size_t n) { shift(src, dst, n); });
        if (moved == 0) {
            return cler::Error::NotEnoughSpaceOrSamples;
        }
        return cler::Empty{};
    }

    private:
        // LANES consecutive phasors advance together, so the loop vectorizes.
        static constexpr size_t LANES = 8;
        // The phasors restart from the double-precision phase this often, which bounds
        // the float drift in both magnitude and phase.
        static constexpr size_t RESYNC_SAMPLES = 1024;

        void update_rotation() {
            _step = 2.0 * M_PI * _frequency_shift / _sample_rate;
            _advance_re = static_cast<float>(std::cos(_step * LANES));
            _advance_im = static_cast<float>(std::sin(_step * LANES));
            for (size_t k = 0; k < LANES; ++k) {
                _lane_re[k] = static_cast<float>(std::cos(_step * k));
                _lane_im[k] = static_cast<float>(std::sin(_step * k));
            }
        }

        void shift(const std::complex<float>* src, std::complex<float>* dst, size_t n) {
            for (size_t done = 0; done < n; done += RESYNC_SAMPLES) {
                const size_t count = std::min(n - done, RESYNC_SAMPLES);
                shift_span(reinterpret_cast<const float*>(src + done), reinterpret_cast<float*>(dst + done), count);
                _phase = std::remainder(_phase + _step * count, 2.0 * M_PI);
            }
        }

        void shift_span(const float* __restrict src, float* __restrict dst, size_t n) {
            const float base_re = static_cast<float>(std::cos(_phase));
            const float base_im = static_cast<float>(std::sin(_phase));
            float re[LANES], im[LANES];
            for (size_t k = 0; k < LANES; ++k) {
                re[k] = base_re * _lane_re[k] - base_im * _lane_im[k];
                im[k] = base_re * _lane_im[k] + base_im * _lane_re[k];
            }
            size_t i = 0;
            for (; i + LANES <= n; i += LANES) {
                for (size_t k = 0; k < LANES; ++k) {
                    const float x = src[2 * (i + k)], y = src[2 * (i + k) + 1];
                    dst[2 * (i + k)] = x * re[k] - y * im[k];
                    dst[2 * (i + k) + 1] = x * im[k] + y * re[k];
                    const float next_re = re[k] * _advance_re - im[k] * _advance_im;
                    im[k] = re[k] * _advance_im + im[k] * _advance_re;
                    re[k] = next_re;
                }
            }
            for (size_t k = 0; i < n; ++i, ++k) {
                const float x = src[2 * i], y = src[2 * i + 1];
                dst[2 * i] = x * re[k] - y * im[k];
                dst[2 * i + 1] = x * im[k] + y * re[k];
            }
        }

        double _frequency_shift;
        double _sample_rate;
        double _step = 0.0;
        double _phase = 0.0;
        float _advance_re = 1.0f;
        float _advance_im = 0.0f;
        std::array<float, LANES> _lane_re{};
        std::array<float, LANES> _lane_im{};
        std::atomic<double> _pending_shift{0.0};
        std::atomic<bool> _shift_dirty{false};
};
