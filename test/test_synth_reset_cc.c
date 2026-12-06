
#include "test.h"
#include "fluidsynth.h"
#include "fluidsynth_priv.h"
#include "fluid_synth.h"
#include "fluid_midi.h"
#include "fluid_chan.h"
#include <string.h>

// render enough samples to go past the release phase of the voice
enum { SAMPLES=100*1024 };

static void test_sustain(fluid_synth_t* synth, int chan)
{
    // depress sustain pedal
    TEST_SUCCESS(fluid_synth_cc(synth, chan, SUSTAIN_SWITCH, 127));
    TEST_SUCCESS(fluid_synth_process(synth, SAMPLES, 0, NULL, 0, NULL));

    // hit a note, after some (render-)time has passed
    TEST_SUCCESS(fluid_synth_noteon(synth, chan, 60, 127));

    // trigger the dsp loop to force rvoice creation
    TEST_SUCCESS(fluid_synth_process(synth, SAMPLES, 0, NULL, 0, NULL));

    // one voice must be playing by now
    TEST_ASSERT(fluid_synth_get_active_voice_count(synth) == 2);

    // send noteoff
    TEST_SUCCESS(fluid_synth_noteoff(synth, chan, 60));

    // voice stays on
    TEST_SUCCESS(fluid_synth_process(synth, SAMPLES, 0, NULL, 0, NULL));
    TEST_ASSERT(fluid_synth_get_active_voice_count(synth) == 2);

    // reset controllers
    TEST_SUCCESS(fluid_synth_cc(synth, chan, ALL_CTRL_OFF, 0));

    // voice should be off now
    TEST_SUCCESS(fluid_synth_process(synth, SAMPLES, 0, NULL, 0, NULL));
    TEST_ASSERT(fluid_synth_get_active_voice_count(synth) == 0);
}

static void test_sostenuto(fluid_synth_t *synth, int chan, int sustain_takeover)
{
    // play a note
    TEST_SUCCESS(fluid_synth_noteon(synth, chan, 60, 127));
    TEST_SUCCESS(fluid_synth_process(synth, SAMPLES, 0, NULL, 0, NULL));

    // depress sostenuto pedal
    TEST_ASSERT(fluid_synth_get_active_voice_count(synth) == 2);
    TEST_SUCCESS(fluid_synth_cc(synth, chan, SOSTENUTO_SWITCH, 127));

    /* Repeated CC66 on-values must not capture notes played after pedal-down. */
    TEST_SUCCESS(fluid_synth_noteon(synth, chan, 61, 127));
    TEST_SUCCESS(fluid_synth_cc(synth, chan, SOSTENUTO_SWITCH, 127));
    TEST_SUCCESS(fluid_synth_cc(synth, chan, SOSTENUTO_SWITCH, 64));
    TEST_SUCCESS(fluid_synth_noteoff(synth, chan, 61));
    TEST_SUCCESS(fluid_synth_process(synth, SAMPLES, 0, NULL, 0, NULL));
    TEST_ASSERT(fluid_synth_get_active_voice_count(synth) == 2);

    // send noteoff right afterwards
    TEST_SUCCESS(fluid_synth_noteoff(synth, chan, 60));

    // voice stays on after rendering
    TEST_SUCCESS(fluid_synth_process(synth, SAMPLES, 0, NULL, 0, NULL));
    TEST_ASSERT(fluid_synth_get_active_voice_count(synth) == 2);

    if(sustain_takeover)
    {
        /* Release notes played after sostenuto was pressed. */
        TEST_SUCCESS(fluid_synth_noteon(synth, chan, 64, 127));
        TEST_SUCCESS(fluid_synth_noteoff(synth, chan, 64));
        TEST_SUCCESS(fluid_synth_process(synth, SAMPLES, 0, NULL, 0, NULL));
        TEST_ASSERT(fluid_synth_get_active_voice_count(synth) == 2);

        /* Press sustain after key-up, then release sostenuto. */
        TEST_SUCCESS(fluid_synth_cc(synth, chan, SUSTAIN_SWITCH, 127));
        TEST_SUCCESS(fluid_synth_cc(synth, chan, SOSTENUTO_SWITCH, 0));
        TEST_SUCCESS(fluid_synth_process(synth, SAMPLES, 0, NULL, 0, NULL));
        TEST_ASSERT(fluid_synth_get_active_voice_count(synth) == 2);
    }

    // reset controllers
    TEST_SUCCESS(fluid_synth_cc(synth, chan, ALL_CTRL_OFF, 0));

    // voice should be off now
    TEST_SUCCESS(fluid_synth_process(synth, SAMPLES, 0, NULL, 0, NULL));
    TEST_ASSERT(fluid_synth_get_active_voice_count(synth) == 0);
}

