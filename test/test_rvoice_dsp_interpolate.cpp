/* FluidSynth - A Software Synthesizer
 *
 * Unit test for fluid_rvoice_dsp_interpolate()
 *
 * Key implementation details:
 *   - Sample values are left-shifted by 8 bits (both 16-bit and 24-bit)
 *   - Output is therefore scaled by 256 relative to input sample values
 *   - Boundary handling uses pre-loaded wrap-around values
 *   - Phase is stored as fixed-point with 32-bit fractional part
 */

#define NOMINMAX

#include "test.h"
#include "Wave_Sine_093.h"
#include "rvoice/fluid_rvoice.h"
#include "rvoice/fluid_rvoice_dsp_tables.h"
#include "rvoice/fluid_rvoice_dsp_sinc.hpp"
#include "sfloader/fluid_sfont.h"

#include <cstring>
#include <cmath>
#include <cstdlib>
#include <stdexcept>
#include <limits>
#include <array>
#include <algorithm>

/* ----- constants -------------------------------------------------------- */

static const int SAMPLE_SIZE = 64;
static const int LOOP_START = 8;
static const int LOOP_END = 24;
static const short CONST_VAL = 10000;

static const int RAMP_STEP_SMALL = 500;   /* Used in Test A, B, L */
static const int RAMP_STEP_LOOP = 2000;  /* Used in Test E */
static const short VAL_24BIT_MSB = 0x1234; /* Used in Test F */

/* The DSP implementation left-shifts samples by 8 bits (multiplies by 256) */
static const fluid_real_t DSP_SCALE = (fluid_real_t)256.0;

/* Compile-time range checks — sample values must not overflow short */
static_assert((SAMPLE_SIZE - 1) * RAMP_STEP_SMALL <= std::numeric_limits<short>::max(),
              "Ramp (small step) overflows short");
static_assert((LOOP_END - LOOP_START - 1) * RAMP_STEP_LOOP <= std::numeric_limits<short>::max(),
              "Loop ramp overflows short");
static_assert(CONST_VAL <= std::numeric_limits<short>::max(), "CONST_VAL overflows short");
static_assert(VAL_24BIT_MSB <= std::numeric_limits<short>::max(), "24-bit MSB overflows short");

/* ----- tolerances (in original sample units, before DSP scaling) -------- */

/* Polynomial interpolators (NONE, LINEAR, 4TH ORDER) are exact for their
 * respective polynomial degrees. */
static const fluid_real_t TOL_POLY = (fluid_real_t)0.01;

/* 7th-order sinc has energy smearing at fractional positions.
 * At integer positions it's more accurate, but fractional positions
 * can deviate. */
static const fluid_real_t TOL_SINC_INT = (fluid_real_t)2.5;    /* integer phase */
static const fluid_real_t TOL_SINC_FRAC = (fluid_real_t)13.0;  /* fractional phase */

/* ----- helpers ---------------------------------------------------------- */

static void setup_rvoice(fluid_rvoice_t* rvoice,
                         fluid_sample_t *sample,
                         short *data,
                         char *data24,
                         double           phase_float,
                         double           phase_incr,
                         int              start,
                         int              end,
                         int              loop_start,
                         int              loop_end,
                         int              has_looped,
                         fluid_interp     interp_method)
{
    memset(rvoice, 0, sizeof(*rvoice));
    memset(sample, 0, sizeof(*sample));

    sample->data = data;
    sample->data24 = data24;

    rvoice->dsp.sample = sample;
    rvoice->dsp.start = start;
    rvoice->dsp.end = end;
    rvoice->dsp.loopstart = loop_start;
    rvoice->dsp.loopend = loop_end;
    rvoice->dsp.has_looped = (char)has_looped;
    rvoice->dsp.interp_method = interp_method;

    fluid_phase_set_float(rvoice->dsp.phase, phase_float);
    rvoice->dsp.phase_incr = (fluid_real_t)phase_incr;
}

/* Simplified setup for common 16-bit case */
static void setup_rvoice_16bit(fluid_rvoice_t* rvoice,
                               fluid_sample_t *sample,
                               short *data,
                               double           phase_float,
                               double           phase_incr,
                               int              loop_start,
                               int              loop_end,
                               int              has_looped,
                               fluid_interp     interp_method)
{
    setup_rvoice(rvoice, sample, data, nullptr,
                 phase_float, phase_incr,
                 0, SAMPLE_SIZE - 1,
                 loop_start, loop_end,
                 has_looped, interp_method);
}

/**
 * Compare DSP output to expected value.
 * DSP output is scaled by 256 (left-shifted by 8 bits).
 */
static void test_sample_eq(fluid_real_t dsp_output,
                           fluid_real_t expected,
                           fluid_real_t tol,
                           int index = -1)
{
    fluid_real_t actual = dsp_output / DSP_SCALE;
    fluid_real_t diff = std::abs(actual - expected);

    if(diff > tol)
    {
        if(index >= 0)
        {
            fprintf(stderr, "FAIL at index %d: ", index);
        }
        else
        {
            fprintf(stderr, "FAIL: ");
        }

        fprintf(stderr, "dsp_output=%.1f, actual=%.1f, expected=%.1f, diff=%.1f, tol=%.1f\n",
                (double)dsp_output, (double)actual, (double)expected, (double)diff, (double)tol);
        TEST_ASSERT(0);
    }
}

static const char *interp_name(fluid_interp mode)
{
    switch(mode)
    {
    case FLUID_INTERP_NONE:
        return "NONE";

    case FLUID_INTERP_LINEAR:
        return "LINEAR";

    case FLUID_INTERP_4THORDER:
        return "4TH_ORDER";

    case FLUID_INTERP_MID:
        return "SINC_MID";

    case FLUID_INTERP_HIGH:
        return "SINC_HIGH";

    case FLUID_INTERP_HIGHEST:
        return "SINC_HIGHEST";

    default:
        throw std::logic_error("Unknown interpolation mode");
    }
}

static fluid_real_t get_tolerance(fluid_interp mode, bool fractional_phase = false)
{
    if(mode > FLUID_INTERP_4THORDER)
    {
        return fractional_phase ? TOL_SINC_FRAC : TOL_SINC_INT;
    }

    return TOL_POLY;
}

/**
 * Calculate how many output samples can be safely interpolated by a single interpolation call for non-looping samples.
 */
static int safe_verify_count(fluid_interp mode, int sample_end, double phase_start, double phase_incr)
{
    if(phase_start > sample_end)
    {
        throw std::runtime_error("Phase start exceeds safe limit for verification");
    }

    int count = (int)((sample_end - phase_start) / phase_incr) + 1;
    fluid_clip(count, 0, FLUID_BUFSIZE);
    return count;

}

/* =========================================================================
 * Test A – Integer-phase passthrough
 *
 * At 1:1 playback speed (phase_incr = 1.0, starting at integer phase),
 * the output must equal the input sample value (times DSP_SCALE).
 * ========================================================================= */
static void test_A_integer_phase_passthrough(void)
{
    printf("Test A: Integer-phase passthrough\n");

    /* Use small values to avoid overflow: max value = 63 * RAMP_STEP_SMALL = 31500 */
    std::array<short, SAMPLE_SIZE> data;

    for(int i = 0; i < SAMPLE_SIZE; i++)
    {
        data[i] = (short)(i * RAMP_STEP_SMALL);
    }

    /* Test all interpolation modes */
    constexpr const std::array<fluid_interp, 6> modes = { FLUID_INTERP_NONE,
                                                          FLUID_INTERP_LINEAR,
                                                          FLUID_INTERP_4THORDER,
                                                          FLUID_INTERP_MID,
                                                          FLUID_INTERP_HIGH,
                                                          FLUID_INTERP_HIGHEST
                                                        };

    for(size_t m = 0; m < FLUID_N_ELEMENTS(modes); m++)
    {
        fluid_rvoice_t  rvoice;
        fluid_sample_t  samp;
        std::array<fluid_real_t, FLUID_BUFSIZE> buf;
        buf.fill(0);

        /* Start far enough into the sample for modes that need look-behind samples */
        double start = 0.0;

        setup_rvoice_16bit(&rvoice, &samp, data.data(),
                           start, 1.0,
                           0, SAMPLE_SIZE,
                           0, modes[m]);

        int count = fluid_rvoice_dsp_interpolate_force_mode(&rvoice, buf.data(), 0, rvoice.dsp.interp_method);
        TEST_ASSERT(count > 0);

        int verify_count = safe_verify_count(modes[m], SAMPLE_SIZE - 1, start, 1.0);
        TEST_ASSERT(count == verify_count);

        fluid_real_t tol = get_tolerance(modes[m], false);

        for(int i = 0; i < verify_count; i++)
        {
            test_sample_eq(buf[i], (fluid_real_t)data[(int)start + i], tol, i);
        }

        printf("  %s: PASS (%d samples verified)\n", interp_name(modes[m]), verify_count);
    }
}

/* =========================================================================
 * Test B – Fractional-phase accuracy
 *
 * B1: NONE uses nearest-neighbor (round to nearest integer index)
 * B2: LINEAR and 4TH ORDER exactly reproduce linear ramps
 *
 * IMPORTANT: Use small ramp values to avoid short overflow!
 * Max short = 32767, so with 64 samples, max step = 32767/63 ≈ 520
 * ========================================================================= */
