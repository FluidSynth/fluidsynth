
#include "test.h"
#include "fluidsynth.h"
#include "fluidsynth_priv.h"
#include "fluid_synth.h"
#include "fluid_voice.h"
#include "fluid_chan.h"
#include "fluid_mod.h"

/* fluid_voice_calculate_pitch is not declared in the header, forward declare it here */
fluid_real_t fluid_voice_calculate_pitch(fluid_voice_t *voice, int key);

/* Regression test for GHSA-pxcf-p2rm-2g6g / GHSA-ggq5-53v8-xp6p
 *
 * Root keys and key numbers taken from SF2 / DLS files (sample origpitch, DLS wsmp unity_note,
 * GEN_OVERRIDEROOTKEY, GEN_KEYNUM incl. its modulation) are not limited to 0..127. They must not be used
 * to index the 128-entry pitch table of the tuning that is active on every channel by default.
 *
 * The default tuning is equal temperament, i.e. pitch[k] == 100 * k.
 */

static void reset_voice(fluid_synth_t *synth, fluid_voice_t *voice, fluid_sample_t *sample)
{
    FLUID_MEMSET(sample, 0, sizeof(*sample));
    sample->origpitch = 60;
    sample->samplerate = 44100;

    FLUID_MEMSET(voice->gen, 0, sizeof(voice->gen));
    FLUID_MEMSET(voice->mod, 0, sizeof(voice->mod));
    voice->channel = synth->channel[0];
    voice->sample = sample;
    voice->key = 60;

    voice->gen[GEN_OVERRIDEROOTKEY].val = -1;
    voice->gen[GEN_KEYNUM].val = -1;
    voice->gen[GEN_SCALETUNE].val = 100;
}

