
#include "test.h"
#include "fluidsynth.h"
#include "fluidsynth_priv.h"
#include "fluid_synth.h"
#include "fluid_voice.h"

#include <stdio.h>
#include <string.h>

/* File based regression test for GHSA-pxcf-p2rm-2g6g / GHSA-ggq5-53v8-xp6p
 *
 * Crafted SF2 and DLS files with out-of-range root keys and key numbers must neither cause out-of-bounds
 * reads nor produce voices with out-of-range root keys.
 */

#define TMP_SF2 "test_sfont_key_bounds.sf2"
#define TMP_DLS "test_sfont_key_bounds.dls"

enum { SampleFrames = 64, SamplePadding = 46, BlockFrames = 64, MaxVoices = 16 };

typedef struct
{
    unsigned char data[2048];
    size_t len;
} riff_buf_t;

static void put_bytes(riff_buf_t *b, const void *p, size_t n)
{
    TEST_ASSERT(b->len + n <= sizeof(b->data));
    FLUID_MEMCPY(b->data + b->len, p, n);
    b->len += n;
}

static void put_zeros(riff_buf_t *b, size_t n)
{
    TEST_ASSERT(b->len + n <= sizeof(b->data));
    FLUID_MEMSET(b->data + b->len, 0, n);
    b->len += n;
}

static void put_u16(riff_buf_t *b, unsigned int v)
{
    unsigned char x[2] = { v & 0xff, (v >> 8) & 0xff };
    put_bytes(b, x, sizeof(x));
}

static void put_u32(riff_buf_t *b, unsigned long v)
{
    unsigned char x[4] = { v & 0xff, (v >> 8) & 0xff, (v >> 16) & 0xff, (v >> 24) & 0xff };
    put_bytes(b, x, sizeof(x));
}

static void put_name(riff_buf_t *b, const char *name, size_t n)
{
    char x[20] = { 0 };
    TEST_ASSERT(n <= sizeof(x) && FLUID_STRLEN(name) < n);
    FLUID_STRCPY(x, name);
    put_bytes(b, x, n);
}

/* returns the offset of the chunk data, to be passed to end_chunk() */
static size_t begin_chunk(riff_buf_t *b, const char *id)
{
    put_bytes(b, id, 4);
    put_u32(b, 0);
    return b->len;
}

static void end_chunk(riff_buf_t *b, size_t data_ofs)
{
    size_t size = b->len - data_ofs;
    unsigned char *p = b->data + data_ofs - 4;

    p[0] = size & 0xff;
    p[1] = (size >> 8) & 0xff;
    p[2] = (size >> 16) & 0xff;
    p[3] = (size >> 24) & 0xff;
}

/* Builds a single preset / single instrument / single sample SF2. igen_id < 0 omits the extra instrument
 * generator, dmod_dest < 0 omits the DMOD chunk. */
