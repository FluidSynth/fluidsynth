/* FluidSynth - A Software Synthesizer
 *
 * Copyright (C) 2003  Peter Hanappe and others.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * as published by the Free Software Foundation; either version 2.1 of
 * the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, see
 * <https://www.gnu.org/licenses/>.
 */

#define NOMINMAX
#include "fluid_sys.h"
#include "fluid_phase.h"
#include "fluid_rvoice.h"
#include "fluid_rvoice_dsp_tables.h"

#include <algorithm>
#include <array>
#include <cmath>
#include "fluid_rvoice_dsp_sinc.hpp"

/* Purpose:
 *
 * Interpolates audio data (obtains values between the samples of the original
 * waveform data).
 *
 * Variables loaded from the voice structure (assigned in fluid_rvoice_write()):
 * - dsp_data: Pointer to the original waveform data
 * - dsp_phase: The position in the original waveform data.
 *              This has an integer and a fractional part (between samples).
 * - dsp_phase_incr: For each output sample, the position in the original
 *              waveform advances by dsp_phase_incr. This also has an integer
 *              part and a fractional part.
 *              If a sample is played at root pitch (no pitch change),
 *              dsp_phase_incr is integer=1 and fractional=0.
 * - dsp_amp: The current amplitude envelope value.
 * - dsp_amp_incr: The changing rate of the amplitude envelope.
 *
 * A couple of variables are used internally, their results are discarded:
 * - dsp_i: Index through the output buffer
 * - dsp_buf: Output buffer of floating point values (FLUID_BUFSIZE in length)
 */

/* Interpolation (find a value between two samples of the original waveform) */

extern "C" const fluid_real_t *const interp_coeff_linear;
extern "C" const fluid_real_t *const interp_coeff;

using dsp_t = unsigned short;

template<bool IS_24BIT>
static FLUID_INLINE fluid_real_t
fluid_rvoice_get_float_sample(const short int *FLUID_RESTRICT dsp_msb, const char *FLUID_RESTRICT dsp_lsb, unsigned int idx)
{
    int32_t sample;

    if(IS_24BIT)
    {
        sample = fluid_rvoice_get_sample24(dsp_msb, dsp_lsb, idx);
    }
    else
    {
        sample = fluid_rvoice_get_sample16(dsp_msb, idx);
    }

    return (fluid_real_t)sample;
}

template<bool ROUND_PHASE_INDEX>
static FLUID_INLINE dsp_t
compute_interpolation_steps(fluid_phase_t dsp_phase, fluid_phase_t dsp_phase_incr, unsigned int dsp_end_index, dsp_t dsp_i)
{
    // How many steps until phase_index > limit?
    fluid_phase_t boundary;
    fluid_phase_set_int(boundary, dsp_end_index + 1);
    if (ROUND_PHASE_INDEX)
    {
        // fluid_phase_index_round() already reaches dsp_end_index + 1 at dsp_end_index + 0.5
        boundary -= 0x80000000;
    }
    // Phase can be slightly negative after a loop wrap and a previously rounded dsp_phase, so compare signed.
    // Anything more negative is a runaway phase (index >= 2^31, caused by a huge phase_incr) that lies beyond every
    // boundary; its unsigned difference to the boundary would otherwise look like a huge positive distance.
    if (static_cast<int64_t>(dsp_phase) < -(static_cast<int64_t>(1) << 32))
    {
        return 0;
    }
    int64_t remaining = static_cast<int64_t>(boundary - dsp_phase);
    // Compute ceil(remaining / dsp_phase_incr) without overflowing for huge dsp_phase_incr (i.e. without adding dsp_phase_incr back into the numerator)
    fluid_phase_t steps = remaining <= 0 ? 0 : ((static_cast<fluid_phase_t>(remaining) - 1) / dsp_phase_incr + 1);
    dsp_t iters = static_cast<dsp_t>(std::min<fluid_phase_t>(steps, (FLUID_BUFSIZE - dsp_i)));
    return iters;
}

// Wrap the phase back inside the loop range of the sample. MUST NOT be called for non-looping voices!
template<bool ROUND_PHASE_INDEX>
static FLUID_INLINE void
fluid_wrap_phase(fluid_phase_t& dsp_phase, int loopstart, int loopend)
{
    fluid_phase_t dsp_phase_index;
#if 0
    // Subtract the full loop length until dsp_phase is in sample range again.
    // In 99% of all cases, only a single iteration is required here.
    // However, some MIDIs have successfully caused dsp_phase_incr to exceed the sample length by magnitudes,
    // in which case N iterations would be required. This is not real-time safe.
    // We therefore use the division / modulo wraparound below which is O(1).
    do
    {
        fluid_phase_sub_int(dsp_phase, loopend - loopstart);
        if (ROUND_PHASE_INDEX)
        {
            dsp_phase_index = fluid_phase_index_round(dsp_phase);
        }
        else
        {
            dsp_phase_index = fluid_phase_index(dsp_phase);
        }
    } while (dsp_phase_index > (loopend - 1 /* == end_index */));
#else
    unsigned int loop_len = loopend - loopstart;
    FLUID_ASSERT(loopend >= loopstart + FLUID_MIN_LOOP_SIZE);
    if (ROUND_PHASE_INDEX)
    {
        dsp_phase_index = fluid_phase_index_round(dsp_phase);
    }
    else
    {
        dsp_phase_index = fluid_phase_index(dsp_phase);
    }
    // index relative to loop start
    unsigned int over = dsp_phase_index - loopstart;
    unsigned int n_wraps = over / loop_len;

    // subtract the index part, and keep the fractional part
    fluid_phase_sub_int(dsp_phase, n_wraps * loop_len);
#endif
}

