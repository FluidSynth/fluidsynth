#include "test.h"
#include "midi/fluid_midi.h"
#include <limits.h>
#include <string.h>

/*
 * Regression test for GHSA-gj7c-p352-c84p:
 * Event delta-times were accumulated in the signed int fluid_midi_file::dtime
 * without an overflow check. A small MIDI file with repeated maximum-size
 * VLQs on ignored zero-length meta events could overflow that field, leaving
 * the player active for an extreme duration.
 */

#define MAX_VLQ_DELTA 0x0FFFFFFF

/* Zero-length Marker meta event: recognized and ignored by the parser. */
static const unsigned char marker_event[] = { 0xFF, 0x06, 0x00 };
/* Note On event (channel 0, key 60, velocity 64). */
static const unsigned char note_on_event[] = { 0x90, 0x3C, 0x40 };
static const unsigned char eot_event[] = { 0x00, 0xFF, 0x2F, 0x00 };
static const unsigned char header[] = { 'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 0, 0, 1, 0, 96 };

static size_t put_varlen(unsigned char *p, unsigned int value)
{
    p[0] = (unsigned char)(0x80 | ((value >> 21) & 0x7F));
    p[1] = (unsigned char)(0x80 | ((value >> 14) & 0x7F));
    p[2] = (unsigned char)(0x80 | ((value >> 7) & 0x7F));
    p[3] = (unsigned char)(value & 0x7F);
    return 4;
}

static size_t build_midi(unsigned char *buf, const unsigned int *deltas, int ndeltas,
                         const unsigned char *event, size_t event_len)
{
    size_t pos = 0;
    size_t data_start;
    size_t data_len;
    int i;

    memcpy(buf, header, sizeof(header));
    pos = sizeof(header);
    memcpy(buf + pos, "MTrk", 4);
    pos += 4;
    data_start = pos + 4; /* track length placeholder */
    pos = data_start;

    for(i = 0; i < ndeltas; i++)
    {
        pos += put_varlen(buf + pos, deltas[i]);
        memcpy(buf + pos, event, event_len);
        pos += event_len;
    }

    memcpy(buf + pos, eot_event, sizeof(eot_event));
    pos += sizeof(eot_event);
    data_len = pos - data_start;

    buf[data_start - 4] = (unsigned char)(data_len >> 24);
    buf[data_start - 3] = (unsigned char)(data_len >> 16);
    buf[data_start - 2] = (unsigned char)(data_len >> 8);
    buf[data_start - 1] = (unsigned char)data_len;

    return pos;
}

static fluid_player_t *play_midi(fluid_synth_t *synth, const unsigned char *midi, size_t len)
{
    fluid_player_t *player = new_fluid_player(synth);
    TEST_ASSERT(player != NULL);
    TEST_SUCCESS(fluid_player_add_mem(player, midi, len));
    TEST_SUCCESS(fluid_player_play(player));
    TEST_SUCCESS(fluid_synth_process(synth, 64, 0, NULL, 0, NULL));
    return player;
}

int main(void)
{
    fluid_settings_t *settings;
    fluid_synth_t *synth;
    fluid_player_t *player;
    unsigned char midi[256];
    unsigned int deltas[9];
    size_t len;
    int i;

    TEST_DISABLE_STDOUT_BUFFERING();

    settings = new_fluid_settings();
    TEST_ASSERT(settings != NULL);
    TEST_SUCCESS(fluid_settings_setstr(settings, "player.timing-source", "sample"));
    synth = new_fluid_synth(settings);
    TEST_ASSERT(synth != NULL);

    /* Repeated maximum delta-times on ignored meta events overflowed dtime. */
    for(i = 0; i < 9; i++)
    {
        deltas[i] = MAX_VLQ_DELTA;
    }
    len = build_midi(midi, deltas, 9, marker_event, sizeof(marker_event));
    player = play_midi(synth, midi, len);
    TEST_ASSERT(player->ntracks == 0);
    delete_fluid_player(player);

    /* The same overflow via emitted events must also be rejected. */
    len = build_midi(midi, deltas, 9, note_on_event, sizeof(note_on_event));
    player = play_midi(synth, midi, len);
    TEST_ASSERT(player->ntracks == 0);
    delete_fluid_player(player);

    /* A track reaching exactly INT_MAX ticks is still accepted. */
    for(i = 0; i < 8; i++)
    {
        deltas[i] = MAX_VLQ_DELTA;
    }
    deltas[8] = 7; /* 8 * 0x0FFFFFFF + 7 == INT_MAX */
    len = build_midi(midi, deltas, 9, marker_event, sizeof(marker_event));
    player = play_midi(synth, midi, len);
    TEST_ASSERT(player->ntracks == 1);
    TEST_ASSERT(fluid_player_get_total_ticks(player) == INT_MAX);
    delete_fluid_player(player);

    /* A VLQ with a non-terminating fourth byte is invalid. */
    {
        static const unsigned char bad_vlq[] = {
            'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 0, 0, 1, 0, 96,
            'M', 'T', 'r', 'k', 0, 0, 0, 8,
            0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0xFF, 0x2F, 0x00
        };

        player = play_midi(synth, bad_vlq, sizeof(bad_vlq));
        TEST_ASSERT(player->ntracks == 0);
        delete_fluid_player(player);
    }

    delete_fluid_synth(synth);
    delete_fluid_settings(settings);
    return EXIT_SUCCESS;
}