static void test_B_fractional_linear_ramp(void)
{
    printf("Test B: Fractional-phase linear ramp\n");

    /* Use step of RAMP_STEP_SMALL to stay well within short range: max = 63 * RAMP_STEP_SMALL = 31500 */
    const int ramp_step = RAMP_STEP_SMALL;
    std::array<short, SAMPLE_SIZE> data;

    for(int i = 0; i < SAMPLE_SIZE; i++)
    {
        data[i] = (short)(i * ramp_step);
    }

    const double phase_start = 5.0;
    const double phase_incr = 0.5;

    /* B1: NONE - nearest-neighbour */
    {
        fluid_rvoice_t  rvoice;
        fluid_sample_t  samp;
        std::array<fluid_real_t, FLUID_BUFSIZE> buf;
        buf.fill(0);

        setup_rvoice_16bit(&rvoice, &samp, data.data(),
                           phase_start, phase_incr,
                           0, SAMPLE_SIZE,
                           0, FLUID_INTERP_NONE);

        int count = fluid_rvoice_dsp_interpolate_force_mode(&rvoice, buf.data(), 0, rvoice.dsp.interp_method);
        TEST_ASSERT(count > 0);

        int verify_count = safe_verify_count(FLUID_INTERP_NONE, SAMPLE_SIZE - 1, phase_start, phase_incr);
        TEST_ASSERT(count == verify_count);

        for(int i = 0; i < verify_count; i++)
        {
            double phase = phase_start + i * phase_incr;
            int nearest = (int)(phase + 0.5);

            test_sample_eq(buf[i], (fluid_real_t)data[nearest], TOL_POLY, i);
        }

        printf("  NONE (nearest): PASS (%d samples verified)\n", verify_count);
    }

    /* B2: LINEAR and 4TH ORDER - exact linear reproduction */
    constexpr const std::array<fluid_interp, 2> poly_modes = { FLUID_INTERP_LINEAR, FLUID_INTERP_4THORDER };

    for(size_t m = 0; m < FLUID_N_ELEMENTS(poly_modes); m++)
    {
        fluid_rvoice_t  rvoice;
        fluid_sample_t  samp;
        std::array<fluid_real_t, FLUID_BUFSIZE> buf;
        buf.fill(0);

        setup_rvoice_16bit(&rvoice, &samp, data.data(),
                           phase_start, phase_incr,
                           0, SAMPLE_SIZE,
                           0, poly_modes[m]);

        int count = fluid_rvoice_dsp_interpolate_force_mode(&rvoice, buf.data(), 0, rvoice.dsp.interp_method);
        TEST_ASSERT(count > 0);

        int verify_count = safe_verify_count(poly_modes[m], SAMPLE_SIZE - 1, phase_start, phase_incr);
        TEST_ASSERT(count == verify_count);

        for(int i = 0; i < verify_count; i++)
        {
            double phase = phase_start + i * phase_incr;
            auto expected = (fluid_real_t)(phase * ramp_step);
            test_sample_eq(buf[i], expected, TOL_POLY, i);
        }

        printf("  %s: PASS (%d samples verified)\n", interp_name(poly_modes[m]), verify_count);
    }
}

/* =========================================================================
 * Test C – Constant-sample accuracy (DC gain = 1)
 *
 * All interpolators must have unity DC gain: constant input → constant output.
 * ========================================================================= */
static void test_C_constant_sample(void)
{
    printf("Test C: Constant sample (DC gain = 1)\n");

    std::array<short, SAMPLE_SIZE> data;
    data.fill(CONST_VAL);

    constexpr const std::array<fluid_interp, 6> modes = { FLUID_INTERP_NONE,
                                                          FLUID_INTERP_LINEAR,
                                                          FLUID_INTERP_4THORDER,
                                                          FLUID_INTERP_MID,
                                                          FLUID_INTERP_HIGH,
                                                          FLUID_INTERP_HIGHEST
                                                        };

    /* Fractional phase */
    printf("  Fractional phase\n");

    for(size_t m = 0; m < FLUID_N_ELEMENTS(modes); m++)
    {
        fluid_rvoice_t  rvoice;
        fluid_sample_t  samp;
        std::array<fluid_real_t, FLUID_BUFSIZE> buf;
        buf.fill(0);

        /* Start well into interior for all modes */
        setup_rvoice_16bit(&rvoice, &samp, data.data(),
                           10.0, 0.7,
                           0, SAMPLE_SIZE,
                           0, modes[m]);

        int count = fluid_rvoice_dsp_interpolate_force_mode(&rvoice, buf.data(), 0, rvoice.dsp.interp_method);
        TEST_ASSERT(count > 0);

        int verify_count = safe_verify_count(modes[m], SAMPLE_SIZE - 1, 10.0, 0.7);
        TEST_ASSERT(count == verify_count);

        fluid_real_t tol = get_tolerance(modes[m], true);

        for(int i = 0; i < verify_count; i++)
        {
            test_sample_eq(buf[i], (fluid_real_t)CONST_VAL, tol, i);
        }

        printf("    %s: PASS (%d samples verified)\n", interp_name(modes[m]), verify_count);
    }
}

/* =========================================================================
 * Test D – Loop-boundary correctness with constant sample
 *
 * When looping, the interpolators must fetch wrap-around samples from the
 * loop start when they need samples beyond loop end. The implementation
 * pre-loads boundary values into local variables (end_point1, end_point2).
 * ========================================================================= */
static void test_D_loop_boundary_constant_sample(void)
{
    printf("Test D: Loop boundary (constant sample)\n");

    std::array<short, SAMPLE_SIZE> data;
    data.fill(CONST_VAL);

    const double phase_start = (double)(LOOP_END - 4);
    const double phase_incr = 0.6;

    constexpr const std::array<fluid_interp, 6> modes = { FLUID_INTERP_NONE,
                                                          FLUID_INTERP_LINEAR,
                                                          FLUID_INTERP_4THORDER,
                                                          FLUID_INTERP_MID,
                                                          FLUID_INTERP_HIGH,
                                                          FLUID_INTERP_HIGHEST
                                                        };

    printf("  D1: first loop crossing (has_looped=0)\n");

    for(size_t m = 0; m < FLUID_N_ELEMENTS(modes); m++)
    {
        fluid_rvoice_t  rvoice;
        fluid_sample_t  samp;
        std::array<fluid_real_t, FLUID_BUFSIZE> buf;
        buf.fill(0);

        setup_rvoice_16bit(&rvoice, &samp, data.data(),
                           phase_start, phase_incr,
                           LOOP_START, LOOP_END,
                           0, modes[m]);

        int count = fluid_rvoice_dsp_interpolate_force_mode(&rvoice, buf.data(), /*looping=*/1, rvoice.dsp.interp_method);
        TEST_ASSERT(count == FLUID_BUFSIZE);

        fluid_real_t tol = get_tolerance(modes[m], true);

        for(int i = 0; i < count; i++)
        {
            test_sample_eq(buf[i], (fluid_real_t)CONST_VAL, tol, i);
        }

        TEST_ASSERT(rvoice.dsp.has_looped == 1);
        printf("    %s: PASS\n", interp_name(modes[m]));
    }
}

/* =========================================================================
 * Test E – Loop-boundary wrap with ramp (LINEAR)
 *
 * Verify that wrap-around samples come from the correct loop positions.
 * ========================================================================= */
static void test_E_loop_boundary_ramp_wrap(void)
{
    printf("Test E: Loop boundary wrap (periodic ramp)\n");

    const int loop_len = LOOP_END - LOOP_START;
    const int ramp_step = RAMP_STEP_LOOP;  /* Safe: max = 15 * RAMP_STEP_LOOP = 30000 < 32767 */

    std::array<short, SAMPLE_SIZE> data;

    for(int i = 0; i < SAMPLE_SIZE; i++)
    {
        int rel = ((i - LOOP_START) % loop_len + loop_len) % loop_len;
        data[i] = (short)(rel * ramp_step);
    }

    const double phase_start = (double)(LOOP_END - 2);
    const double phase_incr = 0.25;

    // We're skipping the sinc interpolation modes here, as a proper implementation would require either calling
    // fluid_interp_sinc_kernel() directly (causing the test to reuse logic that it should actually validate against)
    // or to duplicate the logic fluid_interp_sinc_kernel() here, which would be an overkill for this test.
    constexpr const std::array<fluid_interp, 3> modes = { FLUID_INTERP_LINEAR,
                                                          FLUID_INTERP_4THORDER,
                                                          FLUID_INTERP_NONE,
                                                        };

    for(size_t m = 0; m < FLUID_N_ELEMENTS(modes); m++)
    {
        fluid_rvoice_t  rvoice;
        fluid_sample_t  samp;
        std::array<fluid_real_t, FLUID_BUFSIZE> buf;
        buf.fill(0);

        setup_rvoice_16bit(&rvoice, &samp, data.data(),
                           phase_start, phase_incr,
                           LOOP_START, LOOP_END,
                           1, modes[m]);

        int count = fluid_rvoice_dsp_interpolate_force_mode(&rvoice, buf.data(), /*looping=*/1, rvoice.dsp.interp_method);
        TEST_ASSERT(count == FLUID_BUFSIZE);

        double phase_d = phase_start;
#if 0
        if(modes[m] == FLUID_INTERP_7THORDER)
        {
            /* The 7th-order DSP adds 0.5 to the phase before computing the
             * index and fractional part (to center the filter on the 4th tap).
             * See: fluid_phase_incr(dsp_phase, 0x80000000)
             * Mirror that here so we use the same index, samples, and table row. */
            phase_d += 0.5f;
        }
#endif
        for(int i = 0; i < count; i++)
        {
            int idx = (int)phase_d;
            double frac = phase_d - idx;

            while(idx >= LOOP_END)
            {
                idx -= loop_len;
            }

            while(idx < LOOP_START)
            {
                idx += loop_len;
            }

            /* Helper: get a sample at position idx + k, loop-wrapped */
            auto s = [&](int k) -> fluid_real_t
            {
                k += idx;

                while(k >= LOOP_END)
                {
                    k -= loop_len;
                }

                while(k < LOOP_START)
                {
                    k += loop_len;
                }

                return (fluid_real_t)data[k];
            };

            fluid_real_t expected = 0;

            switch(modes[m])
            {
            case FLUID_INTERP_NONE:
                expected = (frac < 0.5) ? s(0) : s(1);
                break;

            case FLUID_INTERP_LINEAR:
                expected = s(0) + (fluid_real_t)frac * (s(1) - s(0));
                break;

            case FLUID_INTERP_4THORDER:
            {
                /* Compute Catmull-Rom spline coefficients, aka cubic interpolation */
                const fluid_real_t x = frac;
                const fluid_real_t x2 = x * x;
                const fluid_real_t x3 = x2 * x;
                const fluid_real_t halfx = 0.5f * x;

                expected =
                    (-halfx + x2 - 0.5f * x3) * s(-1)
                    + (1.0f - 2.5f * x2 + 1.5f * x3) * s(0)
                    + (halfx + 2.0f * x2 - 1.5f * x3) * s(1)
                    + (-0.5f * x2 + 0.5f * x3) * s(2);
            }
            break;

            default:
                throw std::logic_error("interpolation mode not implemented");
            }

            test_sample_eq(buf[i], expected, TOL_POLY, i);

            phase_d += phase_incr;

            while(phase_d >= (double)LOOP_END)
            {
                phase_d -= loop_len;
            }
        }

        printf("  %s: PASS (%d samples)\n", interp_name(modes[m]), count);
    }
}