/* Rounded renderers (none, silence) and sinc (which renders with a +0.5 phase offset)
 * can leave dsp_phase up to half a sample *before* loopstart after a loop wrap.
 * That is equivalent to the same offset before loopend, but truncating renderers
 * would read sample loopstart-1 (or index 0xFFFFFFFF if loopstart == 0).
 * Move the phase to the equivalent position at the loop end, so that every renderer
 * can rely on phase >= loopstart once the voice has looped. */
static FLUID_INLINE void
fluid_normalize_loop_phase(const fluid_rvoice_dsp_t *voice, fluid_phase_t &dsp_phase, bool has_looped)
{
    if (has_looped)
    {
        fluid_phase_t loopstart_phase;
        fluid_phase_set_int(loopstart_phase, voice->loopstart);

        if (static_cast<int64_t>(dsp_phase) < static_cast<int64_t>(loopstart_phase))
        {
            fluid_phase_t loop_len;
            fluid_phase_set_int(loop_len, voice->loopend - voice->loopstart);
            fluid_phase_incr(dsp_phase, loop_len);
        }
    }
}

/* Special case of interpolate_none for silent voices, i.e. in delay phase or zero volume.
 * No samples are rendered, only the phase is advanced by the number of samples that would have been processed. */
template<bool LOOPING>
static int fluid_rvoice_dsp_silence_local(fluid_rvoice_t *rvoice)
{
    fluid_rvoice_dsp_t *voice = &rvoice->dsp;
    fluid_phase_t dsp_phase = voice->phase;
    fluid_phase_t dsp_phase_incr;
    dsp_t dsp_i = 0;
    unsigned int end_index;
    // whether the phase has wrapped this cycle
    bool has_looped = false;

    /* Convert playback "speed" floating point value to phase index/fract */
    fluid_phase_set_float(dsp_phase_incr, voice->phase_incr);
    /* if phase_incr is not advancing, set it to the minimum fraction value (prevent stuckage) */
    if (dsp_phase_incr == 0)
    {
        fluid_phase_incr(dsp_phase_incr, 1);
    }

    end_index = LOOPING ? voice->loopend - 1 : voice->end;

    do
    {
        /* number of samples that can be processed before reaching the end index */
        auto safe_count = compute_interpolation_steps<true>(dsp_phase, dsp_phase_incr, end_index, dsp_i);

        /* advance the phase by safe_count steps at once */
        dsp_phase += static_cast<fluid_phase_t>(safe_count) * dsp_phase_incr;
        dsp_i += safe_count;

        /* break out if not looping (buffer may not be full) */
        if(!LOOPING)
        {
            break;
        }

        /* go back to loop start */
        if(fluid_phase_index_round(dsp_phase) > end_index)
        {
            fluid_wrap_phase<true>(dsp_phase, voice->loopstart, voice->loopend);
            has_looped = true;
        }
    } while (dsp_i < FLUID_BUFSIZE); /* break out if filled buffer */

    fluid_normalize_loop_phase(voice, dsp_phase, has_looped);
    voice->phase = dsp_phase;
    voice->has_looped = voice->has_looped || has_looped;
    // Note, there is no need to update the amplitude here. When the voice becomes audible again, the amp will be updated anyway in fluid_rvoice_calc_amp().
    // voice->amp = dsp_amp;

    return (dsp_i);
}

/* No interpolation. Just take the sample, which is closest to
  * the playback pointer.  Questionable quality, but very
  * efficient. */
template<bool IS_24BIT, bool LOOPING>
static int
fluid_rvoice_dsp_interpolate_none_local(fluid_rvoice_t *rvoice, fluid_real_t *FLUID_RESTRICT dsp_buf)
{
    fluid_rvoice_dsp_t *voice = &rvoice->dsp;
    fluid_phase_t dsp_phase = voice->phase;
    fluid_phase_t dsp_phase_incr;
    const short int *FLUID_RESTRICT dsp_data = voice->sample->data;
    const char *FLUID_RESTRICT dsp_data24 = voice->sample->data24;
    dsp_t dsp_i = 0;
    unsigned int dsp_phase_index;
    unsigned int end_index;
    // whether the phase has wrapped this cycle
    bool has_looped = false;

    /* Convert playback "speed" floating point value to phase index/fract */
    fluid_phase_set_float(dsp_phase_incr, voice->phase_incr);
    /* if phase_incr is not advancing, set it to the minimum fraction value (prevent stuckage) */
    if (dsp_phase_incr == 0)
    {
        fluid_phase_incr(dsp_phase_incr, 1);
    }

    end_index = LOOPING ? voice->loopend - 1 : voice->end;

    do
    {
        dsp_phase_index = fluid_phase_index_round(dsp_phase);	/* round to nearest point */

        /* interpolate sequence of sample points */
        auto safe_count = compute_interpolation_steps<true>(dsp_phase, dsp_phase_incr, end_index, dsp_i);

        for(; safe_count--; dsp_i++)
        {
            fluid_real_t sample = fluid_rvoice_get_float_sample<IS_24BIT>(dsp_data, dsp_data24, dsp_phase_index);

            dsp_buf[dsp_i] = sample;

            /* increment phase and amplitude */
            fluid_phase_incr(dsp_phase, dsp_phase_incr);
            dsp_phase_index = fluid_phase_index_round(dsp_phase);	/* round to nearest point */
        }

        /* break out if not looping (buffer may not be full) */
        if(!LOOPING)
        {
            break;
        }

        /* go back to loop start */
        if(dsp_phase_index > end_index)
        {
            fluid_wrap_phase<true>(dsp_phase, voice->loopstart, voice->loopend);
            has_looped = true;
        }
    } while (dsp_i < FLUID_BUFSIZE); /* break out if filled buffer */

    fluid_normalize_loop_phase(voice, dsp_phase, has_looped);
    voice->phase = dsp_phase;
    voice->has_looped = voice->has_looped || has_looped;

    return (dsp_i);
}

