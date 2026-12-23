#include "test.h"
#include "fluidsynth.h"

#include <string.h>

/* Regression test: preset bank numbers are unsigned 16-bit values read
 * from the SoundFont file. Sorting presets used to compute
 * (int)bank << 16, which overflows signed int for bank >= 32768
 * (undefined behaviour, caught by UBSan). Build a minimal SoundFont
 * with two zoneless presets, bank 40000 first and bank 0 second, and
 * check that it loads and that the presets come out sorted by bank. */

static void write_u32le(FILE *fp, unsigned int value)
{
    unsigned char bytes[4];
    bytes[0] = (unsigned char)(value & 0xFF);
    bytes[1] = (unsigned char)((value >> 8) & 0xFF);
    bytes[2] = (unsigned char)((value >> 16) & 0xFF);
    bytes[3] = (unsigned char)((value >> 24) & 0xFF);
    TEST_ASSERT(fwrite(bytes, 1, 4, fp) == 4);
}

static void write_u16le(FILE *fp, unsigned int value)
{
    unsigned char bytes[2];
    bytes[0] = (unsigned char)(value & 0xFF);
    bytes[1] = (unsigned char)((value >> 8) & 0xFF);
    TEST_ASSERT(fwrite(bytes, 1, 2, fp) == 2);
}

static void write_tag(FILE *fp, const char *tag)
{
    TEST_ASSERT(fwrite(tag, 1, 4, fp) == 4);
}

static void write_zeros(FILE *fp, size_t count)
{
    static const unsigned char zeros[64] = { 0 };
    TEST_ASSERT(count <= sizeof(zeros));
    TEST_ASSERT(fwrite(zeros, 1, count, fp) == count);
}

/* one phdr record: name[20], preset, bank, bag index, 12 bytes ignored */
static void write_phdr(FILE *fp, const char *name, unsigned int bank)
{
    char padded_name[20] = { 0 };
    size_t name_len = strlen(name);
    TEST_ASSERT(name_len < sizeof(padded_name));
    memcpy(padded_name, name, name_len);
    TEST_ASSERT(fwrite(padded_name, 1, sizeof(padded_name), fp) == sizeof(padded_name));
    write_u16le(fp, 0); /* preset number */
    write_u16le(fp, bank);
    write_u16le(fp, 0); /* preset bag index */
    write_zeros(fp, 12);
}

static void write_terminal_chunk(FILE *fp, const char *tag, unsigned int size)
{
    write_tag(fp, tag);
    write_u32le(fp, size);
    write_zeros(fp, size);
}

static void write_soundfont(const char *filename)
{
    /* pdta sub-chunks: phdr (3 records) plus terminal-only chunks */
    const unsigned int phdr_size = 38 * 3;
    const unsigned int pdta_size = 4
        + (8 + phdr_size) /* phdr */
        + (8 + 4)         /* pbag */
        + (8 + 10)        /* pmod */
        + (8 + 4)         /* pgen */
        + (8 + 22)        /* ihdr */
        + (8 + 4)         /* ibag */
        + (8 + 10)        /* imod */
        + (8 + 4)         /* igen */
        + (8 + 46);       /* shdr */
    const unsigned int info_size = 4 + (8 + 4); /* INFO + ifil */
    /* sdta + one dummy sample word; the loader rejects an empty smpl chunk */
    const unsigned int smpl_size = 2;
    const unsigned int sdta_size = 4 + (8 + smpl_size);
    const unsigned int riff_size = 4
        + (8 + info_size)
        + (8 + sdta_size)
        + (8 + pdta_size);
    FILE *fp = fopen(filename, "wb");
    TEST_ASSERT(fp != NULL);

    write_tag(fp, "RIFF");
    write_u32le(fp, riff_size);
    write_tag(fp, "sfbk");

    write_tag(fp, "LIST");
    write_u32le(fp, info_size);
    write_tag(fp, "INFO");
    write_tag(fp, "ifil");
    write_u32le(fp, 4);
    write_u16le(fp, 2); /* version major */
    write_u16le(fp, 1); /* version minor */

    write_tag(fp, "LIST");
    write_u32le(fp, sdta_size);
    write_tag(fp, "sdta");
    write_tag(fp, "smpl");
    write_u32le(fp, smpl_size);
    write_zeros(fp, smpl_size);

    write_tag(fp, "LIST");
    write_u32le(fp, pdta_size);
    write_tag(fp, "pdta");

    write_tag(fp, "phdr");
    write_u32le(fp, phdr_size);
    write_phdr(fp, "HighBank", 40000);
    write_phdr(fp, "LowBank", 0);
    write_phdr(fp, "EOP", 0); /* terminal record */

    write_terminal_chunk(fp, "pbag", 4);
    write_terminal_chunk(fp, "pmod", 10);
    write_terminal_chunk(fp, "pgen", 4);
    write_terminal_chunk(fp, "inst", 22);
    write_terminal_chunk(fp, "ibag", 4);
    write_terminal_chunk(fp, "imod", 10);
    write_terminal_chunk(fp, "igen", 4);
    write_terminal_chunk(fp, "shdr", 46);

    TEST_ASSERT(fclose(fp) == 0);
}

int main(void)
{
    const char *filename = "test_preset_bank_sort.sf2";
    fluid_settings_t *settings;
    fluid_synth_t *synth;
    fluid_sfont_t *sfont;
    fluid_preset_t *preset;
    int id;

    TEST_DISABLE_STDOUT_BUFFERING();
    write_soundfont(filename);

    settings = new_fluid_settings();
    TEST_ASSERT(settings != NULL);
    synth = new_fluid_synth(settings);
    TEST_ASSERT(synth != NULL);

    TEST_SUCCESS(id = fluid_synth_sfload(synth, filename, 1));
    sfont = fluid_synth_get_sfont_by_id(synth, id);
    TEST_ASSERT(sfont != NULL);

    /* presets must be sorted by bank, regardless of file order */
    fluid_sfont_iteration_start(sfont);
    preset = fluid_sfont_iteration_next(sfont);
    TEST_ASSERT(preset != NULL);
    TEST_ASSERT(fluid_preset_get_banknum(preset) == 0);
    preset = fluid_sfont_iteration_next(sfont);
    TEST_ASSERT(preset != NULL);
    TEST_ASSERT(fluid_preset_get_banknum(preset) == 40000);
    TEST_ASSERT(fluid_sfont_iteration_next(sfont) == NULL);

    delete_fluid_synth(synth);
    delete_fluid_settings(settings);
    TEST_ASSERT(remove(filename) == 0);
    return EXIT_SUCCESS;
}