/* =========================================================================
 * Test F – 24-bit sample path
 *
 * Verifies that 24-bit samples (16-bit MSB + 8-bit LSB) are correctly
 * combined and interpolated. Both 16-bit and 24-bit paths shift left by 8.
 * ========================================================================= */
static void test_F_24bit_samples(void)
{
    printf("Test F: 24-bit sample path\n");

    std::array<short, SAMPLE_SIZE> data16;
    std::array<char, SAMPLE_SIZE>  data24;

    /* Create 24-bit constant sample: (data16 << 8) | (data24 & 0xFF)
     * Use value 0x123456 = 1193046
     * After left-shift by 8 in get_sample24: 0x12345600 = 305419776 */
    const int32_t val24_input = 0x1234;  /* Use smaller value to avoid overflow issues */
    data16.fill((short)val24_input);
    data24.fill((char)0x56);

    /* The 24-bit value assembled is: (0x1234 << 8) | 0x56 = 0x123456 */
    constexpr const auto expected_24bit = (fluid_real_t)0x123456;

    constexpr const std::array<fluid_interp, 6> modes = { FLUID_INTERP_NONE,
                                                          FLUID_INTERP_LINEAR,
                                                          FLUID_INTERP_4THORDER,
                                                          FLUID_INTERP_MID,
                                                          FLUID_INTERP_HIGH,
                                                          FLUID_INTERP_HIGHEST
                                                        };

    for(size_t m = 0; m < FLUID_N_ELEMENTS(modes); m++)
    {
        fluid_rvoice_t  rvoice;
        fluid_sample_t  samp;
        std::array<fluid_real_t, FLUID_BUFSIZE> buf;
        buf.fill(0);

        double start = 1.0;

        setup_rvoice(&rvoice, &samp, data16.data(), data24.data(),
                     start, 1.0,
                     0, SAMPLE_SIZE - 1,
                     0, SAMPLE_SIZE,
                     0, modes[m]);

        int count = fluid_rvoice_dsp_interpolate_force_mode(&rvoice, buf.data(), 0, rvoice.dsp.interp_method);
        TEST_ASSERT(count > 0);

        /* For 24-bit, the output is the assembled 24-bit value (no additional scaling
         * beyond what's already in get_sample24 which just assembles the bits) */
        fluid_real_t tol = 1.0;

        int verify_count = safe_verify_count(modes[m], SAMPLE_SIZE - 1, start, 1.0);
        TEST_ASSERT(count == verify_count);

        for(int i = 0; i < verify_count; i++)
        {
            /* 24-bit output is NOT divided by DSP_SCALE - compare directly */
            fluid_real_t diff = std::abs(buf[i] - expected_24bit);

            if(diff > tol)
            {
                fprintf(stderr, "FAIL at index %d: dsp_output=%.1f, expected=%.1f, diff=%.1f, tol=%.1f\n",
                        i, (double)buf[i], (double)expected_24bit, (double)diff, (double)tol);
                TEST_ASSERT(0);
            }
        }

        printf("  %s: PASS (%d samples verified)\n", interp_name(modes[m]), verify_count);
    }
}

/* =========================================================================
 * Test G – High playback rate (pitch up)
 * ========================================================================= */
static void test_G_high_playback_rate(void)
{
    printf("Test G: High playback rate (pitch up)\n");

    std::array<short, SAMPLE_SIZE> data;
    data.fill(CONST_VAL);

    constexpr const std::array<double, 6> rates = { 2.0, 3.0, 4.0, 16.0, 128.0, 8192.0 };

    constexpr const std::array<fluid_interp, 6> modes = { FLUID_INTERP_NONE,
                                                          FLUID_INTERP_LINEAR,
                                                          FLUID_INTERP_4THORDER,
                                                          FLUID_INTERP_MID,
                                                          FLUID_INTERP_HIGH,
                                                          FLUID_INTERP_HIGHEST
                                                        };

    /* G1: Non-looping */
    printf("  G1: Non-looping\n");

    for(size_t r = 0; r < FLUID_N_ELEMENTS(rates); r++)
    {
        printf("    Rate %.1fx:\n", rates[r]);

        for(size_t m = 0; m < FLUID_N_ELEMENTS(modes); m++)
        {
            fluid_rvoice_t  rvoice;
            fluid_sample_t  samp;
            std::array<fluid_real_t, FLUID_BUFSIZE> buf;
            buf.fill(0);

            double start = 0.0;

            setup_rvoice_16bit(&rvoice, &samp, data.data(),
                               start, rates[r],
                               0, SAMPLE_SIZE,
                               0, modes[m]);

            int count = fluid_rvoice_dsp_interpolate_force_mode(&rvoice, buf.data(), 0, rvoice.dsp.interp_method);
            TEST_ASSERT(count > 0);
            TEST_ASSERT(count < FLUID_BUFSIZE);

            int verify_count = safe_verify_count(modes[m], SAMPLE_SIZE - 1, start, rates[r]);
            TEST_ASSERT(count == verify_count);

            fluid_real_t tol = get_tolerance(modes[m], false);

            for(int i = 0; i < verify_count; i++)
            {
                test_sample_eq(buf[i], (fluid_real_t)CONST_VAL, tol, i);
            }

            printf("      %s: PASS (%d samples verified)\n", interp_name(modes[m]), count);
        }
    }

    /* G2: Looping – same rates, but with a loop region (steady-state, has_looped=1).
     * All data is CONST_VAL so the output must be CONST_VAL regardless of how many
     * times the phase wraps around the loop per output sample. */
    printf("  G2: Looping\n");

    for(size_t r = 0; r < FLUID_N_ELEMENTS(rates); r++)
    {
        printf("    Rate %.1fx:\n", rates[r]);

        for(size_t m = 0; m < FLUID_N_ELEMENTS(modes); m++)
        {
            fluid_rvoice_t  rvoice;
            fluid_sample_t  samp;
            std::array<fluid_real_t, FLUID_BUFSIZE> buf;
            buf.fill(0);

            setup_rvoice_16bit(&rvoice, &samp, data.data(),
                               (double)LOOP_START, rates[r],
                               LOOP_START, LOOP_END,
                               1, modes[m]);

            int count = fluid_rvoice_dsp_interpolate_force_mode(&rvoice, buf.data(), /*looping=*/1, rvoice.dsp.interp_method);
            TEST_ASSERT(count == FLUID_BUFSIZE);

            fluid_real_t tol = get_tolerance(modes[m], false);

            for(int i = 0; i < count; i++)
            {
                test_sample_eq(buf[i], (fluid_real_t)CONST_VAL, tol, i);
            }

            printf("      %s: PASS (%d samples verified)\n", interp_name(modes[m]), count);
        }
    }
}

/* =========================================================================
 * Test H – Short loops
 *
 * Loops from FLUID_MIN_LOOP_SIZE up to (and slightly beyond) the stencil size
 * of the interpolator. Every tap must wrap modulo loop_len within
 * [loopstart, loopend), and the phase must wrap once its index reaches loopend.
 * The sample around the loop is poisoned, so any read outside the loop leaks.
 *
 * H1: Constant inside the loop        → output == constant
 * H2: One sine cycle per loop         → output == same cycle tiled to a loop >= stencil size
 * ========================================================================= */