/* Straight line interpolation.
 * Returns number of samples processed (usually FLUID_BUFSIZE but could be
 * smaller if end of sample occurs).
 */
template<bool IS_24BIT, bool LOOPING>
static int
fluid_rvoice_dsp_interpolate_linear_local(fluid_rvoice_t *rvoice, fluid_real_t *FLUID_RESTRICT dsp_buf)
{
    fluid_rvoice_dsp_t *voice = &rvoice->dsp;
    fluid_phase_t dsp_phase = voice->phase;
    fluid_phase_t dsp_phase_incr;
    const short int *FLUID_RESTRICT dsp_data = voice->sample->data;
    const char *FLUID_RESTRICT dsp_data24 = voice->sample->data24;
    dsp_t dsp_i = 0;
    unsigned int dsp_phase_index;
    unsigned int end_index;
    // whether the phase has wrapped this cycle
    bool has_looped = false;
    fluid_real_t point;

    /* Convert playback "speed" floating point value to phase index/fract */
    fluid_phase_set_float(dsp_phase_incr, voice->phase_incr);
    /* if phase_incr is not advancing, set it to the minimum fraction value (prevent stuckage) */
    if (dsp_phase_incr == 0)
    {
        fluid_phase_incr(dsp_phase_incr, 1);
    }

    /* last index before 2nd interpolation point must be specially handled */
    end_index = (LOOPING ? voice->loopend - 1 : voice->end) - 1;

    /* 2nd interpolation point to use at end of loop or sample */
    if(LOOPING)
    {
        point = fluid_rvoice_get_float_sample<IS_24BIT>(dsp_data, dsp_data24, voice->loopstart);    /* loop start */
    }
    else
    {
        point = fluid_rvoice_get_float_sample<IS_24BIT>(dsp_data, dsp_data24, voice->end);    /* duplicate end for samples no longer looping */
    }

    auto interp_linear = [&](fluid_real_t s0, fluid_real_t s1)
    {
        const fluid_real_t *FLUID_RESTRICT coeffs = &interp_coeff_linear[fluid_phase_fract_to_tablerow(dsp_phase) * LINEAR_INTERP_ORDER];
        return (coeffs[0] * s0 + coeffs[1] * s1);
    };

    do
    {
        dsp_phase_index = fluid_phase_index(dsp_phase);

        /* interpolate the sequence of sample points */
        auto safe_count = compute_interpolation_steps<false>(dsp_phase, dsp_phase_incr, end_index, dsp_i);

        for(; safe_count--; dsp_i++)
        {
            fluid_real_t sample = interp_linear(
                                      fluid_rvoice_get_float_sample<IS_24BIT>(dsp_data, dsp_data24, dsp_phase_index),
                                      fluid_rvoice_get_float_sample<IS_24BIT>(dsp_data, dsp_data24, dsp_phase_index + 1));

            dsp_buf[dsp_i] = sample;

            /* increment phase and amplitude */
            fluid_phase_incr(dsp_phase, dsp_phase_incr);
            dsp_phase_index = fluid_phase_index(dsp_phase);
        }

        end_index++;	/* we're now interpolating the last point */

        /* interpolate within last point */
        safe_count = compute_interpolation_steps<false>(dsp_phase, dsp_phase_incr, end_index, dsp_i);

        for(; safe_count--; dsp_i++)
        {
            fluid_real_t sample = interp_linear(
                                      fluid_rvoice_get_float_sample<IS_24BIT>(dsp_data, dsp_data24, dsp_phase_index),
                                      point);

            dsp_buf[dsp_i] = sample;

            /* increment phase and amplitude */
            fluid_phase_incr(dsp_phase, dsp_phase_incr);
            dsp_phase_index = fluid_phase_index(dsp_phase);
        }

        if(!LOOPING)
        {
            break;    /* break out if not looping (end of sample) */
        }

        /* go back to loop start (if past */
        if(dsp_phase_index > end_index)
        {
            fluid_wrap_phase<false>(dsp_phase, voice->loopstart, voice->loopend);
            has_looped = true;
        }
        end_index--;	/* set end back to second to last sample point */
    } while (dsp_i < FLUID_BUFSIZE); /* break out if filled buffer */

    voice->phase = dsp_phase;
    voice->has_looped = voice->has_looped || has_looped;

    return (dsp_i);
}

