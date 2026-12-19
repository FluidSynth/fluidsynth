#include "test.h"
#include "fluidsynth.h"
#include "fluid_synth.h"
#include "fluid_rev.h"
#include "fluid_chorus.h"

#include <math.h>
#include <stdlib.h>

/*
 * Regression test for finding #118 (High).
 *
 * The numeric settings layer used to validate a value with
 *
 *     if(val < setting->min || val > setting->max)   (src/utils/fluid_settings.c)
 *
 * which is false for NaN, so a NaN was accepted and stored.  The value was
 * then propagated to the DSP where it was converted to an integer, e.g.
 * in fluid_chorus.c:
 *
 *     chorus->mod_depth = (int)(chorus->depth_ms / 1000.0 * chorus->sample_rate);
 *
 * For NaN that conversion is undefined behaviour (UBSan: "nan is outside the
 * range of representable values of type 'int'") and produced INT_MIN/2, which
 * made get_mod_delay() compute a read index far outside the delay line
 * (ASan: SEGV / heap out-of-bounds read at src/rvoice/fluid_chorus.c:430).
 *
 * The same NaN hole existed in the duplicated per-group validators
 * fluid_synth_chorus_set_param()/fluid_synth_reverb_set_param() in
 * src/synth/fluid_synth.c, which is why both the settings API and the
 * per-group API are checked here.
 *
 * Expected behaviour: every bounded numeric setting rejects NaN (and the
 * infinities), while ordinary in-range values keep working and the synth
 * continues to render normally.
 *
 * The test is hermetic: it only uses the public API and renders silence, no
 * file, network or audio device access.
 */

int main(void)
{
    fluid_settings_t *settings;
    fluid_synth_t *synth;
    double value = 0.0;
    short left[64];
    short right[64];
    /* The TCP shell and the config file both parse the argument with strtod,
     * so this is the exact value that used to reach fluid_settings_setnum(). */
    const double nan_from_shell = strtod("nan", NULL);
    /* INFINITY is C99 only, so obtain infinity at runtime as well. */
    const double inf_from_shell = strtod("inf", NULL);

    TEST_DISABLE_STDOUT_BUFFERING();

    settings = new_fluid_settings();
    TEST_ASSERT(settings != NULL);

    /* 1. The numeric settings API must reject NaN (the root cause). */
    TEST_ASSERT(fluid_settings_setnum(settings, "synth.chorus.depth", nan_from_shell) == FLUID_FAILED);
    TEST_ASSERT(fluid_settings_setnum(settings, "synth.chorus.speed", nan_from_shell) == FLUID_FAILED);
    TEST_ASSERT(fluid_settings_setnum(settings, "synth.chorus.level", nan_from_shell) == FLUID_FAILED);
    TEST_ASSERT(fluid_settings_setnum(settings, "synth.reverb.room-size", nan_from_shell) == FLUID_FAILED);
    TEST_ASSERT(fluid_settings_setnum(settings, "synth.reverb.damp", nan_from_shell) == FLUID_FAILED);
    TEST_ASSERT(fluid_settings_setnum(settings, "synth.reverb.width", nan_from_shell) == FLUID_FAILED);
    TEST_ASSERT(fluid_settings_setnum(settings, "synth.reverb.level", nan_from_shell) == FLUID_FAILED);
    TEST_ASSERT(fluid_settings_setnum(settings, "synth.sample-rate", nan_from_shell) == FLUID_FAILED);

    /* 2. Infinities and ordinary out-of-range values must stay rejected ... */
    TEST_ASSERT(fluid_settings_setnum(settings, "synth.chorus.depth", inf_from_shell) == FLUID_FAILED);
    TEST_ASSERT(fluid_settings_setnum(settings, "synth.chorus.depth", -inf_from_shell) == FLUID_FAILED);
    TEST_ASSERT(fluid_settings_setnum(settings, "synth.chorus.depth", 1e9) == FLUID_FAILED);

    /* 3. ... and valid values must not be over-rejected. */
    TEST_ASSERT(fluid_settings_setnum(settings, "synth.chorus.depth", 1.5) == FLUID_OK);
    TEST_ASSERT(fluid_settings_getnum(settings, "synth.chorus.depth", &value) == FLUID_OK);
    TEST_ASSERT(value == 1.5);

    synth = new_fluid_synth(settings);
    TEST_ASSERT(synth != NULL);

    /* 4. The duplicated per-group validators must reject NaN as well. */
    TEST_ASSERT(fluid_synth_chorus_set_param(synth, -1, FLUID_CHORUS_DEPTH, nan_from_shell) == FLUID_FAILED);
    TEST_ASSERT(fluid_synth_chorus_set_param(synth, -1, FLUID_CHORUS_SPEED, nan_from_shell) == FLUID_FAILED);
    TEST_ASSERT(fluid_synth_chorus_set_param(synth, -1, FLUID_CHORUS_LEVEL, nan_from_shell) == FLUID_FAILED);
    /* Integer parameters are validated through an (int) cast, which is itself
     * undefined for NaN, so they must be rejected before that cast. */
    TEST_ASSERT(fluid_synth_chorus_set_param(synth, -1, FLUID_CHORUS_NR, nan_from_shell) == FLUID_FAILED);
    TEST_ASSERT(fluid_synth_chorus_set_param(synth, -1, FLUID_CHORUS_TYPE, nan_from_shell) == FLUID_FAILED);
    TEST_ASSERT(fluid_synth_reverb_set_param(synth, -1, FLUID_REVERB_ROOMSIZE, nan_from_shell) == FLUID_FAILED);
    TEST_ASSERT(fluid_synth_reverb_set_param(synth, -1, FLUID_REVERB_DAMP, nan_from_shell) == FLUID_FAILED);
    TEST_ASSERT(fluid_synth_reverb_set_param(synth, -1, FLUID_REVERB_WIDTH, nan_from_shell) == FLUID_FAILED);
    TEST_ASSERT(fluid_synth_reverb_set_param(synth, -1, FLUID_REVERB_LEVEL, nan_from_shell) == FLUID_FAILED);

    /* 5. The live settings update callback (the `set` shell command and the
     *    config file both end up here) must reject NaN too. */
    TEST_ASSERT(fluid_settings_setnum(settings, "synth.chorus.depth", nan_from_shell) == FLUID_FAILED);
    TEST_ASSERT(fluid_synth_get_chorus_group_depth(synth, -1, &value) == FLUID_OK);
    TEST_ASSERT(value == 1.5);

    /* 6. With a valid finite depth the chorus DSP must still run and render
     *    without sanitizer complaints; before the fix the NaN above had been
     *    stored and this render died in get_mod_delay(). */
    fluid_synth_set_chorus_on(synth, 1);
    TEST_ASSERT(fluid_synth_set_chorus_group_depth(synth, -1, 2.0) == FLUID_OK);
    TEST_ASSERT(fluid_synth_write_s16(synth, 64, left, 0, 1, right, 0, 1) == FLUID_OK);

    delete_fluid_synth(synth);
    delete_fluid_settings(settings);

    return EXIT_SUCCESS;
}