static void test_pedal_overlap(fluid_synth_t *synth, int mono, int first_up)
{
    int second_up = first_up == SUSTAIN_SWITCH ? SOSTENUTO_SWITCH : SUSTAIN_SWITCH;

    TEST_SUCCESS(fluid_synth_system_reset(synth));
    if(mono)
    {
        TEST_SUCCESS(fluid_synth_reset_basic_channel(synth, -1));
        TEST_SUCCESS(fluid_synth_set_basic_channel(synth, 0, FLUID_CHANNEL_MODE_OMNION_MONO, 1));
    }

    TEST_SUCCESS(fluid_synth_noteon(synth, 0, 60, 127));
    TEST_SUCCESS(fluid_synth_cc(synth, 0, SUSTAIN_SWITCH, 127));
    TEST_SUCCESS(fluid_synth_cc(synth, 0, SOSTENUTO_SWITCH, 127));
    TEST_SUCCESS(fluid_synth_noteoff(synth, 0, 60));
    TEST_SUCCESS(fluid_synth_cc(synth, 0, first_up, 0));
    TEST_SUCCESS(fluid_synth_process(synth, SAMPLES, 0, NULL, 0, NULL));
    TEST_ASSERT(fluid_synth_get_active_voice_count(synth) == 2);

    if(mono && first_up == SOSTENUTO_SWITCH)
    {
        /* Cut the previous mono note when the next key is pressed. */
        TEST_SUCCESS(fluid_synth_noteon(synth, 0, 64, 127));
        TEST_SUCCESS(fluid_synth_process(synth, SAMPLES, 0, NULL, 0, NULL));
        TEST_ASSERT(fluid_synth_get_active_voice_count(synth) == 2);
        TEST_SUCCESS(fluid_synth_noteoff(synth, 0, 64));
    }

    TEST_SUCCESS(fluid_synth_cc(synth, 0, second_up, 0));
    TEST_SUCCESS(fluid_synth_process(synth, SAMPLES, 0, NULL, 0, NULL));
    TEST_ASSERT(fluid_synth_get_active_voice_count(synth) == 0);
}

/* Exercise global CC66 with different pedal states on the receiving channels. */
static void test_sostenuto_global(fluid_synth_t *synth)
{
    unsigned int orderid;

    TEST_SUCCESS(fluid_synth_system_reset(synth));
    TEST_SUCCESS(fluid_synth_reset_basic_channel(synth, -1));
    TEST_SUCCESS(fluid_synth_set_basic_channel(synth, 1, FLUID_CHANNEL_MODE_OMNIOFF_MONO, 2));
    TEST_SUCCESS(fluid_synth_noteon(synth, 1, 60, 127));
    TEST_SUCCESS(fluid_synth_cc(synth, 1, SOSTENUTO_SWITCH, 127));
    orderid = synth->channel[1]->sostenuto_orderid;
    TEST_SUCCESS(fluid_synth_noteon(synth, 2, 60, 127));
    TEST_SUCCESS(fluid_synth_cc(synth, 2, SOSTENUTO_SWITCH, 63));

    TEST_SUCCESS(fluid_synth_cc(synth, 0, SOSTENUTO_SWITCH, 64));
    TEST_ASSERT(synth->channel[1]->sostenuto_orderid == orderid);
    TEST_ASSERT(synth->channel[2]->sostenuto_orderid == synth->noteid);
    TEST_SUCCESS(fluid_synth_system_reset(synth));
}