/* 4th order (cubic) interpolation.
 * Returns number of samples processed (usually FLUID_BUFSIZE but could be
 * smaller if end of sample occurs).
 */
template<bool IS_24BIT, bool LOOPING>
static int
fluid_rvoice_dsp_interpolate_4th_order_local(fluid_rvoice_t *rvoice, fluid_real_t *FLUID_RESTRICT dsp_buf)
{
    fluid_rvoice_dsp_t *voice = &rvoice->dsp;
    fluid_phase_t dsp_phase = voice->phase;
    fluid_phase_t dsp_phase_incr;
    const short int *FLUID_RESTRICT dsp_data = voice->sample->data;
    const char *FLUID_RESTRICT dsp_data24 = voice->sample->data24;
    dsp_t dsp_i = 0;
    unsigned int dsp_phase_index;
    unsigned int start_index, end_index;
    fluid_real_t start_point, end_point1, end_point2;

    /* Convert playback "speed" floating point value to phase index/fract */
    fluid_phase_set_float(dsp_phase_incr, voice->phase_incr);
    /* if phase_incr is not advancing, set it to the minimum fraction value (prevent stuckage) */
    if (dsp_phase_incr == 0)
    {
        fluid_phase_incr(dsp_phase_incr, 1);
    }

    /* last index before 4th interpolation point must be specially handled */
    end_index = (LOOPING ? voice->loopend - 1 : voice->end) - 2;

    /* set start_index and start point if voice has already looped AND loop points are actually valid (LOOPING==true) */
    if(LOOPING && voice->has_looped)
    {
        start_index = voice->loopstart;
        start_point = fluid_rvoice_get_float_sample<IS_24BIT>(dsp_data, dsp_data24, voice->loopend - 1);	/* last point in loop (wrap around) */
    }
    else
    {
        start_index = voice->start;
        start_point = fluid_rvoice_get_float_sample<IS_24BIT>(dsp_data, dsp_data24, voice->start);	/* just duplicate the point */
    }

    /* get points off the end (loop start if looping, duplicate point if end) */
    if(LOOPING)
    {
        end_point1 = fluid_rvoice_get_float_sample<IS_24BIT>(dsp_data, dsp_data24, voice->loopstart);
        end_point2 = fluid_rvoice_get_float_sample<IS_24BIT>(dsp_data, dsp_data24, voice->loopstart + 1);
    }
    else
    {
        end_point1 = fluid_rvoice_get_float_sample<IS_24BIT>(dsp_data, dsp_data24, voice->end);
        end_point2 = end_point1;
    }

    /* Lambda for cubic interpolation with parameterized samples */
    auto interp_cubic = [&](fluid_real_t s0, fluid_real_t s1, fluid_real_t s2, fluid_real_t s3)
    {
        const fluid_real_t *FLUID_RESTRICT coeffs = &interp_coeff[fluid_phase_fract_to_tablerow(dsp_phase) * CUBIC_INTERP_ORDER];
        return (coeffs[0] * s0
                + coeffs[1] * s1
                + coeffs[2] * s2
                + coeffs[3] * s3);
    };

    do
    {
        dsp_phase_index = fluid_phase_index(dsp_phase);

        /* interpolate first sample point (start or loop start) if needed */
        auto safe_count = compute_interpolation_steps<false>(dsp_phase, dsp_phase_incr, start_index, dsp_i);

        for(; safe_count--; dsp_i++)
        {
            fluid_real_t next_next_sample = LOOPING && dsp_phase_index + 2 >= voice->loopend
                                         ? end_point1
                                         : fluid_rvoice_get_float_sample<IS_24BIT>(dsp_data, dsp_data24, dsp_phase_index + 2);
            fluid_real_t sample = interp_cubic(
                                      start_point,
                                      fluid_rvoice_get_float_sample<IS_24BIT>(dsp_data, dsp_data24, dsp_phase_index),
                                      fluid_rvoice_get_float_sample<IS_24BIT>(dsp_data, dsp_data24, dsp_phase_index + 1),
                                      next_next_sample);

            dsp_buf[dsp_i] = sample;

            /* increment phase and amplitude */
            fluid_phase_incr(dsp_phase, dsp_phase_incr);
            dsp_phase_index = fluid_phase_index(dsp_phase);
        }

        /* interpolate the sequence of sample points */
        safe_count = compute_interpolation_steps<false>(dsp_phase, dsp_phase_incr, end_index, dsp_i);

        for(; safe_count--; dsp_i++)
        {
            fluid_real_t sample = interp_cubic(
                                      fluid_rvoice_get_float_sample<IS_24BIT>(dsp_data, dsp_data24, dsp_phase_index - 1),
                                      fluid_rvoice_get_float_sample<IS_24BIT>(dsp_data, dsp_data24, dsp_phase_index),
                                      fluid_rvoice_get_float_sample<IS_24BIT>(dsp_data, dsp_data24, dsp_phase_index + 1),
                                      fluid_rvoice_get_float_sample<IS_24BIT>(dsp_data, dsp_data24, dsp_phase_index + 2));

            dsp_buf[dsp_i] = sample;

            /* increment phase and amplitude */
            fluid_phase_incr(dsp_phase, dsp_phase_incr);
            dsp_phase_index = fluid_phase_index(dsp_phase);
        }

        end_index++;	/* we're now interpolating the 2nd to last point */

        /* interpolate within 2nd to last point */
        safe_count = compute_interpolation_steps<false>(dsp_phase, dsp_phase_incr, end_index, dsp_i);

        for(; safe_count--; dsp_i++)
        {
            fluid_real_t sample = interp_cubic(
                                      fluid_rvoice_get_float_sample<IS_24BIT>(dsp_data, dsp_data24, dsp_phase_index - 1),
                                      fluid_rvoice_get_float_sample<IS_24BIT>(dsp_data, dsp_data24, dsp_phase_index),
                                      fluid_rvoice_get_float_sample<IS_24BIT>(dsp_data, dsp_data24, dsp_phase_index + 1),
                                      end_point1);

            dsp_buf[dsp_i] = sample;

            /* increment phase and amplitude */
            fluid_phase_incr(dsp_phase, dsp_phase_incr);
            dsp_phase_index = fluid_phase_index(dsp_phase);
        }

        end_index++;	/* we're now interpolating the last point */

        /* interpolate within the last point */
        safe_count = compute_interpolation_steps<false>(dsp_phase, dsp_phase_incr, end_index, dsp_i);

        for(; safe_count--; dsp_i++)
        {
            fluid_real_t sample = interp_cubic(
                                      fluid_rvoice_get_float_sample<IS_24BIT>(dsp_data, dsp_data24, dsp_phase_index - 1),
                                      fluid_rvoice_get_float_sample<IS_24BIT>(dsp_data, dsp_data24, dsp_phase_index),
                                      end_point1,
                                      end_point2);

            dsp_buf[dsp_i] = sample;

            /* increment phase and amplitude */
            fluid_phase_incr(dsp_phase, dsp_phase_incr);
            dsp_phase_index = fluid_phase_index(dsp_phase);
        }

        if(!LOOPING)
        {
            break;    /* break out if not looping (end of sample) */
        }

        /* go back to loop start */
        if(dsp_phase_index > end_index)
        {
            fluid_wrap_phase<false>(dsp_phase, voice->loopstart, voice->loopend);
            if(!voice->has_looped)
            {
                voice->has_looped = 1;
                start_index = voice->loopstart;
                start_point = fluid_rvoice_get_float_sample<IS_24BIT>(dsp_data, dsp_data24, voice->loopend - 1);
            }
        }
        end_index -= 2;	/* set end back to third to last sample point */
    } while (dsp_i < FLUID_BUFSIZE); /* break out if filled buffer */

    // Intentionally do NOT call fluid_normalize_loop_phase() here, because this is a truncating wrap (i.e. fluid_phase_index() is used to compute dsp_phase_index), so fluid_wrap_phase() leaves the phase in [loopstart, loopend).
    // Calling fluid_normalize_loop_phase() wouldn't hurt though, it just wouldn't do anything.
    voice->phase = dsp_phase;

    return (dsp_i);
}