static void test_H_short_loops(void)
{
    printf("Test H: Short loops\n");

    constexpr int PAD = 32; /* larger than the widest sinc stencil */
    constexpr int MAX_LOOP_LEN = 64;
    constexpr int TOTAL = PAD + MAX_LOOP_LEN + PAD;
    constexpr int loop_start = PAD;
    constexpr short POISON = -20000;
    constexpr int ITERATIONS = 8;

    struct
    {
        fluid_interp mode;
        int order;
    } tests[] =
    {
        { FLUID_INTERP_NONE,     1 },
        { FLUID_INTERP_LINEAR,   2 },
        { FLUID_INTERP_4THORDER, 4 },
        { FLUID_INTERP_MID,      11},
        { FLUID_INTERP_HIGH,     17},
        { FLUID_INTERP_HIGHEST,  25},
    };

    // Use non-integer increments to give misread taps a weight.
    // 0.1: the value from #1955: Small steps put several output samples inside each guard sub-region (start_index + i, end_index + 1 + e), so every step of the left and right guard loops gets exercised. It also reproduces the reported dead zone and the skipped loop start.
    // 0.37: a step that doesn't divide evenly into the loop lengths or into 1. Successive fractions keep landing on different interpolation table rows, and each loop wrap happens at a different fraction
    // 1.7: larger than 1, so one step can jump over whole guard sub-regions, and some regions get zero steps
    constexpr const std::array<double, 3> incrs = { 0.1, 0.37, 1.7 };

    using out_buf_t = std::array<fluid_real_t, ITERATIONS * FLUID_BUFSIZE>;

    auto render = [&](short *data, int loop_len, double incr, fluid_interp mode, out_buf_t &out)
    {
        const int loop_end = loop_start + loop_len;
        fluid_rvoice_t  rvoice;
        fluid_sample_t  samp;
        out.fill(0);

        setup_rvoice(&rvoice, &samp, data, nullptr,
                     (double)loop_start, incr,
                     0, TOTAL - 1,
                     loop_start, loop_end,
                     1, mode);

        for(int iter = 0; iter < ITERATIONS; iter++)
        {
            int count = fluid_rvoice_dsp_interpolate_force_mode(&rvoice, out.data() + iter * FLUID_BUFSIZE, /*looping=*/1, mode);
            TEST_ASSERT(count == FLUID_BUFSIZE);

            const unsigned int index = fluid_phase_index(rvoice.dsp.phase);

            if(index < (unsigned)loop_start || index >= (unsigned)loop_end)
            {
                fprintf(stderr, "FAIL: %s (loop_len=%d, incr=%.2f): phase index %u outside [%d, %d)\n",
                        interp_name(mode), loop_len, incr, index, loop_start, loop_end);
                TEST_ASSERT(0);
            }
        }
    };

    for(size_t t = 0; t < FLUID_N_ELEMENTS(tests); t++)
    {
        const fluid_interp mode = tests[t].mode;
        const int order = tests[t].order;
        const fluid_real_t tol = get_tolerance(mode, true);

        printf("  %s:\n", interp_name(mode));

        for(int loop_len = FLUID_MIN_LOOP_SIZE; loop_len <= order + 1; loop_len++)
        {
            /* number of cycles to make the reference loop at least as long as the stencil */
            const int tiles = (order + loop_len - 1) / loop_len;
            TEST_ASSERT(tiles * loop_len <= MAX_LOOP_LEN);

            for(double incr : incrs)
            {
                std::array<short, TOTAL> data;
                out_buf_t out;

                /* H1: constant loop */
                data.fill(POISON);
                std::fill(data.begin() + loop_start, data.begin() + loop_start + loop_len, CONST_VAL);

                render(data.data(), loop_len, incr, mode, out);

                for(size_t i = 0; i < out.size(); i++)
                {
                    test_sample_eq(out[i], (fluid_real_t)CONST_VAL, tol, (int)i);
                }

                /* H2: single sine cycle vs. the same cycle tiled */
                if(tiles > 1)
                {
                    out_buf_t ref;

                    data.fill(POISON);
                    for(int i = 0; i < tiles * loop_len; i++)
                    {
                        data[loop_start + i] = (short)std::lrint(10000.0 * std::sin(2.0 * M_PI * (i % loop_len) / loop_len + 0.5));
                    }

                    render(data.data(), tiles * loop_len, incr, mode, ref);
                    render(data.data(), loop_len, incr, mode, out);

                    for(size_t i = 0; i < out.size(); i++)
                    {
                        test_sample_eq(out[i], ref[i] / DSP_SCALE, TOL_POLY, (int)i);
                    }
                }
            }

            printf("    loop_len=%d: PASS\n", loop_len);
        }
    }
}

/* =========================================================================
 * Test I – Silence rendering
 * ========================================================================= */
static void test_I_silence_rendering(void)
{
    printf("Test I: Silence rendering\n");

    std::array<short, SAMPLE_SIZE> data;

    for(int i = 0; i < SAMPLE_SIZE; i++)
    {
        data[i] = (short)(i * RAMP_STEP_SMALL);
    }

    /* I1: Non-looping */
    {
        fluid_rvoice_t  rvoice;
        fluid_sample_t  samp;

        setup_rvoice_16bit(&rvoice, &samp, data.data(),
                           0.0, 1.0,
                           0, SAMPLE_SIZE,
                           0, FLUID_INTERP_NONE);

        int count = fluid_rvoice_dsp_silence(&rvoice, nullptr, /*looping=*/0);
        TEST_ASSERT(count == SAMPLE_SIZE);
        TEST_ASSERT(fluid_phase_index(rvoice.dsp.phase) == SAMPLE_SIZE);
        TEST_ASSERT(fluid_phase_fract(rvoice.dsp.phase) == 0);

        printf("  Non-looping: PASS (%d samples processed)\n", count);
    }

    /* I2: Looping */
    {
        fluid_rvoice_t  rvoice;
        fluid_sample_t  samp;
        constexpr double phase_incr = 0.5;

        setup_rvoice_16bit(&rvoice, &samp, data.data(),
                           (double)(LOOP_END - 2), phase_incr,
                           LOOP_START, LOOP_END,
                           0, FLUID_INTERP_NONE);

        int count = fluid_rvoice_dsp_silence(&rvoice, nullptr, /*looping=*/1);
        TEST_ASSERT(count == FLUID_BUFSIZE);
        TEST_ASSERT(fluid_phase_index(rvoice.dsp.phase) == 22 /*phase start*/ + ((unsigned)(FLUID_BUFSIZE*phase_incr) % (LOOP_END-LOOP_START)));
        TEST_ASSERT(fluid_phase_fract(rvoice.dsp.phase) == 0);

        TEST_ASSERT(rvoice.dsp.has_looped == 1);
        printf("  Looping: PASS (%d samples processed)\n", count);
    }
}

/* =========================================================================
 * Test J – Phase accumulation over multiple buffers
 * ========================================================================= */
static void test_J_phase_accumulation(void)
{
    printf("Test J: Phase accumulation\n");

    std::array<short, SAMPLE_SIZE> data;
    data.fill(CONST_VAL);

    const double phase_incr = 0.123456789;

    fluid_rvoice_t  rvoice;
    fluid_sample_t  samp;

    setup_rvoice_16bit(&rvoice, &samp, data.data(),
                       (double)LOOP_START, phase_incr,
                       LOOP_START, LOOP_END,
                       1, FLUID_INTERP_LINEAR);

    for(int iter = 0; iter < 100; iter++)
    {
        std::array<fluid_real_t, FLUID_BUFSIZE> buf;
        buf.fill(0);

        int count = fluid_rvoice_dsp_interpolate_force_mode(&rvoice, buf.data(), /*looping=*/1, rvoice.dsp.interp_method);
        TEST_ASSERT(count == FLUID_BUFSIZE);

        for(int i = 0; i < count; i++)
        {
            test_sample_eq(buf[i], (fluid_real_t)CONST_VAL, TOL_POLY, i);
        }
    }

    unsigned int phase_idx = fluid_phase_index(rvoice.dsp.phase);
    TEST_ASSERT(phase_idx >= (unsigned)LOOP_START);
    TEST_ASSERT(phase_idx < (unsigned)LOOP_END);

    printf("  100 iterations: PASS (final phase index: %u)\n", phase_idx);
}

/* =========================================================================
 * Test K – Non-looping end-of-sample behavior
 * ========================================================================= */
static void test_K_end_of_sample(void)
{
    printf("Test K: End-of-sample behavior\n");

    std::array<short, SAMPLE_SIZE> data;
    data.fill(CONST_VAL);

    const fluid_interp modes[] = { FLUID_INTERP_NONE,
                                   FLUID_INTERP_LINEAR,
                                   FLUID_INTERP_4THORDER,
                                   FLUID_INTERP_MID,
                                   FLUID_INTERP_HIGH,
                                   FLUID_INTERP_HIGHEST
                                 };

    for(size_t m = 0; m < FLUID_N_ELEMENTS(modes); m++)
    {
        fluid_rvoice_t  rvoice;
        fluid_sample_t  samp;
        std::array<fluid_real_t, FLUID_BUFSIZE> buf;
        buf.fill(0);

        double start = SAMPLE_SIZE - 10.0;

        setup_rvoice_16bit(&rvoice, &samp, data.data(),
                           start, 1.0,
                           0, SAMPLE_SIZE,
                           0, modes[m]);

        int count = fluid_rvoice_dsp_interpolate_force_mode(&rvoice, buf.data(), /*looping=*/0, rvoice.dsp.interp_method);

        TEST_ASSERT(count > 0);
        TEST_ASSERT(count < FLUID_BUFSIZE);
        TEST_ASSERT(count <= 12);

        printf("  %s: PASS (returned %d samples from position %.0f)\n",
               interp_name(modes[m]), count, start);
    }
}

/* =========================================================================
 * Test L – Sinc kernel centering
 *
 * Directly exercises fluid_interp_sinc_kernel<N>() to verify that the center
 * position is computed correctly for both odd and even SINC_ORDERs.
 *
 * Core property exploited:
 *   After the +0.5 phase advance in the DSP loop, x = fract(phase) = 0.5
 *   means the true playback position falls exactly on s[half]... at least for odd orders.
 *   For a unit impulse at s[half] the kernel must therefore return exactly 1.0:
 *     sinc(0) = 1,  sinc(n*pi) = 0  for all non-zero integers n.
 *
 * Sub-tests per order:
 *   L1 – Unit impulse at s[half], x=0.5   →  result == 1.0
 *   L2 – Unit impulse, x=0.0              →  result < 1.0  (sanity: non-trivial)
 *   L3 – Constant (DC) input              →  result == DC for any x  (unity gain)
 *   L4 – Impulse at s[half], sweep x      →  peak is at x=0.5, not elsewhere
 * ========================================================================= */
