
#include "test.h"
#include "fluidsynth.h"
#include "fluidsynth_priv.h"
#include "fluid_synth.h"
#include "fluid_mod.h"
#include "fluid_voice.h"
#include "fluid_midi.h"

#include <math.h>

enum { Polyphony = 64, Chan = 0, Key = 60 };

static const fluid_real_t Range = 128.0;
static const double Amount = 960.0;
/* loose enough for the rounding errors of single precision builds (enable-floats) */
static const double Eps = 1e-3;

static const int Mapping[] = {FLUID_MOD_SWITCH, FLUID_MOD_LINEAR, FLUID_MOD_CONCAVE, FLUID_MOD_CONVEX};
static const int Polar[] = {FLUID_MOD_UNIPOLAR, FLUID_MOD_BIPOLAR};
static const int Direction[] = {FLUID_MOD_POSITIVE, FLUID_MOD_NEGATIVE};
static const int NoteOffVel[] = {0, 1, 63, 64, 100, 127};

/* Checks the summed modulator value of GEN_FILTERQ on all voices playing Key */
static void assert_mod_value(fluid_synth_t *synth, double expected)
{
    fluid_voice_t *voices[Polyphony];
    int i, count = 0;

    fluid_synth_get_voicelist(synth, voices, Polyphony, -1);

    for(i = 0; i < Polyphony && voices[i] != NULL; i++)
    {
        if(fluid_voice_get_key(voices[i]) == Key)
        {
            TEST_ASSERT(fabs(voices[i]->gen[GEN_FILTERQ].mod - expected) < Eps);
            count++;
        }
    }

    TEST_ASSERT(count > 0);
}

static void stop_all_voices(fluid_synth_t *synth)
{
    TEST_SUCCESS(fluid_synth_all_sounds_off(synth, Chan));
    fluid_synth_process(synth, fluid_synth_get_internal_bufsize(synth), 0, NULL, 0, NULL);
    TEST_ASSERT(fluid_synth_get_active_voice_count(synth) == 0);
}

static void set_noteoff_vel_mod(fluid_mod_t *mod, int flags)
{
    fluid_mod_set_source1(mod, FLUID_MOD_NOTEOFF_VELOCITY, FLUID_MOD_GC | flags);
    fluid_mod_set_source2(mod, FLUID_MOD_NONE, 0);
    fluid_mod_set_dest(mod, GEN_FILTERQ);
    fluid_mod_set_amount(mod, Amount);
}

static void test_mappings(fluid_synth_t *synth)
{
    unsigned int i, j, k, v;

    for(i = 0; i < FLUID_N_ELEMENTS(Mapping); i++)
    {
        for(j = 0; j < FLUID_N_ELEMENTS(Polar); j++)
        {
            for(k = 0; k < FLUID_N_ELEMENTS(Direction); k++)
            {
                fluid_mod_t mod = {0};
                set_noteoff_vel_mod(&mod, Mapping[i] | Polar[j] | Direction[k]);
                TEST_SUCCESS(fluid_synth_add_default_mod(synth, &mod, FLUID_SYNTH_OVERWRITE));

                for(v = 0; v < FLUID_N_ELEMENTS(NoteOffVel); v++)
                {
                    double expected = Amount * fluid_mod_transform_source_value(&mod, NoteOffVel[v], Range, TRUE, NULL);

                    TEST_SUCCESS(fluid_synth_noteon(synth, Chan, Key, 100));
                    /* the mapped value is zero until the noteoff arrives, regardless of the mapping */
                    assert_mod_value(synth, 0.0);

                    TEST_SUCCESS(fluid_synth_noteoff2(synth, Chan, Key, NoteOffVel[v]));
                    assert_mod_value(synth, expected);

                    stop_all_voices(synth);
                }

                TEST_SUCCESS(fluid_synth_remove_default_mod(synth, &mod));
            }
        }
    }
}