/* Sinc interpolation for looping voices whose loop is shorter than SINC_ORDER - 1 samples.
 * The guard regions of fluid_rvoice_dsp_interpolate_sinc_local() would overlap for such loops,
 * so every tap is wrapped into the loop individually instead. */
template<bool IS_24BIT, int SINC_ORDER>
static int
fluid_rvoice_dsp_interpolate_sinc_short_loop_local(fluid_rvoice_t *rvoice, fluid_real_t *FLUID_RESTRICT dsp_buf)
{
    fluid_rvoice_dsp_t *voice = &rvoice->dsp;
    fluid_phase_t dsp_phase = voice->phase;
    fluid_phase_t dsp_phase_incr;
    const short int *FLUID_RESTRICT dsp_data = voice->sample->data;
    const char *FLUID_RESTRICT dsp_data24 = voice->sample->data24;
    const int start = voice->start;
    const int loopstart = voice->loopstart;
    const int loop_len = voice->loopend - voice->loopstart;
    const unsigned int end_index = voice->loopend - 1;
    dsp_t dsp_i = 0;
    // whether the phase has wrapped this cycle
    bool has_looped = false;
    // whether taps left of loopstart wrap to the loop end
    bool wrap_left = voice->has_looped;

    constexpr int half = SINC_ORDER / 2;

    /* Convert playback "speed" floating point value to phase index/fract */
    fluid_phase_set_float(dsp_phase_incr, voice->phase_incr);
    /* if phase_incr is not advancing, set it to the minimum fraction value (prevent stuckage) */
    if (dsp_phase_incr == 0)
    {
        fluid_phase_incr(dsp_phase_incr, 1);
    }

    /* add 1/2 sample to dsp_phase since sinc interpolation is centered on
     * the (half+1)-th sample point */
    fluid_phase_incr(dsp_phase, (fluid_phase_t)0x80000000);

    do
    {
        auto safe_count = compute_interpolation_steps<false>(dsp_phase, dsp_phase_incr, end_index, dsp_i);

        for(dsp_t k = 0; k < safe_count; k++)
        {
            std::array<fluid_real_t, SINC_ORDER> s;

            const auto dsp_phase_local = dsp_phase + dsp_phase_incr * k;
            const int dsp_phase_index_local = static_cast<int>(fluid_phase_index(dsp_phase_local));
            for(int j = 0; j < SINC_ORDER; j++)
            {
                int idx = dsp_phase_index_local + (j - half);

                if(idx >= loopstart || wrap_left)
                {
                    idx = loopstart + ((idx - loopstart) % loop_len + loop_len) % loop_len;
                }
                else if(idx < start)
                {
                    /* duplicate the start point, like the left guard of the regular renderer */
                    idx = start;
                }

                s[j] = fluid_rvoice_get_float_sample<IS_24BIT>(dsp_data, dsp_data24, idx);
            }

            const auto x = fluid_phase_fract(dsp_phase_local) * (fluid_real_t)(1.0 / FLUID_FRACT_MAX);
            dsp_buf[dsp_i + k] = fluid_interp_sinc_kernel<SINC_ORDER>(s, x);
        }

        dsp_i += safe_count;
        dsp_phase += dsp_phase_incr * safe_count;

        /* go back to loop start */
        if(fluid_phase_index(dsp_phase) > end_index)
        {
            fluid_wrap_phase<false>(dsp_phase, voice->loopstart, voice->loopend);
            has_looped = true;
            wrap_left = true;
            voice->has_looped = 1;
        }
    } while (dsp_i < FLUID_BUFSIZE); /* break out if filled buffer */

    /* sub 1/2 sample from dsp_phase since sinc interpolation is centered on
     * the (half+1)-th sample point (correct back to real value) */
    fluid_phase_decr(dsp_phase, (fluid_phase_t)0x80000000);

    fluid_normalize_loop_phase(voice, dsp_phase, has_looped);
    voice->phase = dsp_phase;

    return (dsp_i);
}