template<int N>
static void test_L_order()
{
    constexpr int half = N / 2;
    auto get_center = []()
    {
        // A dsp_phase of 0 can be seen as interpolating for the center sample
        double center = 0;

        if(N % 2 == 0)
        {
            // For even orders, there is no true "center" sample, because the center falls in between two samples.
            // The kernel compensates for that by subtracting an additional 0.5 in this case, hence we add 0.5
            // to the center
            center += 0.5;
        }

        // The sinc interpolator adds an unconditional 1/2 sample shift, which we have to account for here as well.
        center += 0.5;
        return (fluid_real_t)center;
    };

    /* L1: unit impulse at s[half], x=0.5 must give 1.0 */
    {
        std::array<fluid_real_t, N> s;
        s.fill(0.0f);
        s[half] = 1.0f;
        fluid_real_t result = fluid_interp_sinc_kernel<N>(s, get_center());
        fluid_real_t diff = std::fabs(result - 1.0f);

        if(diff > (fluid_real_t)1e-5)
        {
            fprintf(stderr, "FAIL L1 (order=%d): impulse@s[%d] x=0.5 -> %.8f (expected 1.0, diff=%.2e)\n",
                    N, half, (double)result, (double)diff);
            TEST_ASSERT(0);
        }

        printf("    L1 (order=%d) impulse@s[half] x=0.5: PASS (result=%.8f)\n", N, (double)result);
    }

    /* L2: same impulse at x=0.0 must give something < 1.0 (non-trivial kernel) */
    if(N > 1)
    {
        std::array<fluid_real_t, N> s;
        s.fill(0.0f);
        s[half] = 1.0f;
        fluid_real_t result = fluid_interp_sinc_kernel<N>(s, 0.0f);

        if(result >= 1.0f - (fluid_real_t)1e-5)
        {
            fprintf(stderr, "FAIL L2 (order=%d): kernel appears trivial at x=0.0 (result=%.8f)\n",
                    N, (double)result);
            TEST_ASSERT(0);
        }

        printf("    L2 (order=%d) impulse@s[half] x=0.0: PASS (result=%.8f, confirms non-trivial)\n",
               N, (double)result);
    }

    /* L3: constant (DC) input must reproduce the constant for all x */
    {
        const fluid_real_t DC = 12345.0f;
        std::array<fluid_real_t, N> s;
        s.fill(DC);
        const float x_vals[] = { 0.0f, 0.1f, 0.25f, 0.5f, 0.75f, 0.9f, 0.999f };

        for(float xv : x_vals)
        {
            fluid_real_t result = fluid_interp_sinc_kernel<N>(s, (fluid_real_t)xv);
            fluid_real_t diff = std::fabs(result - DC);

            if(diff > (fluid_real_t)1e-2 * DC)
            {
                fprintf(stderr, "FAIL L3 (order=%d): DC x=%.3f -> %.1f (expected %.1f, diff=%.2e)\n",
                        N, (double)xv, (double)result, (double)DC, (double)diff);
                TEST_ASSERT(0);
            }
        }

        printf("    L3 (order=%d) DC gain: PASS\n", N);
    }

    /* L4: sweep x in [0, 1) — the peak response to an impulse at s[half]
     * must occur at x=0.5, not at any other tabulated position. */
    {
        std::array<fluid_real_t, N> s;
        s.fill(0.0f);
        s[half] = 1.0f;

        const fluid_real_t peak = fluid_interp_sinc_kernel<N>(s, get_center());
        bool found_higher = false;

        for(int step = 0; step <= 100; step++)
        {
            float xv = step / 100.0f;

            if(xv >= 1.0f)
            {
                xv = 0.999f;
            }

            fluid_real_t v = fluid_interp_sinc_kernel<N>(s, (fluid_real_t)xv);

            if(v > peak + (fluid_real_t)1e-5)
            {
                fprintf(stderr, "FAIL L4 (order=%d): peak not at x=0.5 "
                                "(x=%.3f gives %.8f > peak %.8f)\n",
                        N, (double)xv, (double)v, (double)peak);
                found_higher = true;
            }
        }

        TEST_ASSERT(!found_higher);
        printf("    L4 (order=%d) peak at x=0.5: PASS\n", N);
    }
}

static void test_L_sinc_kernel_centering(void)
{
    printf("Test L: Sinc kernel centering\n");
    printf("  Odd orders:\n");
    test_L_order<1>();
    test_L_order<3>();
    test_L_order<5>();
    test_L_order<7>();
    test_L_order<9>();
    test_L_order<11>();
    test_L_order<13>();
    test_L_order<15>();
    test_L_order<17>();
    test_L_order<19>();

    printf("  Even orders:\n");
    /* N=2 is omitted: with only 2 taps the windowed-sinc degenerates into a
     * near-linear extrapolator whose normalized coefficients overshoot for
     * x > 0.5.  This is a property of the kernel shape (not a centering
     * bug) and N=2 is not a realistic interpolation order. */
    test_L_order<4>();
    test_L_order<6>();
    test_L_order<8>();
    test_L_order<10>();
    test_L_order<12>();
    test_L_order<14>();
    test_L_order<16>();
    test_L_order<18>();
    test_L_order<20>();
}

/**
 * Fit  y(p) = A * sin(2π·p/loop_len + φ)  to samples[loop_start .. loop_start+loop_len-1].
 *
 * Uses the DFT identity for a single frequency:
 *   B = (2/N) Σ y[p] sin(ω·p),  C = (2/N) Σ y[p] cos(ω·p)
 *   A = √(B²+C²),  φ = atan2(C, B)
 *
 * This is an exact LSQ fit when the data contains exactly one period.
 */
static void sine_fit_loop(const short* samples, int loop_start, int loop_len,
                          double *out_A, double *out_phi)
{
    const double omega = 2.0 * M_PI / loop_len;
    double B = 0.0, C = 0.0;

    for(int p = 0; p < loop_len; p++)
    {
        double s = (double)samples[loop_start + p];
        B += s * std::sin(omega * p);
        C += s * std::cos(omega * p);
    }

    B *= 2.0 / loop_len;
    C *= 2.0 / loop_len;
    *out_A   = std::sqrt(B * B + C * C);
    *out_phi = std::atan2(C, B);
}

/* =========================================================================
 * Test M – Sine wave interpolation (Wave_Sine_093.h)
 *
 * The sample data is a real 44 kHz, 16-bit sine wave with a forward loop
 * spanning samples 38–62 inclusive (25 samples = one period).
 *
 * M1: Constant phase_incr = 1.0 (1:1 playback) across 3 buffer calls.
 *     At every integer phase position the DSP output must equal the stored
 *     sample value, exercising loop wrap-around across all four modes.
 *
 * M2: Phase ramp (pitch sweep) — phase_incr steps from 1.0 to 2.0 in 11
 *     calls of 0.1 each, simulating a one-octave upward glide.  Each output
 *     sample is compared against a procedurally computed sine whose
 *     amplitude and phase are determined by a least-squares fit to the loop
 *     region.
 * ========================================================================= */
static void test_M_sine_wave_interpolation(void)
{
    printf("Test M: Sine wave interpolation (Wave_Sine_093)\n");

    /* Audio data from Wave_Sine_093.h (wave_sine_093[71]).
     * Copy to a short[] buffer accepted by the DSP helpers. */
    constexpr int SINE_N        = 71;
    constexpr int SINE_LS       = (int)AUDIO_SAMPLES_LOOP0_START;      /* 38, inclusive */
    constexpr int SINE_LE       = (int)AUDIO_SAMPLES_LOOP0_END + 1;    /* 63, exclusive */
    constexpr int SINE_LOOP_LEN = SINE_LE - SINE_LS;                   /* 25            */

    std::array<short, SINE_N> data;

    for(int i = 0; i < SINE_N; i++)
    {
        data[i] = (short)wave_sine_093[i];
    }

    /* Least-squares sine fit to the loop region (used by M2). */
    double sine_A, sine_phi;
    sine_fit_loop(wave_sine_093, SINE_LS, SINE_LOOP_LEN, &sine_A, &sine_phi);
    const double sine_omega = 2.0 * M_PI / SINE_LOOP_LEN;
    printf("  Fitted sine: A=%.1f  phi=%.4f rad\n", sine_A, sine_phi);

    /* ---- M1: Constant phase_incr = 1.0 --------------------------------- */
    printf("  M1: Constant phase_incr=1.0, 3 buffer iterations (all modes)\n");
    {
        constexpr const std::array<fluid_interp, 6> modes = { FLUID_INTERP_NONE,
                                                              FLUID_INTERP_LINEAR,
                                                              FLUID_INTERP_4THORDER,
                                                              FLUID_INTERP_MID,
                                                              FLUID_INTERP_HIGH,
                                                              FLUID_INTERP_HIGHEST
                                                            };

        for(size_t m = 0; m < FLUID_N_ELEMENTS(modes); m++)
        {
            fluid_rvoice_t rvoice;
            fluid_sample_t samp;

            /* Loop starts at index 38.  The widest stencil (7th-order) needs
             * data[n-3] .. data[n+4].  At n=38 that is data[35..42], all
             * within the 71-element array, so we can start all modes at
             * loop_start without any additional offset. */
            const double start = (double)SINE_LS;

            setup_rvoice(&rvoice, &samp, data.data(), /*data24=*/nullptr,
                         start, /*phase_incr=*/1.0,
                         /*start=*/0, /*end=*/SINE_N - 1,
                         SINE_LS, SINE_LE,
                         /*has_looped=*/1, modes[m]);

            /* At integer-only positions the tolerance for 7th-order is the
             * tighter "integer phase" value; other modes use TOL_POLY. */
            const fluid_real_t tol = get_tolerance(modes[m], /*fractional=*/false);

            double shadow = start;   /* mirrors the DSP phase (integer positions only) */
            int total = 0;

            for(int iter = 0; iter < 3; iter++)
            {
                std::array<fluid_real_t, FLUID_BUFSIZE> buf;
                buf.fill(0);

                int count = fluid_rvoice_dsp_interpolate_force_mode(&rvoice, buf.data(), /*is_looping=*/1, rvoice.dsp.interp_method);
                TEST_ASSERT(count == FLUID_BUFSIZE);

                for(int i = 0; i < count; i++)
                {
                    /* shadow is always an integer value; map it into the loop. */
                    int idx = (int)shadow;

                    while(idx >= SINE_LE)
                    {
                        idx -= SINE_LOOP_LEN;
                    }

                    test_sample_eq(buf[i], (fluid_real_t)data[idx], tol, total + i);

                    shadow += 1.0;

                    if(shadow >= SINE_LE)
                    {
                        shadow -= SINE_LOOP_LEN;
                    }
                }

                total += count;
            }

            printf("    %s: PASS (%d samples verified)\n", interp_name(modes[m]), total);
        }
    }

    /* ---- M2: Phase ramp — pitch sweep 1.0x -> 2.0x --------------------- */
    printf("  M2: Phase ramp (phase_incr 1.0 -> 2.0 in 11 buffer calls)\n");
    {
        /* Tolerance budget (in original sample units, before DSP scaling).
         * All modes get a little extra headroom to keep the test robust. */
        struct
        {
            fluid_interp mode;
            fluid_real_t tol;
        } tests[] =
        {
            { FLUID_INTERP_LINEAR, (fluid_real_t)300.0 },
            { FLUID_INTERP_4THORDER, (fluid_real_t)50.0 },
            { FLUID_INTERP_MID,     (fluid_real_t)50.0 },
            { FLUID_INTERP_HIGH,    (fluid_real_t)50.0 },
            { FLUID_INTERP_HIGHEST, (fluid_real_t)50.0 },
        };

        for(size_t m = 0; m < FLUID_N_ELEMENTS(tests); m++)
        {
            fluid_rvoice_t rvoice;
            fluid_sample_t samp;

            const double start = (double)SINE_LS;

            setup_rvoice(&rvoice, &samp, data.data(), /*data24=*/nullptr,
                         start, /*phase_incr=*/1.0,
                         /*start=*/0, /*end=*/SINE_N - 1,
                         SINE_LS, SINE_LE,
                         /*has_looped=*/1, tests[m].mode);

            /* shadow tracks the exact fractional loop position consumed by
             * each output sample, mirroring the DSP phase accumulator. */
            double shadow = start;
            int total = 0;

            for(int step = 0; step <= 10; step++)
            {
                const double incr = 1.0 + step * 0.1;
                rvoice.dsp.phase_incr = (fluid_real_t)incr;

                std::array<fluid_real_t, FLUID_BUFSIZE> buf;
                buf.fill(0);

                int count = fluid_rvoice_dsp_interpolate_force_mode(&rvoice, buf.data(), /*is_looping=*/1, rvoice.dsp.interp_method);
                TEST_ASSERT(count == FLUID_BUFSIZE);

                for(int i = 0; i < count; i++)
                {
                    /* Fractional position within the loop (0-based). */
                    const double loop_pos = shadow - SINE_LS;
                    const double expected = sine_A * std::sin(sine_omega * loop_pos + sine_phi);

                    test_sample_eq(buf[i], (fluid_real_t)expected, tests[m].tol, total + i);

                    /* Advance and wrap shadow to match DSP behaviour. */
                    shadow += incr;

                    if(shadow >= SINE_LE)
                    {
                        shadow -= SINE_LOOP_LEN;
                    }
                }

                total += count;
            }

            printf("    %s: PASS (%d samples verified)\n",
                   interp_name(tests[m].mode), total);
        }
    }
}

