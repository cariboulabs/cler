#include <gtest/gtest.h>
#include <complex>
#include <vector>
#include <cmath>

#include "cler.hpp"
#include "desktop_blocks/math/add.hpp"
#include "desktop_blocks/math/gain.hpp" 
#include "desktop_blocks/math/complex_demux.hpp"
#include "desktop_blocks/math/frequency_shift.hpp"
#include <algorithm>
#include <random>

class MathBlocksTest : public ::testing::Test {
protected:
    void SetUp() override {}
    void TearDown() override {}
};

// Test AddBlock with float inputs
TEST_F(MathBlocksTest, AddBlockFloat) {
    const size_t buffer_size = 1024;

    AddBlock<float, 3> add_block("test_add", buffer_size);
    cler::Channel<float> output(buffer_size);
    
    // Fill inputs with test data
    std::vector<float> test_data1 = {1.0f, 2.0f, 3.0f, 4.0f, 5.0f};
    std::vector<float> test_data2 = {10.0f, 20.0f, 30.0f, 40.0f, 50.0f};
    std::vector<float> test_data3 = {0.1f, 0.2f, 0.3f, 0.4f, 0.5f};
    
    for (size_t i = 0; i < test_data1.size(); i++) {
        add_block.in[0].push(test_data1[i]);
        add_block.in[1].push(test_data2[i]);
        add_block.in[2].push(test_data3[i]);
    }
    
    // Run the block
    auto result = add_block.procedure(&output);
    EXPECT_TRUE(result.is_ok());
    
    // Verify output
    EXPECT_EQ(output.size(), test_data1.size());
    
    for (size_t i = 0; i < test_data1.size(); i++) {
        float expected = test_data1[i] + test_data2[i] + test_data3[i];
        float actual;
        ASSERT_TRUE(output.try_pop(actual));
        EXPECT_FLOAT_EQ(actual, expected) << "Mismatch at index " << i;
    }
}

// Test AddBlock with complex inputs
TEST_F(MathBlocksTest, AddBlockComplex) {
    const size_t buffer_size = 1024;

    AddBlock<std::complex<float>, 2> add_block("test_add_complex", buffer_size);
    cler::Channel<std::complex<float>> output(buffer_size);
    
    // Fill inputs with test data
    std::vector<std::complex<float>> test_data1 = {
        {1.0f, 2.0f}, {3.0f, 4.0f}, {5.0f, 6.0f}
    };
    std::vector<std::complex<float>> test_data2 = {
        {0.5f, 0.5f}, {1.5f, 1.5f}, {2.5f, 2.5f}
    };
    
    for (size_t i = 0; i < test_data1.size(); i++) {
        add_block.in[0].push(test_data1[i]);
        add_block.in[1].push(test_data2[i]);
    }
    
    // Run the block
    auto result = add_block.procedure(&output);
    EXPECT_TRUE(result.is_ok());
    
    // Verify output
    EXPECT_EQ(output.size(), test_data1.size());
    
    for (size_t i = 0; i < test_data1.size(); i++) {
        std::complex<float> expected = test_data1[i] + test_data2[i];
        std::complex<float> actual;
        ASSERT_TRUE(output.try_pop(actual));
        EXPECT_FLOAT_EQ(actual.real(), expected.real()) << "Real mismatch at index " << i;
        EXPECT_FLOAT_EQ(actual.imag(), expected.imag()) << "Imag mismatch at index " << i;
    }
}

// Test AddBlock error conditions
TEST_F(MathBlocksTest, AddBlockErrorConditions) {
    // Buffer size too small for doubly-mapped buffers (need at least 4096/sizeof(float) = 1024 for float)
    EXPECT_DEATH((AddBlock<float, 2>("test", 1)), "cler panic");
}

// Test GainBlock with float
TEST_F(MathBlocksTest, GainBlockFloat) {
    const size_t buffer_size = 1024;
    const float gain = 2.5f;
    
    GainBlock<float> gain_block("test_gain", gain, buffer_size);
    cler::Channel<float> output(buffer_size);
    
    // Fill input with test data
    std::vector<float> test_data = {1.0f, -2.0f, 3.5f, -4.2f, 0.0f};
    
    for (float value : test_data) {
        gain_block.in.push(value);
    }
    
    // Run the block
    auto result = gain_block.procedure(&output);
    EXPECT_TRUE(result.is_ok());
    
    // Verify output
    EXPECT_EQ(output.size(), test_data.size());
    
    for (size_t i = 0; i < test_data.size(); i++) {
        float expected = test_data[i] * gain;
        float actual;
        ASSERT_TRUE(output.try_pop(actual));
        EXPECT_FLOAT_EQ(actual, expected) << "Mismatch at index " << i;
    }
}

// Test GainBlock with complex
TEST_F(MathBlocksTest, GainBlockComplex) {
    const size_t buffer_size = 1024;
    const std::complex<float> gain(2.0f, 1.0f);
    
    GainBlock<std::complex<float>> gain_block("test_gain_complex", gain, buffer_size);
    cler::Channel<std::complex<float>> output(buffer_size);
    
    // Fill input with test data
    std::vector<std::complex<float>> test_data = {
        {1.0f, 0.0f}, {0.0f, 1.0f}, {1.0f, 1.0f}, {-1.0f, -1.0f}
    };
    
    for (const auto& value : test_data) {
        gain_block.in.push(value);
    }
    
    // Run the block
    auto result = gain_block.procedure(&output);
    EXPECT_TRUE(result.is_ok());
    
    // Verify output
    EXPECT_EQ(output.size(), test_data.size());
    
    for (size_t i = 0; i < test_data.size(); i++) {
        std::complex<float> expected = test_data[i] * gain;
        std::complex<float> actual;
        ASSERT_TRUE(output.try_pop(actual));
        EXPECT_FLOAT_EQ(actual.real(), expected.real()) << "Real mismatch at index " << i;
        EXPECT_FLOAT_EQ(actual.imag(), expected.imag()) << "Imag mismatch at index " << i;
    }
}