int main(void)
{
    fluid_settings_t *settings = new_fluid_settings();
    fluid_synth_t *synth = new_fluid_synth(settings);
    fluid_voice_t *voice = synth->voice[0];
    fluid_channel_t *chan = synth->channel[0];
    fluid_sample_t sample;

    /* T0: precondition, tuning 0/0 is active by default (MIDI RP-020) */
    TEST_ASSERT(fluid_channel_has_tuning(chan));

    /* T1: out-of-range sample root key (SF2 shdr origpitch, DLS wsmp unity_note) is clamped to 127 */
    reset_voice(synth, voice, &sample);
    voice->gen[GEN_SCALETUNE].val = 50;
    voice->gen[GEN_KEYNUM].val = 60;

    sample.origpitch = 195;
    fluid_voice_update_param(voice, GEN_OVERRIDEROOTKEY);
    TEST_ASSERT(fluid_voice_calculate_pitch(voice, 60) == 9350);

    sample.origpitch = 65535;
    fluid_voice_update_param(voice, GEN_OVERRIDEROOTKEY);
    TEST_ASSERT(fluid_voice_calculate_pitch(voice, 60) == 9350);

    /* T2: out-of-range GEN_OVERRIDEROOTKEY (SF2 igen, DLS wsmp unity_note) is clamped to 127 */
    reset_voice(synth, voice, &sample);
    voice->gen[GEN_SCALETUNE].val = 50;
    voice->gen[GEN_KEYNUM].val = 60;

    voice->gen[GEN_OVERRIDEROOTKEY].val = 32767;
    fluid_voice_update_param(voice, GEN_OVERRIDEROOTKEY);
    TEST_ASSERT(fluid_voice_calculate_pitch(voice, 60) == 9350);

    voice->gen[GEN_OVERRIDEROOTKEY].val = 65535;
    fluid_voice_update_param(voice, GEN_OVERRIDEROOTKEY);
    TEST_ASSERT(fluid_voice_calculate_pitch(voice, 60) == 9350);

    /* T3: out-of-range GEN_KEYNUM is clamped to 127 */
    reset_voice(synth, voice, &sample);
    voice->gen[GEN_KEYNUM].val = 32767;
    fluid_voice_update_param(voice, GEN_OVERRIDEROOTKEY);
    TEST_ASSERT(voice->gen[GEN_PITCH].val == 12700);
    TEST_ASSERT(fluid_voice_calculate_pitch(voice, fluid_voice_get_actual_key(voice)) == 12700);

    /* T4: negative keys (e.g. DLS keynum_scale < 0) are clamped to 0 */
    reset_voice(synth, voice, &sample);
    fluid_voice_update_param(voice, GEN_OVERRIDEROOTKEY);
    TEST_ASSERT(fluid_voice_calculate_pitch(voice, -300) == 0);

    /* T5: fluid_channel_get_key_pitch() clamps as well */
    TEST_ASSERT(fluid_channel_get_key_pitch(chan, 325) == 12700);
    TEST_ASSERT(fluid_channel_get_key_pitch(chan, -325) == 0);

    /* T6: GEN_KEYNUM pushed out of range by a modulator (e.g. from an SF2 DMOD chunk) reaching
     * fluid_channel_get_key_pitch() via calculate_hold_decay_buffers() */
    reset_voice(synth, voice, &sample);
    voice->gen[GEN_KEYNUM].mod = 2686;
    voice->gen[GEN_KEYTOMODENVHOLD].val = 100;
    voice->gen[GEN_KEYTOVOLENVHOLD].val = 100;
    fluid_voice_update_param(voice, GEN_MODENVHOLD);
    fluid_voice_update_param(voice, GEN_VOLENVHOLD);
    TEST_ASSERT(fluid_channel_get_key_pitch(chan, fluid_voice_get_actual_key(voice)) == 12700);

    /* T7: fluid_voice_get_actual_key() itself returns a valid MIDI key */
    TEST_ASSERT(fluid_voice_get_actual_key(voice) == 127);
    voice->gen[GEN_KEYNUM].mod = 1e30f;
    TEST_ASSERT(fluid_voice_get_actual_key(voice) == 127);

    /* T8: fluid_synth_alloc_voice() rejects keys outside the MIDI range */
    {
        short data[64] = { 0 };
        fluid_sample_t *valid_sample = new_fluid_sample();
        TEST_ASSERT(valid_sample != NULL);
        TEST_SUCCESS(fluid_sample_set_sound_data(valid_sample, data, NULL, FLUID_N_ELEMENTS(data), 44100, 0));

        TEST_ASSERT(fluid_synth_alloc_voice(synth, valid_sample, 0, 128, 100) == NULL);
        TEST_ASSERT(fluid_synth_alloc_voice(synth, valid_sample, 0, -1, 100) == NULL);
        delete_fluid_sample(valid_sample);
    }

    /* T9: polyphonic key pressure lookup does not exceed the 128-entry key pressure table */
    {
        fluid_mod_t *mod = new_fluid_mod();
        TEST_ASSERT(mod != NULL);
        fluid_mod_set_source1(mod, FLUID_MOD_KEYPRESSURE, FLUID_MOD_GC | FLUID_MOD_LINEAR | FLUID_MOD_UNIPOLAR | FLUID_MOD_POSITIVE);
        fluid_mod_set_source2(mod, FLUID_MOD_NONE, FLUID_MOD_GC | FLUID_MOD_LINEAR | FLUID_MOD_UNIPOLAR | FLUID_MOD_POSITIVE);
        fluid_mod_set_dest(mod, GEN_ATTENUATION);
        fluid_mod_set_amount(mod, 128);

        reset_voice(synth, voice, &sample);
        voice->key = 200;
        fluid_channel_set_key_pressure(chan, 127, 64);
        TEST_ASSERT(fluid_mod_get_value(mod, voice) == 64);
        delete_fluid_mod(mod);
    }

    delete_fluid_synth(synth);
    delete_fluid_settings(settings);
    return EXIT_SUCCESS;
}