/* =========================================================================
 * Test N – Negative phase while rendering after a rounded loop wrap (regression)
 *
 * With loopstart == 0, the rounded wrap check of the NONE and silence renderers
 * leaves the phase slightly negative (e.g. dsp_phase == 66.6, loopend - loopstart == 67: 66.6 - 67 = -0.4).
 * The renderer must still make progress with that phase instead of spinning forever.
 * The phase handed over to the next call is expected to be the equivalent one in front of the loop end though (see test Q).
 * ========================================================================= */
static void test_N_negative_phase_after_loop_wrap(void)
{
    printf("Test N: Negative phase after rounded loop wrap\n");

    constexpr int loop_end = FLUID_BUFSIZE + 3;
    constexpr double phase_start = 2.6; /* phase after one buffer: loop_end - 0.4 */

    std::array<short, loop_end + 8> data;
    data.fill(CONST_VAL);

    for(int silence = 0; silence < 2; silence++)
    {
        fluid_rvoice_t  rvoice;
        fluid_sample_t  samp;
        std::array<fluid_real_t, FLUID_BUFSIZE> buf;

        setup_rvoice(&rvoice, &samp, data.data(), nullptr,
                     phase_start, 1.0,
                     0, (int)data.size() - 1,
                     0, loop_end,
                     1, FLUID_INTERP_NONE);

        for(int iter = 0; iter < 2; iter++)
        {
            buf.fill(12345.0f);

            int count = silence ? fluid_rvoice_dsp_silence(&rvoice, buf.data(), /*looping=*/1)
                        : fluid_rvoice_dsp_interpolate_force_mode(&rvoice, buf.data(), /*looping=*/1, FLUID_INTERP_NONE);
            TEST_ASSERT(count == FLUID_BUFSIZE);

            for(int i = 0; !silence && i < count; i++)
            {
                test_sample_eq(buf[i], (fluid_real_t)CONST_VAL, TOL_POLY, i);
            }

            if(iter == 0)
            {
                TEST_ASSERT(std::abs(fluid_phase_double(rvoice.dsp.phase) - (loop_end - 0.4)) < 1e-3);
            }
            else
            {
                TEST_ASSERT(std::abs(fluid_phase_double(rvoice.dsp.phase) - (FLUID_BUFSIZE - 0.4)) < 1e-3);
            }
        }

        printf("  %s: PASS\n", silence ? "SILENCE" : "NONE");
    }
}

/* =========================================================================
 * Test O – Degenerate phase_incr (zero or insanely huge)
 *
 * Looping: the phase must lie within the valid sample range afterwards.
 * Non-looping: the voice must signal completion (count < FLUID_BUFSIZE).
 * ========================================================================= */
static void test_O_degenerate_phase_incr(void)
{
    printf("Test O: Degenerate phase_incr (zero / huge)\n");

    std::array<short, SAMPLE_SIZE> data;
    data.fill(CONST_VAL);

    // 2^31 is the first value overflowing an int32, triggering UB (the actual behavior differs on x64/ARM64);
    // 2^31 + 1 is no multiple of the 16-sample loop length, so the phase index drifts after every loop wrap.
    // Note that this only applies for double builds, a -Denable-floats=1 build rounds it back to 2^31)
    //
    // 2^31 + 256 and 3 * 2^30 are the first values for which a single step moves the phase index beyond 2^31 plus the next
    // interpolation boundary (those values are exactly representable as float, 2^31 + 64 would not be). The phase is then
    // negative as int64_t, and the unsigned distance to the boundary, which is far behind the phase, looks like a huge positive distance.
    // Without the runaway guard in compute_interpolation_steps(), the multi-region renderers would take another step
    // and read the sample data at an index >= 2^31. Note that such values exceed the FLUID_MAX_PHASE_INCR clamp
    // of fluid_rvoice_write(), so only direct callers of the DSP can run into this.
    constexpr const std::array<double, 11> incrs = { 0.0, 1.e-11, 2.e-10, 1, 1.0e5, 1.0e9, (double)(1ULL << 31), (double)((1ULL << 31) + 1),
                                                     (double)((1ULL << 31) + 256), 3.0 * (double)(1ULL << 30), (double)((1ULL << 32) + 1) };

    constexpr const std::array<fluid_interp, 6> modes = { FLUID_INTERP_NONE,
                                                          FLUID_INTERP_LINEAR,
                                                          FLUID_INTERP_4THORDER,
                                                          FLUID_INTERP_MID,
                                                          FLUID_INTERP_HIGH,
                                                          FLUID_INTERP_HIGHEST
                                                        };

    for(double incr : incrs)
    {
        printf("  phase_incr=%.12g\n", incr);

        for(int silence = 0; silence < 2; silence++)
        {
            for(size_t m = 0; m < FLUID_N_ELEMENTS(modes); m++)
            {
                if(silence && m > 0)
                {
                    break; /* silence rendering is independent of the interpolation mode */
                }

                const char *name = silence ? "SILENCE" : interp_name(modes[m]);

                /* O1: looping, with and without has_looped */
                for(int has_looped = 0; has_looped < 2; has_looped++)
                {
                    fluid_rvoice_t  rvoice;
                    fluid_sample_t  samp;
                    std::array<fluid_real_t, FLUID_BUFSIZE> buf;
                    buf.fill(0);

                    setup_rvoice_16bit(&rvoice, &samp, data.data(),
                                       LOOP_START + 1.25, incr,
                                       LOOP_START, LOOP_END,
                                       has_looped, modes[m]);

                    int count = silence ? fluid_rvoice_dsp_silence(&rvoice, buf.data(), /*looping=*/1)
                                : fluid_rvoice_dsp_interpolate_force_mode(&rvoice, buf.data(), /*looping=*/1, modes[m]);
                    TEST_ASSERT(count == FLUID_BUFSIZE);

                    const int64_t phase = (int64_t)rvoice.dsp.phase;
                    const unsigned int index = fluid_phase_index(rvoice.dsp.phase);

                    if(phase < 0 || index < (unsigned)rvoice.dsp.start || index >= (unsigned)LOOP_END)
                    {
                        fprintf(stderr, "FAIL: %s looping (has_looped=%d, incr=%.5g): phase index %u outside [%d, %d)\n",
                                name, has_looped, incr, index, rvoice.dsp.start, LOOP_END);
                        TEST_ASSERT(0);
                    }
                }

                /* O2: non-looping, voice finishes only if one step exceeds the sample length */
                {
                    fluid_rvoice_t  rvoice;
                    fluid_sample_t  samp;
                    std::array<fluid_real_t, FLUID_BUFSIZE> buf;
                    buf.fill(0);

                    setup_rvoice_16bit(&rvoice, &samp, data.data(),
                                       0.0, incr,
                                       0, SAMPLE_SIZE,
                                       0, modes[m]);

                    int count = silence ? fluid_rvoice_dsp_silence(&rvoice, buf.data(), /*looping=*/0)
                                : fluid_rvoice_dsp_interpolate_force_mode(&rvoice, buf.data(), /*looping=*/0, modes[m]);

                    fluid_phase_t dsp_phase_incr, end_index;
                    fluid_phase_set_float(dsp_phase_incr, incr);
                    fluid_phase_set_int(end_index, SAMPLE_SIZE);

                    const bool finished = end_index + 1 < dsp_phase_incr;

                    if(finished ? count >= FLUID_BUFSIZE : count != FLUID_BUFSIZE)
                    {
                        fprintf(stderr, "FAIL: %s non-looping (incr=%.5g) returned %d samples, expected %s %d\n",
                                name, incr, count, finished ? "<" : "==", FLUID_BUFSIZE);
                        TEST_ASSERT(0);
                    }
                }

                printf("    %s: PASS\n", name);
            }
        }
    }
}