static void test_portamento_fromkey(fluid_synth_t* synth, int chan)
{
    int ptc;

    // Portamento is disabled
    TEST_SUCCESS(fluid_synth_cc(synth, chan, PORTAMENTO_CTRL, 127));
    TEST_SUCCESS(fluid_synth_get_cc(synth, chan, PORTAMENTO_CTRL, &ptc));
    TEST_ASSERT(ptc == 127);
    
    TEST_SUCCESS(fluid_synth_cc(synth, chan, ALL_CTRL_OFF, 0));
    
    // Because PTC is used for modulating, it should be reset to zero
    TEST_SUCCESS(fluid_synth_get_cc(synth, chan, PORTAMENTO_CTRL, &ptc));
    TEST_ASSERT(!fluid_channel_is_valid_note(ptc));
    
    // Enable Portamento
    TEST_SUCCESS(fluid_synth_cc(synth, chan, PORTAMENTO_SWITCH, 64));
    TEST_SUCCESS(fluid_synth_cc(synth, chan, PORTAMENTO_TIME_MSB, 10));
    TEST_SUCCESS(fluid_synth_get_cc(synth, chan, PORTAMENTO_SWITCH, &ptc));
    TEST_ASSERT(ptc == 64);
    TEST_SUCCESS(fluid_synth_get_cc(synth, chan, PORTAMENTO_TIME_MSB, &ptc));
    TEST_ASSERT(ptc == 10);
    
    TEST_SUCCESS(fluid_synth_cc(synth, chan, ALL_CTRL_OFF, 0));
    TEST_SUCCESS(fluid_synth_get_cc(synth, chan, PORTAMENTO_CTRL, &ptc));
    TEST_ASSERT(!fluid_channel_is_valid_note(ptc));
    TEST_SUCCESS(fluid_synth_get_cc(synth, chan, PORTAMENTO_SWITCH, &ptc));
    TEST_ASSERT(ptc == 0);
    TEST_SUCCESS(fluid_synth_get_cc(synth, chan, PORTAMENTO_TIME_MSB, &ptc));
    TEST_ASSERT(ptc == 0);
    
    // Portamento is disabled
    TEST_SUCCESS(fluid_synth_cc(synth, chan, PORTAMENTO_CTRL, 127));
    TEST_SUCCESS(fluid_synth_get_cc(synth, chan, PORTAMENTO_CTRL, &ptc));
    TEST_ASSERT(ptc == 127);
    
    TEST_SUCCESS(fluid_synth_cc(synth, chan, ALL_CTRL_OFF, 0));
    
    // Because PTC is used for modulating, it should be reset to zero
    TEST_SUCCESS(fluid_synth_get_cc(synth, chan, PORTAMENTO_CTRL, &ptc));
    TEST_ASSERT(!fluid_channel_is_valid_note(ptc));
}

static void test_all_off_monolist(fluid_synth_t *synth, int all_sounds)
{
    int scenario;
    int (*all_off)(fluid_synth_t *, int) = all_sounds ? fluid_synth_all_sounds_off : fluid_synth_all_notes_off;
    int ctrl = all_sounds ? ALL_SOUND_OFF : ALL_NOTES_OFF;

    for(scenario = all_sounds ? 1 : 0; scenario < 4; scenario++)
    {
        int other_notes = scenario == 3 ? 0 : 2;

        TEST_SUCCESS(fluid_synth_system_reset(synth));
        TEST_SUCCESS(fluid_synth_reset_basic_channel(synth, -1));
        TEST_SUCCESS(fluid_synth_set_basic_channel(synth, 0,
                     scenario == 0 ? FLUID_CHANNEL_MODE_OMNION_POLY : FLUID_CHANNEL_MODE_OMNIOFF_MONO, 1));
        TEST_SUCCESS(fluid_synth_set_basic_channel(synth, 1, FLUID_CHANNEL_MODE_OMNIOFF_MONO, 1));
        TEST_SUCCESS(fluid_synth_noteon(synth, 0, 60, 100));
        TEST_SUCCESS(fluid_synth_noteon(synth, 0, 64, 100));
        TEST_SUCCESS(fluid_synth_noteon(synth, 1, 60, 100));
        TEST_SUCCESS(fluid_synth_noteon(synth, 1, 64, 100));
        TEST_SUCCESS(fluid_synth_process(synth, SAMPLES, 0, NULL, 0, NULL));

        if(scenario == 0)
        {
            TEST_SUCCESS(fluid_synth_cc(synth, 0, POLY_OFF, 1));
        }
        else if(scenario == 1)
        {
            TEST_SUCCESS(fluid_synth_cc(synth, 0, ctrl, 0));
        }
        else
        {
            TEST_SUCCESS(all_off(synth, scenario == 3 ? -1 : 0));
        }

        TEST_ASSERT(synth->channel[0]->n_notes == 0);
        TEST_ASSERT(!(synth->channel[0]->mode & FLUID_CHANNEL_LEGATO_PLAYING));
        TEST_ASSERT(synth->channel[1]->n_notes == other_notes);
        TEST_ASSERT(!!(synth->channel[1]->mode & FLUID_CHANNEL_LEGATO_PLAYING) == !!other_notes);
        TEST_SUCCESS(fluid_synth_process(synth, SAMPLES, 0, NULL, 0, NULL));
        /* Release a new note after the stop command to check for stale-key revival. */
        TEST_SUCCESS(fluid_synth_noteon(synth, 0, 67, 100));
        TEST_SUCCESS(fluid_synth_noteoff(synth, 0, 67));
        TEST_SUCCESS(fluid_synth_process(synth, SAMPLES, 0, NULL, 0, NULL));
        TEST_ASSERT(fluid_synth_get_active_voice_count(synth) == other_notes);
    }
}