static void build_sf2(riff_buf_t *b, unsigned char origpitch, int igen_id, short igen_amount,
                      int dmod_dest, short dmod_amount)
{
    size_t riff, list, chunk;
    int i;

    b->len = 0;
    riff = begin_chunk(b, "RIFF");
    put_bytes(b, "sfbk", 4);

    list = begin_chunk(b, "LIST");
    put_bytes(b, "INFO", 4);
    chunk = begin_chunk(b, "ifil");
    put_u16(b, 2);
    put_u16(b, 1);
    end_chunk(b, chunk);
    chunk = begin_chunk(b, "isng");
    put_name(b, "EMU8000", 8);
    end_chunk(b, chunk);
    chunk = begin_chunk(b, "INAM");
    put_name(b, "Bounds", 8);
    end_chunk(b, chunk);

    if(dmod_dest >= 0)
    {
        chunk = begin_chunk(b, "DMOD");
        put_u16(b, FLUID_MOD_NONE); /* src: no controller, i.e. a constant 1 */
        put_u16(b, dmod_dest);
        put_u16(b, (unsigned short)dmod_amount);
        put_u16(b, FLUID_MOD_NONE);
        put_u16(b, 0);
        put_zeros(b, 10);
        end_chunk(b, chunk);
    }

    end_chunk(b, list);

    list = begin_chunk(b, "LIST");
    put_bytes(b, "sdta", 4);
    chunk = begin_chunk(b, "smpl");

    for(i = 0; i < SampleFrames; i++)
    {
        put_u16(b, (i % 16 < 8) ? 10000 : (unsigned short)(-10000));
    }

    put_zeros(b, SamplePadding * 2);
    end_chunk(b, chunk);
    end_chunk(b, list);

    list = begin_chunk(b, "LIST");
    put_bytes(b, "pdta", 4);

    chunk = begin_chunk(b, "phdr");
    put_name(b, "Preset", 20);
    put_u16(b, 0); /* preset */
    put_u16(b, 0); /* bank */
    put_u16(b, 0); /* pbag index */
    put_zeros(b, 12);
    put_name(b, "EOP", 20);
    put_zeros(b, 4);
    put_u16(b, 1);
    put_zeros(b, 12);
    end_chunk(b, chunk);

    chunk = begin_chunk(b, "pbag");
    put_u16(b, 0);
    put_u16(b, 0);
    put_u16(b, 1);
    put_u16(b, 0);
    end_chunk(b, chunk);

    chunk = begin_chunk(b, "pmod");
    put_zeros(b, 10);
    end_chunk(b, chunk);

    chunk = begin_chunk(b, "pgen");
    put_u16(b, GEN_INSTRUMENT);
    put_u16(b, 0);
    put_zeros(b, 4);
    end_chunk(b, chunk);

    chunk = begin_chunk(b, "inst");
    put_name(b, "Inst", 20);
    put_u16(b, 0);
    put_name(b, "EOI", 20);
    put_u16(b, 1);
    end_chunk(b, chunk);

    chunk = begin_chunk(b, "ibag");
    put_u16(b, 0);
    put_u16(b, 0);
    put_u16(b, (igen_id >= 0) ? 2 : 1);
    put_u16(b, 0);
    end_chunk(b, chunk);

    chunk = begin_chunk(b, "imod");
    put_zeros(b, 10);
    end_chunk(b, chunk);

    chunk = begin_chunk(b, "igen");

    if(igen_id >= 0)
    {
        put_u16(b, igen_id);
        put_u16(b, (unsigned short)igen_amount);
    }

    put_u16(b, GEN_SAMPLEID);
    put_u16(b, 0);
    put_zeros(b, 4);
    end_chunk(b, chunk);

    chunk = begin_chunk(b, "shdr");
    put_name(b, "Sample", 20);
    put_u32(b, 0);
    put_u32(b, SampleFrames);
    put_u32(b, 8);
    put_u32(b, SampleFrames - 8);
    put_u32(b, 44100);
    put_bytes(b, &origpitch, 1);
    put_zeros(b, 1); /* pitchadj */
    put_u16(b, 0); /* sample link */
    put_u16(b, FLUID_SAMPLETYPE_MONO);
    put_name(b, "EOS", 20);
    put_zeros(b, 26);
    end_chunk(b, chunk);

    end_chunk(b, list);
    end_chunk(b, riff);
}

static void write_file(const char *path, const unsigned char *data, size_t len)
{
    FILE *f = fopen(path, "wb");
    TEST_ASSERT(f != NULL);
    TEST_ASSERT(fwrite(data, 1, len, f) == len);
    TEST_ASSERT(fclose(f) == 0);
}

/* Loads the file, plays key 60 on channel 0, renders a block and returns the voices started. */
static int play_note(fluid_synth_t *synth, const char *path, fluid_voice_t *voices[MaxVoices])
{
    float out[2 * BlockFrames];
    int i, n = 0;

    TEST_ASSERT(fluid_synth_sfload(synth, path, 1) != FLUID_FAILED);
    TEST_SUCCESS(fluid_synth_noteon(synth, 0, 60, 100));

    FLUID_MEMSET(voices, 0, MaxVoices * sizeof(*voices));
    fluid_synth_get_voicelist(synth, voices, MaxVoices, -1);

    while(n < MaxVoices && voices[n] != NULL)
    {
        n++;
    }

    TEST_SUCCESS(fluid_synth_write_float(synth, BlockFrames, out, 0, 2, out, 1, 2));

    for(i = 0; i < 2 * BlockFrames; i++)
    {
        TEST_ASSERT(out[i] == out[i]);
    }

    return n;
}

static void test_sf2(fluid_settings_t *settings, unsigned char origpitch, int igen_id, short igen_amount,
                     int dmod_dest, short dmod_amount, fluid_real_t expected_root_key, int expected_key)
{
    riff_buf_t b;
    fluid_voice_t *voices[MaxVoices];
    fluid_synth_t *synth = new_fluid_synth(settings);
    TEST_ASSERT(synth != NULL);

    build_sf2(&b, origpitch, igen_id, igen_amount, dmod_dest, dmod_amount);
    write_file(TMP_SF2, b.data, b.len);

    TEST_ASSERT(play_note(synth, TMP_SF2, voices) == 1);
    TEST_ASSERT(voices[0]->root_key == expected_root_key);
    TEST_ASSERT(fluid_voice_get_actual_key(voices[0]) == expected_key);

    delete_fluid_synth(synth);
    TEST_ASSERT(remove(TMP_SF2) == 0);
}

