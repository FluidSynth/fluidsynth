#include "test.h"
#include "midi/fluid_midi.h"

#define MTHD 'M','T','h','d', 0,0,0,6, 0,0, 0,1, 0,96
#define MTRK 'M','T','r','k', 0,0,0,4, 0,0xFF,0x2F,0

/* A negative length used to rewind onto itself forever (FZ-0045). */
static const unsigned char alien_minus_4[] = { MTHD, 'A','B','C','D', 0xFF,0xFF,0xFF,0xFC };
/* -1, -1, -10: a cycle of backward skips without a single 0xFFFFFFFC. */
static const unsigned char alien_cycle[] = { MTHD, 'A','B','C','D', 0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xF6 };
static const unsigned char alien_too_long[] = { MTHD, 'A','B','C','D', 0,0,1,0, MTRK };

/* Unknown chunks before MTrk must be skipped. */
static const unsigned char alien_empty[] = { MTHD, 'A','B','C','D', 0,0,0,0, MTRK };
static const unsigned char alien_data[] = { MTHD, 'A','B','C','D', 0,0,0,2, 'x','y', MTRK };

static const unsigned char mtrk_negative[] = { MTHD, 'M','T','r','k', 0x80,0,0,0, 0,0xFF,0x2F,0 };

static void check(fluid_synth_t *synth, const unsigned char *midi, size_t len, int ntracks)
{
    fluid_player_t *player = new_fluid_player(synth);
    TEST_ASSERT(player != NULL);
    TEST_SUCCESS(fluid_player_add_mem(player, midi, len));
    TEST_SUCCESS(fluid_player_play(player));
    TEST_SUCCESS(fluid_synth_process(synth, 64, 0, NULL, 0, NULL));
    TEST_ASSERT(player->ntracks == ntracks);
    delete_fluid_player(player);
}

int main(void)
{
    fluid_settings_t *settings = new_fluid_settings();
    fluid_synth_t *synth;

    TEST_ASSERT(settings != NULL);
    TEST_SUCCESS(fluid_settings_setstr(settings, "player.timing-source", "sample"));
    synth = new_fluid_synth(settings);
    TEST_ASSERT(synth != NULL);

    check(synth, alien_minus_4, sizeof(alien_minus_4), 0);
    check(synth, alien_cycle, sizeof(alien_cycle), 0);
    check(synth, alien_too_long, sizeof(alien_too_long), 0);
    check(synth, alien_empty, sizeof(alien_empty), 1);
    check(synth, alien_data, sizeof(alien_data), 1);
    check(synth, mtrk_negative, sizeof(mtrk_negative), 0);

    delete_fluid_synth(synth);
    delete_fluid_settings(settings);
    return EXIT_SUCCESS;
}
