#include "test.h"
#include "fluidsynth.h"
#include "fluid_midi.h"

/* A GM reset followed by an SC-88 System Mode Set enables GS bank selection. */
int main(void)
{
    const char gm_on[] = {0x7e, 0x7f, 0x09, 0x01};
    const char mode_set[][9] = {
        {0x41, 0x10, 0x42, 0x12, 0x00, 0x00, 0x7f, 0x00, 0x01},
        {0x41, 0x10, 0x42, 0x12, 0x00, 0x00, 0x7f, 0x01, 0x00}
    };
    fluid_settings_t *settings = new_fluid_settings();
    fluid_synth_t *synth = new_fluid_synth(settings);
    int mode, bank, sfont, program, volume, handled;

    TEST_ASSERT(synth != NULL);
    for(mode = 0; mode < 2; ++mode)
    {
        TEST_SUCCESS(fluid_synth_sysex(synth, gm_on, sizeof(gm_on), NULL, NULL, NULL, FALSE));
        TEST_SUCCESS(fluid_synth_cc(synth, 0, VOLUME_MSB, 42));

        TEST_SUCCESS(fluid_synth_sysex(synth, mode_set[mode], sizeof(mode_set[mode]), NULL, NULL, &handled, TRUE));
        TEST_ASSERT(handled);
        TEST_SUCCESS(fluid_synth_get_cc(synth, 0, VOLUME_MSB, &volume));
        TEST_ASSERT(volume == 42);
        TEST_SUCCESS(fluid_synth_cc(synth, 0, BANK_SELECT_MSB, 8));
        TEST_SUCCESS(fluid_synth_get_program(synth, 0, &sfont, &bank, &program));
        TEST_ASSERT(bank == 0);

        TEST_SUCCESS(fluid_synth_sysex(synth, mode_set[mode], sizeof(mode_set[mode]), NULL, NULL, &handled, FALSE));
        TEST_ASSERT(handled);
        TEST_SUCCESS(fluid_synth_get_cc(synth, 0, VOLUME_MSB, &volume));
        TEST_ASSERT(volume == 100);
        TEST_SUCCESS(fluid_synth_cc(synth, 0, BANK_SELECT_MSB, 8));
        TEST_SUCCESS(fluid_synth_get_program(synth, 0, &sfont, &bank, &program));
        TEST_ASSERT(bank == 8);
    }

    delete_fluid_synth(synth);
    delete_fluid_settings(settings);
    return EXIT_SUCCESS;
}