/* =========================================================================
 * Test P – Out-of-range sample / loop points are sanitized before rendering
 *
 * The valid sample is surrounded by poison values. The rvoice's start, end
 * and loop points are set far outside the sample, then fluid_rvoice_write()
 * sanitizes them (fluid_rvoice_check_sample_sanity) and renders the voice.
 * If the DSP ever reads outside [sample->start, sample->end], a poison value
 * leaks into the otherwise constant output.
 * ========================================================================= */
static void setup_sustain_env(fluid_adsr_env_t *env)
{
    memset(env, 0, sizeof(*env));
    env->section = FLUID_VOICE_ENVSUSTAIN;
    env->val = 1.0f;
    env->data[FLUID_VOICE_ENVSUSTAIN].count = std::numeric_limits<unsigned int>::max();
    env->data[FLUID_VOICE_ENVSUSTAIN].coeff = 1.0f;
    env->data[FLUID_VOICE_ENVSUSTAIN].increment = 0.0f;
    env->data[FLUID_VOICE_ENVSUSTAIN].min = -1.0f;
    env->data[FLUID_VOICE_ENVSUSTAIN].max = 2.0f;
}

static void test_P_sanitized_out_of_range_points(void)
{
    printf("Test P: Sanitized out-of-range sample / loop points\n");

    constexpr int PAD = 32; /* larger than the widest sinc stencil */
    constexpr int TOTAL = PAD + SAMPLE_SIZE + PAD;
    constexpr short POISON = -20000;

    std::array<short, TOTAL> data;
    data.fill(POISON);

    for(int i = PAD; i < PAD + SAMPLE_SIZE; i++)
    {
        data[i] = CONST_VAL;
    }

    constexpr const std::array<fluid_interp, 6> modes = { FLUID_INTERP_NONE,
                                                          FLUID_INTERP_LINEAR,
                                                          FLUID_INTERP_4THORDER,
                                                          FLUID_INTERP_MID,
                                                          FLUID_INTERP_HIGH,
                                                          FLUID_INTERP_HIGHEST
                                                        };

    /* 440 Hz root pitch: 5700 / 6900 / 8100 cents give phase_incr of about 0.5 / 1 / 2 */
    constexpr const std::array<fluid_real_t, 3> pitches = { 5700, 6900, 8100 };

    std::array<fluid_real_t, FLUID_BUFSIZE> buf;
    for(int looping = 0; looping < 2; looping++)
    {
        printf("  %s\n", looping ? "Looping" : "Non-looping");

        for(fluid_real_t pitch : pitches)
        {
            for(size_t m = 0; m < FLUID_N_ELEMENTS(modes); m++)
            {
                fluid_rvoice_t  rvoice;
                fluid_sample_t  samp;
                memset(&rvoice, 0, sizeof(rvoice));
                memset(&samp, 0, sizeof(samp));

                samp.data = data.data();
                samp.start = PAD;
                samp.end = PAD + SAMPLE_SIZE - 1;
                samp.loopstart = PAD + LOOP_START;
                samp.loopend = PAD + LOOP_END;

                fluid_rvoice_param_t param[MAX_EVENT_PARAMS];
                memset(param, 0, sizeof(param));

                param[0].ptr = &samp;
                fluid_rvoice_set_sample(&rvoice, param);
                TEST_ASSERT((rvoice.dsp.check_sample_sanity_flag | FLUID_SAMPLESANITY_STARTUP) != 0);

                /* manipulate the points such that they are all outside the sample data */
                param[0].i = -50;
                fluid_rvoice_set_start(&rvoice, param);
                TEST_ASSERT((rvoice.dsp.check_sample_sanity_flag | FLUID_SAMPLESANITY_CHECK) != 0);
                param[0].i = TOTAL + 50;
                fluid_rvoice_set_end(&rvoice, param);
                TEST_ASSERT((rvoice.dsp.check_sample_sanity_flag | FLUID_SAMPLESANITY_CHECK) != 0);
                param[0].i = -20;
                fluid_rvoice_set_loopstart(&rvoice, param);
                TEST_ASSERT((rvoice.dsp.check_sample_sanity_flag | FLUID_SAMPLESANITY_CHECK) != 0);
                param[0].i = TOTAL + 20;
                fluid_rvoice_set_loopend(&rvoice, param);
                TEST_ASSERT((rvoice.dsp.check_sample_sanity_flag | FLUID_SAMPLESANITY_CHECK) != 0);

                param[0].i = looping ? FLUID_LOOP_DURING_RELEASE : FLUID_UNLOOPED;
                fluid_rvoice_set_samplemode(&rvoice, param);
                param[0].i = modes[m];
                fluid_rvoice_set_interp_method(&rvoice, param);

                param[0].real = 440;
                fluid_rvoice_set_root_pitch_hz(&rvoice, param);
                param[0].real = pitch;
                fluid_rvoice_set_pitch(&rvoice, param);

                setup_sustain_env(&rvoice.envlfo.volenv);
                setup_sustain_env(&rvoice.envlfo.modenv);

                const fluid_real_t tol = get_tolerance(modes[m], true);
                const int iterations = looping ? 4 : 1;

                for(int iter = 0; iter < iterations; iter++)
                {
                    buf.fill(0);

                    /* sanitizes the sample points on the first call */
                    int count = fluid_rvoice_write(&rvoice, buf.data());

                    TEST_ASSERT(rvoice.dsp.check_sample_sanity_flag == 0);
                    TEST_ASSERT(rvoice.dsp.start == PAD);
                    TEST_ASSERT(rvoice.dsp.end == PAD + SAMPLE_SIZE - 1);

                    if(looping)
                    {
                        TEST_ASSERT(rvoice.dsp.loopstart == PAD);
                        TEST_ASSERT(rvoice.dsp.loopend == PAD + SAMPLE_SIZE);
                        TEST_ASSERT(count == FLUID_BUFSIZE);
                    }
                    else
                    {
                        TEST_ASSERT(count > 0);
                    }

                    for(int i = 0; i < count; i++)
                    {
                        test_sample_eq(buf[i], (fluid_real_t)CONST_VAL, tol, i);
                    }
                }

                if(looping)
                {
                    TEST_ASSERT(rvoice.dsp.has_looped);

                    /* Restart from inside the sample so every render below exercises the interpolator. */
                    auto render_from_sample_start = [&]()
                    {
                        buf.fill(0);

                        // Phase reset: Before the second and third calls, reset the phase, so each call renders inside the sample. Without this, the voice could already be finished and the call would return 0 without reading anything.
                        fluid_phase_set_int(rvoice.dsp.phase, PAD + 4);
                        int count = fluid_rvoice_write(&rvoice, buf.data());
                        TEST_ASSERT(count > 0);

                        for(int i = 0; i < count; i++)
                        {
                            test_sample_eq(buf[i], (fluid_real_t)CONST_VAL, tol, i);
                        }
                    };

                    /* Zero-length loop: the sanity check silently switches the voice to FLUID_UNLOOPED. */
                    param[0].i = PAD + 10;
                    fluid_rvoice_set_loopstart(&rvoice, param);
                    fluid_rvoice_set_loopend(&rvoice, param);
                    TEST_ASSERT((rvoice.dsp.check_sample_sanity_flag | FLUID_SAMPLESANITY_CHECK) != 0);
                    render_from_sample_start();
                    TEST_ASSERT(rvoice.dsp.check_sample_sanity_flag == 0);

                    /* Out-of-range loop points on the now unlooped voice (has_looped stays set); the samplemode is not touched. */
                    param[0].i = PAD + SAMPLE_SIZE + 4;
                    fluid_rvoice_set_loopstart(&rvoice, param);
                    param[0].i = PAD + SAMPLE_SIZE + 12;
                    fluid_rvoice_set_loopend(&rvoice, param);
                    TEST_ASSERT((rvoice.dsp.check_sample_sanity_flag | FLUID_SAMPLESANITY_CHECK) != 0);
                    render_from_sample_start();
                    // sanitized
                    TEST_ASSERT(rvoice.dsp.check_sample_sanity_flag == 0);
                    // loop disabled
                    TEST_ASSERT(rvoice.dsp.loopend == rvoice.dsp.loopstart);
                    TEST_ASSERT(rvoice.dsp.loopend == rvoice.dsp.end + 1);
                }

                printf("    %s (pitch=%.0f): PASS\n", interp_name(modes[m]), (double)pitch);
            }
        }
    }
}

/* =========================================================================
 * Test Q – Switching from a rounded to a truncating renderer after a loop wrap
 *
 * The silence and NONE renderers round the phase index, and the sinc renderers center it. Hence they wrap the phase half
 * a sample early, which can leave it in [loopstart - 0.5, loopstart), i.e. slightly negative for loopstart == 0 (see test N).
 * When the voice then becomes audible, or the interpolation method changes, to one of the truncating renderers (linear, 4th order),
 * the phase index would be 0xFFFFFFFF and the first sample would be read far outside of the sample data.
 * A renderer that wrapped the phase must therefore hand over the equivalent phase in front of the loop end.
 * ========================================================================= */