int main(void)
{
    fluid_settings_t *settings;
    fluid_synth_t *synth;
    fluid_midi_event_t *evt;
    fluid_midi_router_t *router;
    fluid_sequencer_t *seq;
    fluid_event_t *seq_evt;
    fluid_mod_t mod = {0};

    settings = new_fluid_settings();
    TEST_ASSERT(settings != NULL);
    TEST_SUCCESS(fluid_settings_setint(settings, "synth.reverb.active", 0));
    TEST_SUCCESS(fluid_settings_setint(settings, "synth.chorus.active", 0));
    TEST_SUCCESS(fluid_settings_setint(settings, "synth.polyphony", Polyphony));

    synth = new_fluid_synth(settings);
    TEST_ASSERT(synth != NULL);
    TEST_ASSERT(fluid_synth_sfload(synth, TEST_SOUNDFONT, 1) != FLUID_FAILED);

    test_mappings(synth);

    set_noteoff_vel_mod(&mod, FLUID_MOD_LINEAR | FLUID_MOD_UNIPOLAR | FLUID_MOD_POSITIVE);
    TEST_SUCCESS(fluid_synth_add_default_mod(synth, &mod, FLUID_SYNTH_OVERWRITE));

    TEST_SUCCESS(fluid_synth_noteon(synth, Chan, Key, 100));
    TEST_SUCCESS(fluid_synth_noteoff2(synth, Chan, Key, 32));
    assert_mod_value(synth, Amount * 32 / Range);
    stop_all_voices(synth);

    /* a noteon with velocity zero is a noteoff with velocity 64 */
    TEST_SUCCESS(fluid_synth_noteon(synth, Chan, Key, 100));
    TEST_SUCCESS(fluid_synth_noteon(synth, Chan, Key, 0));
    assert_mod_value(synth, Amount * 64 / Range);
    stop_all_voices(synth);

    /* so is a noteoff without velocity */
    TEST_SUCCESS(fluid_synth_noteon(synth, Chan, Key, 100));
    TEST_SUCCESS(fluid_synth_noteoff(synth, Chan, Key));
    assert_mod_value(synth, Amount * 64 / Range);
    stop_all_voices(synth);

    /* the velocity of MIDI noteoff events is passed through */
    evt = new_fluid_midi_event();
    TEST_ASSERT(evt != NULL);
    TEST_SUCCESS(fluid_synth_noteon(synth, Chan, Key, 100));
    fluid_midi_event_set_type(evt, NOTE_OFF);
    fluid_midi_event_set_channel(evt, Chan);
    fluid_midi_event_set_key(evt, Key);
    fluid_midi_event_set_velocity(evt, 96);
    TEST_SUCCESS(fluid_synth_handle_midi_event(synth, evt));
    assert_mod_value(synth, Amount * 96 / Range);
    stop_all_voices(synth);

    /* the MIDI router turns a noteon with velocity zero into a noteoff with velocity 64 */
    router = new_fluid_midi_router(settings, fluid_synth_handle_midi_event, synth);
    TEST_ASSERT(router != NULL);
    TEST_SUCCESS(fluid_synth_noteon(synth, Chan, Key, 100));
    fluid_midi_event_set_type(evt, NOTE_ON);
    fluid_midi_event_set_velocity(evt, 0);
    TEST_SUCCESS(fluid_midi_router_handle_midi_event(router, evt));
    assert_mod_value(synth, Amount * 64 / Range);
    stop_all_voices(synth);
    delete_fluid_midi_router(router);

    /* the sequencer passes the noteoff velocity through, defaulting to 64 */
    seq = new_fluid_sequencer2(0);
    TEST_ASSERT(seq != NULL);
    seq_evt = new_fluid_event();
    TEST_ASSERT(seq_evt != NULL);
    fluid_event_set_source(seq_evt, -1);
    fluid_event_set_dest(seq_evt, fluid_sequencer_register_fluidsynth(seq, synth));

    TEST_SUCCESS(fluid_synth_noteon(synth, Chan, Key, 100));
    fluid_event_noteoff2(seq_evt, Chan, Key, 20);
    fluid_sequencer_send_now(seq, seq_evt);
    assert_mod_value(synth, Amount * 20 / Range);
    stop_all_voices(synth);

    TEST_SUCCESS(fluid_synth_noteon(synth, Chan, Key, 100));
    fluid_event_noteoff(seq_evt, Chan, Key);
    fluid_sequencer_send_now(seq, seq_evt);
    assert_mod_value(synth, Amount * 64 / Range);
    stop_all_voices(synth);

    TEST_SUCCESS(fluid_synth_noteon(synth, Chan, Key, 100));
    fluid_midi_event_set_type(evt, NOTE_OFF);
    fluid_midi_event_set_velocity(evt, 40);
    TEST_SUCCESS(fluid_event_from_midi_event(seq_evt, evt));
    fluid_sequencer_send_now(seq, seq_evt);
    assert_mod_value(synth, Amount * 40 / Range);
    stop_all_voices(synth);

    delete_fluid_event(seq_evt);
    delete_fluid_sequencer(seq);
    delete_fluid_midi_event(evt);

    /* noteoff modulators are applied while the voice is held by the sustain pedal */
    TEST_SUCCESS(fluid_synth_cc(synth, Chan, SUSTAIN_SWITCH, 127));
    TEST_SUCCESS(fluid_synth_noteon(synth, Chan, Key, 100));
    TEST_SUCCESS(fluid_synth_noteoff2(synth, Chan, Key, 127));
    assert_mod_value(synth, Amount * 127 / Range);
    TEST_SUCCESS(fluid_synth_cc(synth, Chan, SUSTAIN_SWITCH, 0));
    stop_all_voices(synth);

    TEST_SUCCESS(fluid_synth_remove_default_mod(synth, &mod));

    /* the noteoff velocity also works as secondary source */
    fluid_mod_set_source1(&mod, FLUID_MOD_VELOCITY, FLUID_MOD_GC | FLUID_MOD_LINEAR | FLUID_MOD_UNIPOLAR | FLUID_MOD_POSITIVE);
    fluid_mod_set_source2(&mod, FLUID_MOD_NOTEOFF_VELOCITY, FLUID_MOD_GC | FLUID_MOD_SWITCH | FLUID_MOD_UNIPOLAR | FLUID_MOD_NEGATIVE);
    TEST_SUCCESS(fluid_synth_add_default_mod(synth, &mod, FLUID_SYNTH_OVERWRITE));

    TEST_SUCCESS(fluid_synth_noteon(synth, Chan, Key, 100));
    assert_mod_value(synth, 0.0);
    TEST_SUCCESS(fluid_synth_noteoff2(synth, Chan, Key, 0));
    assert_mod_value(synth, Amount * 100 / Range);
    stop_all_voices(synth);

    TEST_SUCCESS(fluid_synth_noteon(synth, Chan, Key, 100));
    TEST_ASSERT(fluid_synth_noteoff2(synth, Chan, Key, 128) == FLUID_FAILED);
    TEST_ASSERT(fluid_synth_noteoff2(synth, Chan, Key, -1) == FLUID_FAILED);
    assert_mod_value(synth, 0.0);
    stop_all_voices(synth);

    delete_fluid_synth(synth);
    delete_fluid_settings(settings);

    return EXIT_SUCCESS;
}