/* Nth order sinc interpolation (N = SINC_ORDER).
 * Returns number of samples processed (usually FLUID_BUFSIZE but could be
 * smaller if end of sample occurs).
 *
 * The filter kernel has:
 *   half        = SINC_ORDER / 2  samples to the left of center
 *   right_guard = SINC_ORDER - half - 1  samples to the right of center
 * Guard arrays (start_points / end_points) supply the out-of-range samples
 * needed at the beginning and end of the waveform / loop region.
 */
template<bool IS_24BIT, bool LOOPING, int SINC_ORDER>
static int
fluid_rvoice_dsp_interpolate_sinc_local(fluid_rvoice_t *rvoice, fluid_real_t *FLUID_RESTRICT dsp_buf)
{
    static_assert(SINC_ORDER >= 1, "SINC_ORDER must be at least 1");

    fluid_rvoice_dsp_t *voice = &rvoice->dsp;
    const unsigned int loop_len = voice->loopend - voice->loopstart;

    if(LOOPING && loop_len < static_cast<unsigned int>(SINC_ORDER - 1))
    {
        return fluid_rvoice_dsp_interpolate_sinc_short_loop_local<IS_24BIT, SINC_ORDER>(rvoice, dsp_buf);
    }

    fluid_phase_t dsp_phase = voice->phase;
    fluid_phase_t dsp_phase_incr;
    const short int *FLUID_RESTRICT dsp_data = voice->sample->data;
    const char *FLUID_RESTRICT dsp_data24 = voice->sample->data24;
    dsp_t dsp_i = 0;
    unsigned int start_index, end_index;
    // whether the phase has wrapped this cycle
    bool has_looped = false;

    constexpr int half = SINC_ORDER / 2;
    constexpr int right_guard = SINC_ORDER - half - 1;
    /* Guard sample storage — sized to at least 1 to avoid zero-length arrays */
    fluid_real_t start_points[half > 0 ? half : 1];
    fluid_real_t end_points[right_guard > 0 ? right_guard : 1];

    /* Convert playback "speed" floating point value to phase index/fract */
    fluid_phase_set_float(dsp_phase_incr, voice->phase_incr);
    /* if phase_incr is not advancing, set it to the minimum fraction value (prevent stuckage) */
    if (dsp_phase_incr == 0)
    {
        fluid_phase_incr(dsp_phase_incr, 1);
    }

    /* add 1/2 sample to dsp_phase since sinc interpolation is centered on
     * the (half+1)-th sample point */
    fluid_phase_incr(dsp_phase, (fluid_phase_t)0x80000000);

    /* last index before the right guard region must be specially handled */
    end_index = (LOOPING ? voice->loopend - 1 : voice->end) - right_guard;

    /* set start_index and start point if voice has already looped AND loop points are actually valid (LOOPING==true) */
    if(LOOPING && voice->has_looped)
    {
        start_index = voice->loopstart;
        for(int j = 0; j < half; j++)
        {
            /* wrap index into the loop in case half >= loop_len */
            unsigned int idx = voice->loopend - 1 - (j % loop_len);
            start_points[j] = fluid_rvoice_get_float_sample<IS_24BIT>(dsp_data, dsp_data24, idx);
        }
    }
    else
    {
        start_index = voice->start;
        /* duplicate the start point for all left guard positions */
        for(int j = 0; j < half; j++)
        {
            start_points[j] = fluid_rvoice_get_float_sample<IS_24BIT>(dsp_data, dsp_data24, voice->start);
        }
    }

    /* get the guard points off the end (loop start if looping, duplicate if end) */
    if(LOOPING)
    {
        for(int j = 0; j < right_guard; j++)
        {
            /* wrap index into the loop in case right_guard >= loop_len */
            unsigned int idx = voice->loopstart + (j % loop_len);
            end_points[j] = fluid_rvoice_get_float_sample<IS_24BIT>(dsp_data, dsp_data24, idx);
        }
    }
    else
    {
        for(int j = 0; j < right_guard; j++)
        {
            end_points[j] = fluid_rvoice_get_float_sample<IS_24BIT>(dsp_data, dsp_data24, voice->end);
        }
    }

    /* Compute windowed sinc interpolation coefficients and apply to sample array.
     * The center tap is at position half in the array (s[half] == sample at dsp_phase_index). */
    auto interp_sinc = [&](std::array<fluid_real_t, SINC_ORDER> s, fluid_phase_t ph)
    {
        const auto x = fluid_phase_fract(ph) * (fluid_real_t)(1.0 / FLUID_FRACT_MAX);
        return fluid_interp_sinc_kernel<SINC_ORDER>(s, x);
    };

    do
    {
        /* Interpolate the left guard region.
         * For border step i (0-based), the leftmost (half-i) taps are drawn from
         * start_points; the remaining taps read live sample data at offsets (j-half)
         * relative to dsp_phase_index. start_index+i is the phase-index boundary. */
        for(int i = 0; i < half; i++)
        {
            auto safe_count = compute_interpolation_steps<false>(dsp_phase, dsp_phase_incr, start_index + i, dsp_i);

            for(dsp_t k = 0; k < safe_count; k++)
            {
                std::array<fluid_real_t, SINC_ORDER> s;

                auto dsp_phase_local = dsp_phase + dsp_phase_incr * k;
                auto dsp_phase_index_local = fluid_phase_index(dsp_phase_local);
                for(int j = 0; j < SINC_ORDER; j++)
                {
                    if(j < half - i)
                    {
                        s[j] = start_points[half - i - 1 - j];
                    }
                    else
                    {
                        s[j] = fluid_rvoice_get_float_sample<IS_24BIT>(dsp_data, dsp_data24, dsp_phase_index_local + (j - half));
                    }
                }

                dsp_buf[dsp_i + k] = interp_sinc(s, dsp_phase_local);
            }

            dsp_i += safe_count;
            dsp_phase += dsp_phase_incr * safe_count;
        }

        /* Interpolate the main body — all taps read from live sample data */
        {
            auto safe_count = compute_interpolation_steps<false>(dsp_phase, dsp_phase_incr, end_index, dsp_i);

            for(dsp_t k = 0; k < safe_count; k++)
            {
                std::array<fluid_real_t, SINC_ORDER> s;

                const auto dsp_phase_local = dsp_phase + dsp_phase_incr * k;
                const auto dsp_phase_index_local = fluid_phase_index(dsp_phase_local);
                for(int j = 0; j < SINC_ORDER; j++)
                {
                    s[j] = fluid_rvoice_get_float_sample<IS_24BIT>(dsp_data, dsp_data24, dsp_phase_index_local + (j - half));
                }

                dsp_buf[dsp_i + k] = interp_sinc(s, dsp_phase_local);
            }

            dsp_i += safe_count;
            dsp_phase += dsp_phase_incr * safe_count;
        }

        /* Interpolate the right guard region.
         * For border step e (0-based), the rightmost (e+1) taps are drawn from
         * end_points; the remaining taps read live data at offsets (j-half)
         * relative to dsp_phase_index. end_index+1+e is the phase-index boundary. */
        for(int e = 0; e < right_guard; e++)
        {
            auto safe_count = compute_interpolation_steps<false>(dsp_phase, dsp_phase_incr, end_index + 1 + e, dsp_i);

            for(dsp_t k = 0; k < safe_count; k++)
            {
                std::array<fluid_real_t, SINC_ORDER> s;

                auto dsp_phase_local = dsp_phase + dsp_phase_incr * k;
                auto dsp_phase_index_local = fluid_phase_index(dsp_phase_local);
                for(int j = 0; j < SINC_ORDER; j++)
                {
                    if(j < SINC_ORDER - e - 1)
                    {
                        s[j] = fluid_rvoice_get_float_sample<IS_24BIT>(dsp_data, dsp_data24, dsp_phase_index_local + (j - half));
                    }
                    else
                    {
                        s[j] = end_points[j - (SINC_ORDER - e - 1)];
                    }
                }

                dsp_buf[dsp_i + k] = interp_sinc(s, dsp_phase_local);
            }

            dsp_i += safe_count;
            dsp_phase += dsp_phase_incr * safe_count;
        }

        if(!LOOPING)
        {
            break;    /* break out if not looping (end of sample) */
        }

        /* go back to loop start */
        if(fluid_phase_index(dsp_phase) > end_index + right_guard)
        {
            fluid_wrap_phase<false>(dsp_phase, voice->loopstart, voice->loopend);
            has_looped = true;
            if(!voice->has_looped)
            {
                voice->has_looped = 1;
                start_index = voice->loopstart;
                for (int j = 0; j < half; j++)
                {
                    /* wrap index into the loop in case half >= loop_len */
                    unsigned int idx = voice->loopend - 1 - (j % loop_len);
                    start_points[j] = fluid_rvoice_get_float_sample<IS_24BIT>(dsp_data, dsp_data24, idx);
                }
            }
        }
    } while (dsp_i < FLUID_BUFSIZE); /* break out if filled buffer */

    /* sub 1/2 sample from dsp_phase since sinc interpolation is centered on
     * the (half+1)-th sample point (correct back to real value) */
    fluid_phase_decr(dsp_phase, (fluid_phase_t)0x80000000);

    fluid_normalize_loop_phase(voice, dsp_phase, has_looped);
    voice->phase = dsp_phase;

    return (dsp_i);
}