#ifdef ENABLE_NATIVE_DLS
static unsigned int read_le32(const unsigned char *p)
{
    return p[0] | (p[1] << 8) | (p[2] << 16) | ((unsigned int)p[3] << 24);
}

/* Sets the unity note of all wsmp chunks within [pos, end) to 0xFFFF, returns the number of chunks patched */
static int patch_wsmp(unsigned char *data, size_t pos, size_t end)
{
    int count = 0;

    while(pos + 8 <= end)
    {
        size_t size = read_le32(data + pos + 4);
        size_t body = pos + 8;
        TEST_ASSERT(body + size <= end);

        if(!memcmp(data + pos, "RIFF", 4) || !memcmp(data + pos, "LIST", 4))
        {
            count += patch_wsmp(data, body + 4, body + size);
        }
        else if(!memcmp(data + pos, "wsmp", 4))
        {
            TEST_ASSERT(size >= 6);
            /* unity note follows the 32 bit cbSize */
            data[body + 4] = 0xff;
            data[body + 5] = 0xff;
            count++;
        }

        pos = body + size + (size & 1);
    }

    return count;
}

static void test_dls(fluid_settings_t *settings)
{
    fluid_voice_t *voices[MaxVoices];
    fluid_synth_t *synth;
    unsigned char *data;
    long len;
    int i, n;
    FILE *f = fopen(TEST_DLS, "rb");

    TEST_ASSERT(f != NULL);
    TEST_ASSERT(fseek(f, 0, SEEK_END) == 0);
    len = ftell(f);
    TEST_ASSERT(len > 0);
    TEST_ASSERT(fseek(f, 0, SEEK_SET) == 0);
    data = FLUID_MALLOC(len);
    TEST_ASSERT(data != NULL);
    TEST_ASSERT(fread(data, 1, len, f) == (size_t)len);
    fclose(f);

    TEST_ASSERT(patch_wsmp(data, 0, len) > 0);
    write_file(TMP_DLS, data, len);
    FLUID_FREE(data);

    synth = new_fluid_synth(settings);
    TEST_ASSERT(synth != NULL);
    n = play_note(synth, TMP_DLS, voices);
    TEST_ASSERT(n > 0);

    for(i = 0; i < n; i++)
    {
        TEST_ASSERT(0 <= voices[i]->root_key && voices[i]->root_key <= 12700);
    }

    delete_fluid_synth(synth);
    TEST_ASSERT(remove(TMP_DLS) == 0);
}
#endif

int main(void)
{
    fluid_settings_t *settings = new_fluid_settings();
    TEST_ASSERT(settings != NULL);
    TEST_SUCCESS(fluid_settings_setint(settings, "synth.reverb.active", 0));
    TEST_SUCCESS(fluid_settings_setint(settings, "synth.chorus.active", 0));

    /* sanity check of the generated file */
    test_sf2(settings, 60, -1, 0, -1, 0, 6000, 60);

    /* SF2 shdr origpitch: 128-254 are illegal, 255 means unpitched */
    test_sf2(settings, 195, -1, 0, -1, 0, 6000, 60);
    test_sf2(settings, 255, -1, 0, -1, 0, 6000, 60);

    /* instrument level GEN_OVERRIDEROOTKEY and GEN_KEYNUM */
    test_sf2(settings, 60, GEN_OVERRIDEROOTKEY, 72, -1, 0, 7200, 60);
    test_sf2(settings, 60, GEN_OVERRIDEROOTKEY, 32767, -1, 0, 6000, 60);
    test_sf2(settings, 60, GEN_KEYNUM, 32767, -1, 0, 6000, 60);
    test_sf2(settings, 60, GEN_KEYNUM, -2, -1, 0, 6000, 60);

    /* GEN_KEYNUM pushed out of range by a default modulator from the DMOD chunk */
    test_sf2(settings, 60, -1, 0, GEN_KEYNUM, 2686, 6000, 127);

#ifdef ENABLE_NATIVE_DLS
    /* DLS wsmp unity_note */
    test_dls(settings);
#endif

    delete_fluid_settings(settings);
    return EXIT_SUCCESS;
}