/* Check the Bank Select MSB defaults on every channel. */
static void test_bank_select_defaults(fluid_synth_t *synth, int melodic_msb, int drum_msb)
{
    int chan, msb;

    for(chan = 0; chan < fluid_synth_count_midi_channels(synth); chan++)
    {
        TEST_SUCCESS(fluid_synth_get_cc(synth, chan, BANK_SELECT_MSB, &msb));
        TEST_ASSERT(msb == (chan == 9 ? drum_msb : melodic_msb));
    }
}

/* Check Bank Select at creation, system reset and mode-specific SysEx reset. */
static void test_bank_select_reset(const char *style, const char *sysex, int len,
                                   int melodic_msb, int drum_msb)
{
    fluid_settings_t *settings = new_fluid_settings();
    fluid_synth_t *synth;
    fluid_preset_t *preset;
    int msb, lsb;
    char gm_sysex[] = { MIDI_SYSEX_UNIV_NON_REALTIME, MIDI_SYSEX_DEVICE_ID_ALL,
                        MIDI_SYSEX_GM_ID, MIDI_SYSEX_GM_ON };

    TEST_ASSERT(settings != NULL);
    TEST_SUCCESS(fluid_settings_setstr(settings, "synth.midi-bank-select", style));
    synth = new_fluid_synth(settings);
    TEST_ASSERT(synth != NULL);
    test_bank_select_defaults(synth, melodic_msb, drum_msb);

    TEST_SUCCESS(fluid_synth_cc(synth, 9, BANK_SELECT_MSB, melodic_msb));
    TEST_SUCCESS(fluid_synth_cc(synth, 9, BANK_SELECT_MSB, 1));
    TEST_SUCCESS(fluid_synth_cc(synth, 9, BANK_SELECT_LSB, 3));
    TEST_SUCCESS(fluid_synth_cc(synth, 9, ALL_CTRL_OFF, 0));
    TEST_SUCCESS(fluid_synth_get_cc(synth, 9, BANK_SELECT_MSB, &msb));
    TEST_SUCCESS(fluid_synth_get_cc(synth, 9, BANK_SELECT_LSB, &lsb));
    TEST_ASSERT(msb == 1 && lsb == 3);

    TEST_SUCCESS(fluid_synth_system_reset(synth));
    test_bank_select_defaults(synth, melodic_msb, drum_msb);

    TEST_SUCCESS(fluid_synth_sfload(synth, TEST_SOUNDFONT, 1));
    TEST_SUCCESS(fluid_synth_sysex(synth, gm_sysex, sizeof(gm_sysex), NULL, NULL, NULL, FALSE));
    test_bank_select_defaults(synth, 0, 0);
    TEST_SUCCESS(fluid_synth_sysex(synth, sysex, len, NULL, NULL, NULL, FALSE));
    test_bank_select_defaults(synth, melodic_msb, drum_msb);

    /* Resend CC0 and select program 8 to exercise fallback to the default drum preset. */
    TEST_SUCCESS(fluid_synth_get_cc(synth, 9, BANK_SELECT_MSB, &msb));
    TEST_SUCCESS(fluid_synth_cc(synth, 9, BANK_SELECT_MSB, msb));
    TEST_SUCCESS(fluid_synth_program_change(synth, 9, 8));
    preset = fluid_synth_get_channel_preset(synth, 9);
    TEST_ASSERT(preset != NULL);
    TEST_ASSERT(fluid_preset_get_banknum(preset) == DRUM_INST_BANK);

    delete_fluid_synth(synth);
    delete_fluid_settings(settings);
}