struct ProcessSilence
{
    template<bool IS_24BIT, bool LOOPING>
    int operator()(fluid_rvoice_t *rvoice, fluid_real_t *FLUID_RESTRICT) const
    {
        return fluid_rvoice_dsp_silence_local<LOOPING>(rvoice);
    }
};

struct InterpolateNone
{
    template<bool IS_24BIT, bool LOOPING>
    int operator()(fluid_rvoice_t *rvoice, fluid_real_t *FLUID_RESTRICT dsp_buf) const
    {
        return fluid_rvoice_dsp_interpolate_none_local<IS_24BIT, LOOPING>(rvoice, dsp_buf);
    }
};

struct InterpolateLinear
{
    template<bool IS_24BIT, bool LOOPING>
    int operator()(fluid_rvoice_t *rvoice, fluid_real_t *FLUID_RESTRICT dsp_buf) const
    {
        return fluid_rvoice_dsp_interpolate_linear_local<IS_24BIT, LOOPING>(rvoice, dsp_buf);
    }
};

struct Interpolate4thOrder
{
    template<bool IS_24BIT, bool LOOPING>
    int operator()(fluid_rvoice_t *rvoice, fluid_real_t *FLUID_RESTRICT dsp_buf) const
    {
        return fluid_rvoice_dsp_interpolate_4th_order_local<IS_24BIT, LOOPING>(rvoice, dsp_buf);
    }
};