static void test_Q_switch_rounded_to_truncating_after_loop_wrap(void)
{
    printf("Test Q: Switch from rounded to truncating renderer after loop wrap\n");

    constexpr int loop_end = FLUID_BUFSIZE + 3;
    constexpr int ramp_step = 400;

    static_assert((loop_end - 1) * ramp_step <= std::numeric_limits<short>::max(), "Ramp overflows short");

    std::array<short, loop_end + 8> data;

    for(size_t i = 0; i < data.size(); i++)
    {
        data[i] = (i < (size_t)loop_end) ? (short)(i * ramp_step) : CONST_VAL;
    }

    /* The fractions must be exact within the 8 bit interpolation table, so the expected values can be calculated exactly */
    struct Scenario
    {
        const char *name;
        double phase_start;
        double phase_incr;
    };

    const std::array<Scenario, 2> scenarios = {{
            /* the loop is wrapped by the last sample: 66.75 is rounded up to 67, which is wrapped to -0.25 */
            { "wrap at end of buffer", 2.75, 1.0 },
            /* the loop is wrapped by the 17th sample at 66.5, then the phase advances inside of [-0.5, 0): -0.5 -> -0.453125 */
            { "wrap within buffer", loop_end - 0.5 - 1.0 / 64, 1.0 / 1024 }
        }
    };

    struct Predecessor
    {
        const char *name;
        bool silence;
        fluid_interp mode;
    };

    const std::array<Predecessor, 5> predecessors = {{ { "SILENCE", true, FLUID_INTERP_NONE },
        { "NONE", false, FLUID_INTERP_NONE },
        { "SINC_MID", false, FLUID_INTERP_MID },
        { "SINC_HIGH", false, FLUID_INTERP_HIGH },
        { "SINC_HIGHEST", false, FLUID_INTERP_HIGHEST }
    }};

    const std::array<fluid_interp, 5> successors = { FLUID_INTERP_LINEAR,
                                                     FLUID_INTERP_4THORDER,
                                                     FLUID_INTERP_MID,
                                                     FLUID_INTERP_HIGH,
                                                     FLUID_INTERP_HIGHEST
                                                   };

    for(const Scenario &sc : scenarios)
    {
        /* the continuation of the phase without wrapping, which lies in front of the loop end */
        const double phase_after = sc.phase_start + FLUID_BUFSIZE * sc.phase_incr;
        TEST_ASSERT(phase_after > loop_end - 1 && phase_after < loop_end);

        for(const Predecessor &pre : predecessors)
        {
            for(fluid_interp succ : successors)
            {
                fluid_rvoice_t  rvoice;
                fluid_sample_t  samp;
                std::array<fluid_real_t, FLUID_BUFSIZE> buf;
                buf.fill(0);

                setup_rvoice(&rvoice, &samp, data.data(), nullptr,
                             sc.phase_start, sc.phase_incr,
                             0, (int)data.size() - 1,
                             0, loop_end,
                             1, pre.mode);

                int count = pre.silence ? fluid_rvoice_dsp_silence(&rvoice, buf.data(), /*looping=*/1)
                            : fluid_rvoice_dsp_interpolate_force_mode(&rvoice, buf.data(), /*looping=*/1, pre.mode);
                TEST_ASSERT(count == FLUID_BUFSIZE);
                TEST_ASSERT(std::abs(fluid_phase_double(rvoice.dsp.phase) - phase_after) < 1e-6);

                rvoice.dsp.interp_method = succ;
                buf.fill(0);
                count = fluid_rvoice_dsp_interpolate_force_mode(&rvoice, buf.data(), /*looping=*/1, succ);
                TEST_ASSERT(count == FLUID_BUFSIZE);

                /* a voice that has been sitting at that phase from the start must sound the same */
                fluid_rvoice_t  ref_rvoice;
                fluid_sample_t  ref_samp;
                std::array<fluid_real_t, FLUID_BUFSIZE> ref_buf;
                ref_buf.fill(0);

                setup_rvoice(&ref_rvoice, &ref_samp, data.data(), nullptr,
                             phase_after, sc.phase_incr,
                             0, (int)data.size() - 1,
                             0, loop_end,
                             1, succ);

                int ref_count = fluid_rvoice_dsp_interpolate_force_mode(&ref_rvoice, ref_buf.data(), /*looping=*/1, succ);
                TEST_ASSERT(ref_count == FLUID_BUFSIZE);

                for(int i = 0; i < count; i++)
                {
                    test_sample_eq(buf[i], ref_buf[i] / DSP_SCALE, TOL_POLY, i);
                }

                if(succ == FLUID_INTERP_LINEAR)
                {
                    /* interpolates between the last loop sample and the loop start (value 0) */
                    const double fract = phase_after - (loop_end - 1);
                    test_sample_eq(buf[0], (fluid_real_t)((1.0 - fract) * (loop_end - 1) * ramp_step), TOL_POLY, 0);
                }

                TEST_ASSERT(rvoice.dsp.phase == ref_rvoice.dsp.phase);

                printf("  %s: %s -> %s: PASS\n", sc.name, pre.name, interp_name(succ));
            }
        }
    }
}

/* =========================================================================
 * Test R – No reads beyond the sample end
 *
 * The sample is surrounded by poison values and rendered at fractional phases
 * across its end: unlooped, and looped with loopend == end + 1, the largest
 * loop end fluid_sample_sanitize_loop() and the rvoice sanity check permit.
 * Any read outside [start, end] leaks a poison value into the constant output.
 * Unlike test P, the phases are fractional, so the taps beyond the center
 * have a non-zero weight.
 * A voice start close to the end makes the start stage of the interpolators reach it.
 * ========================================================================= */
static void test_R_no_reads_beyond_sample_end(int start_offset)
{
    printf("Test R: No reads beyond sample end (start offset %d)\n", start_offset);

    constexpr int PAD = 32; /* larger than the widest sinc stencil */
    constexpr int TOTAL = PAD + SAMPLE_SIZE + PAD;
    constexpr int START = PAD;
    constexpr int END = PAD + SAMPLE_SIZE - 1;
    constexpr short POISON = -20000;
    const int voice_start = START + start_offset;
    const double phase_start = std::max(voice_start, END - 10) + 0.1;
    constexpr double phase_incr = 0.37;

    std::array<short, TOTAL> data;
    data.fill(POISON);

    for(int i = START; i <= END; i++)
    {
        data[i] = CONST_VAL;
    }

    constexpr const std::array<fluid_interp, 6> modes = { FLUID_INTERP_NONE,
                                                          FLUID_INTERP_LINEAR,
                                                          FLUID_INTERP_4THORDER,
                                                          FLUID_INTERP_MID,
                                                          FLUID_INTERP_HIGH,
                                                          FLUID_INTERP_HIGHEST
                                                        };

    printf("  R1: Non-looping\n");

    for(fluid_interp mode : modes)
    {
        fluid_rvoice_t  rvoice;
        fluid_sample_t  samp;
        std::array<fluid_real_t, FLUID_BUFSIZE> buf;
        buf.fill(0);

        setup_rvoice(&rvoice, &samp, data.data(), nullptr,
                     phase_start, phase_incr,
                     voice_start, END,
                     START, END + 1,
                     0, mode);

        int count = fluid_rvoice_dsp_interpolate_force_mode(&rvoice, buf.data(), /*looping=*/0, mode);
        TEST_ASSERT(count > 0);
        TEST_ASSERT(count < FLUID_BUFSIZE);

        const fluid_real_t tol = get_tolerance(mode, true);

        for(int i = 0; i < count; i++)
        {
            test_sample_eq(buf[i], (fluid_real_t)CONST_VAL, tol, i);
        }

        printf("    %s: PASS (%d samples verified)\n", interp_name(mode), count);
    }

    printf("  R2: Looping, loopend == end + 1\n");

    for(int has_looped = 0; has_looped < 2; has_looped++)
    {
        for(fluid_interp mode : modes)
        {
            fluid_rvoice_t  rvoice;
            fluid_sample_t  samp;
            std::array<fluid_real_t, FLUID_BUFSIZE> buf;

            setup_rvoice(&rvoice, &samp, data.data(), nullptr,
                         phase_start, phase_incr,
                         voice_start, END,
                         START, END + 1,
                         has_looped, mode);

            const fluid_real_t tol = get_tolerance(mode, true);

            for(int iter = 0; iter < 4; iter++)
            {
                buf.fill(0);

                int count = fluid_rvoice_dsp_interpolate_force_mode(&rvoice, buf.data(), /*looping=*/1, mode);
                TEST_ASSERT(count == FLUID_BUFSIZE);

                for(int i = 0; i < count; i++)
                {
                    test_sample_eq(buf[i], (fluid_real_t)CONST_VAL, tol, i);
                }
            }

            TEST_ASSERT(rvoice.dsp.has_looped);
            printf("    %s (has_looped=%d): PASS\n", interp_name(mode), has_looped);
        }
    }
}

/* ========================================================================= */

int main(void)
{
    TEST_DISABLE_STDOUT_BUFFERING();

    printf("FluidSynth DSP Interpolation Unit Tests\n");
    printf("========================================\n\n");

    test_A_integer_phase_passthrough();
    printf("\n");

    test_B_fractional_linear_ramp();
    printf("\n");

    test_C_constant_sample();
    printf("\n");

    test_D_loop_boundary_constant_sample();
    printf("\n");

    test_E_loop_boundary_ramp_wrap();
    printf("\n");

    test_F_24bit_samples();
    printf("\n");

    test_G_high_playback_rate();
    printf("\n");

    test_H_short_loops();
    printf("\n");

    test_I_silence_rendering();
    printf("\n");

    test_J_phase_accumulation();
    printf("\n");

    test_K_end_of_sample();
    printf("\n");

    test_L_sinc_kernel_centering();
    printf("\n");

    test_M_sine_wave_interpolation();
    printf("\n");

    test_N_negative_phase_after_loop_wrap();
    printf("\n");

    test_O_degenerate_phase_incr();
    printf("\n");

    test_P_sanitized_out_of_range_points();
    printf("\n");

    test_Q_switch_rounded_to_truncating_after_loop_wrap();
    printf("\n");

    test_R_no_reads_beyond_sample_end(0);
    printf("\n");

    // This is to catch GHSA-666w-jpf6-xgc5
    test_R_no_reads_beyond_sample_end(SAMPLE_SIZE - 2);
    printf("\n");

    printf("========================================\n");
    printf("All tests PASSED\n");

    return EXIT_SUCCESS;
}