/* GS and XG resets restore the default, but CC121 keeps the chosen send. */
static void test_reverb_reset(fluid_synth_t *synth, const char *sysex, int len)
{
    int reverb = -1;

    TEST_SUCCESS(fluid_synth_cc(synth, 0, EFFECTS_DEPTH1, 12));
    TEST_SUCCESS(fluid_synth_sysex(synth, sysex, len, NULL, NULL, NULL, FALSE));
    TEST_SUCCESS(fluid_synth_get_cc(synth, 0, EFFECTS_DEPTH1, &reverb));
    TEST_ASSERT(reverb == 40);

    TEST_SUCCESS(fluid_synth_cc(synth, 0, EFFECTS_DEPTH1, 12));
    TEST_SUCCESS(fluid_synth_cc(synth, 0, ALL_CTRL_OFF, 0));
    TEST_SUCCESS(fluid_synth_get_cc(synth, 0, EFFECTS_DEPTH1, &reverb));
    TEST_ASSERT(reverb == 12);
}

/* Check the default reverb send on new MMA channels and after a system reset. */
static void test_mma_reverb_default(void)
{
    fluid_settings_t *settings = new_fluid_settings();
    fluid_synth_t *synth;
    int reverb = -1;

    TEST_ASSERT(settings != NULL);
    TEST_SUCCESS(fluid_settings_setstr(settings, "synth.midi-bank-select", "mma"));
    synth = new_fluid_synth(settings);
    TEST_ASSERT(synth != NULL);
    TEST_ASSERT(synth->bank_select == FLUID_BANK_STYLE_MMA);
    TEST_SUCCESS(fluid_synth_get_cc(synth, 0, EFFECTS_DEPTH1, &reverb));
    TEST_ASSERT(reverb == 40);

    TEST_SUCCESS(fluid_synth_cc(synth, 0, EFFECTS_DEPTH1, 12));
    TEST_SUCCESS(fluid_synth_system_reset(synth));
    TEST_ASSERT(synth->bank_select == FLUID_BANK_STYLE_MMA);
    TEST_SUCCESS(fluid_synth_get_cc(synth, 0, EFFECTS_DEPTH1, &reverb));
    TEST_ASSERT(reverb == 40);

    delete_fluid_synth(synth);
    delete_fluid_settings(settings);
}

/* Test controller resets and overlapping hold pedals. */
int main(void)
{
    int chan, mono;
    char gs_sysex[] = { 0x41, 0x10, 0x42, 0x12, 0x40, 0, 0x7f, 0, 0x41 };
    char xg_sysex[] = { MIDI_SYSEX_MANUF_YAMAHA, 0x10, MIDI_SYSEX_XG_ID, 0, 0, 0x7e, 0 };
    char gm2_sysex[] = { MIDI_SYSEX_UNIV_NON_REALTIME, MIDI_SYSEX_DEVICE_ID_ALL,
                         MIDI_SYSEX_GM_ID, MIDI_SYSEX_GM2_ON };
    fluid_synth_t *synth;
    fluid_settings_t *settings = new_fluid_settings();
    TEST_ASSERT(settings != NULL);
    TEST_SUCCESS(fluid_settings_setint(settings, "synth.note-cut", 2));

    synth = new_fluid_synth(settings);
    TEST_ASSERT(synth != NULL);
    TEST_SUCCESS(fluid_synth_sfload(synth, TEST_SOUNDFONT, 1));

    for (chan = 0; chan < fluid_synth_count_midi_channels(synth); chan++)
    {
        const fluid_channel_t* channel = synth->channel[chan];
        if(channel->channel_type == CHANNEL_TYPE_DRUM)
        {
            // drum channels won't spawn voices
            continue;
        }

        test_portamento_fromkey(synth, chan);
        fluid_synth_system_reset(synth);
        
        test_sustain(synth, chan);
        fluid_synth_system_reset(synth);
        
        test_sostenuto(synth, chan, 0);
        fluid_synth_system_reset(synth);
    }

    test_sostenuto_global(synth);
    test_sostenuto(synth, 0, 1);
    for(mono = 0; mono <= 1; mono++)
    {
        test_pedal_overlap(synth, mono, SUSTAIN_SWITCH);
        test_pedal_overlap(synth, mono, SOSTENUTO_SWITCH);
    }
    test_all_off_monolist(synth, 0);
    test_all_off_monolist(synth, 1);
    test_reverb_reset(synth, gs_sysex, sizeof(gs_sysex));
    test_reverb_reset(synth, xg_sysex, sizeof(xg_sysex));
    delete_fluid_synth(synth);
    delete_fluid_settings(settings);

    test_bank_select_reset("xg", xg_sysex, sizeof(xg_sysex), 0, 127);
    test_bank_select_reset("gm2", gm2_sysex, sizeof(gm2_sysex), 121, 120);
    test_mma_reverb_default();

    return EXIT_SUCCESS;
}