template<int SINC_ORDER>
struct InterpolateSinc
{
    template<bool IS_24BIT, bool LOOPING>
    int operator()(fluid_rvoice_t *rvoice, fluid_real_t *FLUID_RESTRICT dsp_buf) const
    {
        return fluid_rvoice_dsp_interpolate_sinc_local<IS_24BIT, LOOPING, SINC_ORDER>(rvoice, dsp_buf);
    }
};

template<typename T>
int dsp_invoker(fluid_rvoice_t *rvoice, fluid_real_t *FLUID_RESTRICT dsp_buf, int looping)
{
    T func;
    bool is_24bit = rvoice->dsp.sample->data24 != NULL;

    if(is_24bit)
    {
        if(looping)
        {
            return func.template operator()<true, true>(rvoice, dsp_buf);
        }
        else
        {
            return func.template operator()<true, false>(rvoice, dsp_buf);
        }
    }
    else
    {
        // This case is most common, thanks to templating it will also become the fastest one
        if(looping)
        {
            return func.template operator()<false, true>(rvoice, dsp_buf);
        }
        else
        {
            return func.template operator()<false, false>(rvoice, dsp_buf);
        }
    }
}

extern "C" int
fluid_rvoice_dsp_silence(fluid_rvoice_t *rvoice, fluid_real_t *FLUID_RESTRICT dsp_buf, int looping)
{
    return dsp_invoker<ProcessSilence>(rvoice, dsp_buf, looping);
}

extern "C" int
fluid_rvoice_dsp_interpolate(fluid_rvoice_t *rvoice, fluid_real_t *FLUID_RESTRICT dsp_buf, int looping)
{
    auto interp_mode = rvoice->dsp.interp_method;
    if(fluid_phase_fract(rvoice->dsp.phase) == 0 && (rvoice->dsp.phase_incr - std::trunc(rvoice->dsp.phase_incr)) == 0)
    {
        interp_mode = FLUID_INTERP_NONE;
#if 0
        FLUID_LOG(FLUID_INFO, "Hit integer phase! %u + %f, %s", fluid_phase_index(rvoice->dsp.phase), rvoice->dsp.phase_incr, rvoice->dsp.sample->name);
    }
    else
    {
        FLUID_LOG(FLUID_INFO, "Non integer phase! %u.%u + %f, %s", fluid_phase_index(rvoice->dsp.phase), fluid_phase_fract(rvoice->dsp.phase), rvoice->dsp.phase_incr, rvoice->dsp.sample->name);
#endif
    }
    return fluid_rvoice_dsp_interpolate_force_mode(rvoice, dsp_buf, looping, interp_mode);
}

extern "C" int
fluid_rvoice_dsp_interpolate_force_mode(fluid_rvoice_t *rvoice, fluid_real_t *FLUID_RESTRICT dsp_buf, int looping, enum fluid_interp interp_mode)
{
    switch(interp_mode)
    {
    case FLUID_INTERP_NONE:
        return dsp_invoker<InterpolateNone>(rvoice, dsp_buf, looping);

    case FLUID_INTERP_LINEAR:
        return dsp_invoker<InterpolateLinear>(rvoice, dsp_buf, looping);

    case FLUID_INTERP_4THORDER:
    default:
        return dsp_invoker<Interpolate4thOrder>(rvoice, dsp_buf, looping);

    case FLUID_INTERP_MID:
        return dsp_invoker<InterpolateSinc<11>>(rvoice, dsp_buf, looping);

    case FLUID_INTERP_HIGH:
        return dsp_invoker<InterpolateSinc<17>>(rvoice, dsp_buf, looping);

    case FLUID_INTERP_HIGHEST:
        return dsp_invoker<InterpolateSinc<25>>(rvoice, dsp_buf, looping);
    }
}