// Test ComplexToMagPhaseBlock in MagPhase mode
TEST_F(MathBlocksTest, ComplexDemuxMagPhase) {
    const size_t buffer_size = 1024;
    
    ComplexToMagPhaseBlock demux_block("test_demux", ComplexToMagPhaseBlock::Mode::MagPhase, buffer_size);
    cler::Channel<float> magnitude_out(buffer_size);
    cler::Channel<float> phase_out(buffer_size);
    
    // Fill input with test data
    std::vector<std::complex<float>> test_data = {
        {1.0f, 0.0f},     // magnitude=1, phase=0
        {0.0f, 1.0f},     // magnitude=1, phase=π/2
        {-1.0f, 0.0f},    // magnitude=1, phase=π
        {0.0f, -1.0f},    // magnitude=1, phase=-π/2
        {3.0f, 4.0f}      // magnitude=5, phase=atan2(4,3)
    };
    
    for (const auto& value : test_data) {
        demux_block.in.push(value);
    }
    
    // Run the block
    auto result = demux_block.procedure(&magnitude_out, &phase_out);
    EXPECT_TRUE(result.is_ok());
    
    // Verify output
    EXPECT_EQ(magnitude_out.size(), test_data.size());
    EXPECT_EQ(phase_out.size(), test_data.size());
    
    for (size_t i = 0; i < test_data.size(); i++) {
        float expected_mag = std::abs(test_data[i]);
        float expected_phase = std::arg(test_data[i]);
        
        float actual_mag, actual_phase;
        ASSERT_TRUE(magnitude_out.try_pop(actual_mag));
        ASSERT_TRUE(phase_out.try_pop(actual_phase));
        
        EXPECT_FLOAT_EQ(actual_mag, expected_mag) << "Magnitude mismatch at index " << i;
        EXPECT_FLOAT_EQ(actual_phase, expected_phase) << "Phase mismatch at index " << i;
    }
}

// Test ComplexToMagPhaseBlock in RealImag mode
TEST_F(MathBlocksTest, ComplexDemuxRealImag) {
    const size_t buffer_size = 1024;
    
    ComplexToMagPhaseBlock demux_block("test_demux", ComplexToMagPhaseBlock::Mode::RealImag, buffer_size);
    cler::Channel<float> real_out(buffer_size);
    cler::Channel<float> imag_out(buffer_size);
    
    // Fill input with test data
    std::vector<std::complex<float>> test_data = {
        {1.5f, 2.5f}, {-3.0f, 4.0f}, {0.0f, -1.0f}, {7.2f, 0.0f}
    };
    
    for (const auto& value : test_data) {
        demux_block.in.push(value);
    }
    
    // Run the block
    auto result = demux_block.procedure(&real_out, &imag_out);
    EXPECT_TRUE(result.is_ok());
    
    // Verify output
    EXPECT_EQ(real_out.size(), test_data.size());
    EXPECT_EQ(imag_out.size(), test_data.size());
    
    for (size_t i = 0; i < test_data.size(); i++) {
        float expected_real = test_data[i].real();
        float expected_imag = test_data[i].imag();
        
        float actual_real, actual_imag;
        ASSERT_TRUE(real_out.try_pop(actual_real));
        ASSERT_TRUE(imag_out.try_pop(actual_imag));
        
        EXPECT_FLOAT_EQ(actual_real, expected_real) << "Real mismatch at index " << i;
        EXPECT_FLOAT_EQ(actual_imag, expected_imag) << "Imag mismatch at index " << i;
    }
}

// Irregular batches over many ring wraps against the ideal phase: catches phase
// jumps at batch, wrap and resync boundaries, and long-term drift.
TEST_F(MathBlocksTest, FrequencyShiftMatchesIdealOscillator) {
    for (size_t buffer_size : {size_t{100}, size_t{1000}, size_t{8192}}) {
        const double shift_hz = 312345.0, rate_hz = 2.4e6;
        FrequencyShiftBlock block("shift", shift_hz, rate_hz, buffer_size);
        cler::Channel<std::complex<float>> output(buffer_size);
        std::mt19937 rng(7);
        std::uniform_int_distribution<size_t> batch(1, buffer_size);

        size_t in_index = 0, out_index = 0;
        double worst = 0.0;
        std::vector<std::complex<float>> scratch(8 * buffer_size);
        while (out_index < 1'000'000) {
            const size_t n = std::min(batch(rng), block.in.space());
            for (size_t i = 0; i < n; ++i, ++in_index) {
                scratch[i] = {1.0f + float(in_index % 7), float(in_index % 5) - 2.0f};
            }
            ASSERT_EQ(block.in.writeN(scratch.data(), n), n);
            ASSERT_TRUE(block.procedure(&output).is_ok());
            const size_t got = output.readN(scratch.data(), batch(rng));
            for (size_t i = 0; i < got; ++i, ++out_index) {
                const std::complex<double> x(1.0 + double(out_index % 7), double(out_index % 5) - 2.0);
                const double phase = std::fmod(shift_hz / rate_hz * out_index, 1.0) * 2.0 * M_PI;
                worst = std::max(worst, std::abs(std::complex<double>(scratch[i]) - x * std::polar(1.0, phase)));
            }
        }
        EXPECT_LT(worst, 1e-3) << "buffer_size " << buffer_size;
    }
}
