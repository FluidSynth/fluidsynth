
#include "test.h"
#include "fluidsynth.h"
#include "sfloader/fluid_sfont.h"
#include "utils/fluid_sys.h"


// this tests ensures that samples with invalid SfSampleType flag combinations are rejected
static void test_sample_flags(fluid_sample_t *sample)
{
    // 4 bytes == 2 sample words, so end = 1 is the last valid word for SF2 samples
    const unsigned int buf_size = 4;

    sample->start = 0;
    sample->end = 1;

    /// valid flags
    {
        sample->sampletype = FLUID_SAMPLETYPE_OGG_VORBIS;
        TEST_SUCCESS(fluid_sample_validate(sample, buf_size));

        sample->sampletype = FLUID_SAMPLETYPE_LINKED;
        TEST_SUCCESS(fluid_sample_validate(sample, buf_size));

        sample->sampletype = FLUID_SAMPLETYPE_MONO;
        TEST_SUCCESS(fluid_sample_validate(sample, buf_size));

        sample->sampletype = FLUID_SAMPLETYPE_RIGHT;
        TEST_SUCCESS(fluid_sample_validate(sample, buf_size));

        sample->sampletype = FLUID_SAMPLETYPE_LEFT;
        TEST_SUCCESS(fluid_sample_validate(sample, buf_size));
    }

    /// valid, but unsupported linked sample flags
    {
        sample->sampletype = FLUID_SAMPLETYPE_LINKED;
        TEST_SUCCESS(fluid_sample_validate(sample, buf_size));

        sample->sampletype = FLUID_SAMPLETYPE_LINKED | FLUID_SAMPLETYPE_OGG_VORBIS;
        TEST_SUCCESS(fluid_sample_validate(sample, buf_size));

        sample->sampletype = FLUID_SAMPLETYPE_LINKED | FLUID_SAMPLETYPE_MONO;
        TEST_SUCCESS(fluid_sample_validate(sample, buf_size));

        sample->sampletype = FLUID_SAMPLETYPE_LINKED | FLUID_SAMPLETYPE_RIGHT;
        TEST_SUCCESS(fluid_sample_validate(sample, buf_size));

        sample->sampletype = FLUID_SAMPLETYPE_LINKED | FLUID_SAMPLETYPE_LEFT;
        TEST_SUCCESS(fluid_sample_validate(sample, buf_size));
    }

    /// valid, but rejected ROM sample flags
    {
        sample->sampletype = FLUID_SAMPLETYPE_ROM;
        TEST_ASSERT(fluid_sample_validate(sample, buf_size) == FLUID_FAILED);

        sample->sampletype = FLUID_SAMPLETYPE_ROM | FLUID_SAMPLETYPE_OGG_VORBIS;
        TEST_ASSERT(fluid_sample_validate(sample, buf_size) == FLUID_FAILED);

        sample->sampletype = FLUID_SAMPLETYPE_ROM | FLUID_SAMPLETYPE_LINKED;
        TEST_ASSERT(fluid_sample_validate(sample, buf_size) == FLUID_FAILED);

        sample->sampletype = FLUID_SAMPLETYPE_ROM | FLUID_SAMPLETYPE_MONO;
        TEST_ASSERT(fluid_sample_validate(sample, buf_size) == FLUID_FAILED);

        sample->sampletype = FLUID_SAMPLETYPE_ROM | FLUID_SAMPLETYPE_RIGHT;
        TEST_ASSERT(fluid_sample_validate(sample, buf_size) == FLUID_FAILED);

        sample->sampletype = FLUID_SAMPLETYPE_ROM | FLUID_SAMPLETYPE_LEFT;
        TEST_ASSERT(fluid_sample_validate(sample, buf_size) == FLUID_FAILED);
    }

    /// invalid flag combinations
    {
        // no flags set? technically illegal, but handle it as mono
        sample->sampletype = 0;
        TEST_SUCCESS(fluid_sample_validate(sample, buf_size));

        sample->sampletype = FLUID_SAMPLETYPE_MONO | FLUID_SAMPLETYPE_RIGHT;
        TEST_SUCCESS(fluid_sample_validate(sample, buf_size));

        sample->sampletype |= FLUID_SAMPLETYPE_LEFT;
        TEST_SUCCESS(fluid_sample_validate(sample, buf_size));

        sample->sampletype |= FLUID_SAMPLETYPE_LINKED;
        TEST_SUCCESS(fluid_sample_validate(sample, buf_size));
    }

    // unknown flags must be rejected (this seems to be implicitly required by SF3)
    {
        sample->sampletype = 0x20;
        TEST_ASSERT(fluid_sample_validate(sample, buf_size) == FLUID_FAILED);

        sample->sampletype |= 0x40;
        TEST_ASSERT(fluid_sample_validate(sample, buf_size) == FLUID_FAILED);

        sample->sampletype = 0x80;
        TEST_ASSERT(fluid_sample_validate(sample, buf_size) == FLUID_FAILED);

        sample->sampletype <<= 1;
        TEST_ASSERT(fluid_sample_validate(sample, buf_size) == FLUID_FAILED);
    }
}

// sample->end is inclusive, so it must index a word (SF2) or byte (SF3) inside the sample buffer
static void test_sample_end_bounds(fluid_sample_t *sample)
{
    const unsigned int num_samples = 52;
    const unsigned int buf_size = num_samples * sizeof(short);

    /// SF2: indices are sample words
    {
        sample->sampletype = FLUID_SAMPLETYPE_MONO;
        sample->start = 0;

        sample->end = num_samples - 1;
        TEST_SUCCESS(fluid_sample_validate(sample, buf_size));

        // sanitizing the loop of a valid sample must keep it within the buffer
        sample->loopstart = 0;
        sample->loopend = 1919182963;
        fluid_sample_sanitize_loop(sample, buf_size);
        TEST_ASSERT(sample->loopstart == 0);
        TEST_ASSERT(sample->loopend == num_samples);

        // one word past the buffer (GHSA: shdr.end == num_samples + 1)
        sample->end = num_samples;
        TEST_ASSERT(fluid_sample_validate(sample, buf_size) == FLUID_FAILED);

        sample->end = num_samples + 1;
        TEST_ASSERT(fluid_sample_validate(sample, buf_size) == FLUID_FAILED);

        sample->start = num_samples - 1;
        sample->end = num_samples - 1;
        TEST_ASSERT(fluid_sample_validate(sample, buf_size) == FLUID_FAILED);
    }

    /// SF3: indices are bytes of the compressed data
    {
        // Intentionally do not set FLUID_SAMPLETYPE_MONO here. fluid_sample_validate() should fix it for us.
        sample->sampletype = FLUID_SAMPLETYPE_OGG_VORBIS;
        sample->start = 0;

        sample->end = buf_size - 1;
        TEST_SUCCESS(fluid_sample_validate(sample, buf_size));
        TEST_ASSERT((sample->sampletype & (FLUID_SAMPLETYPE_MONO | FLUID_SAMPLETYPE_OGG_VORBIS)) != 0);

        sample->end = buf_size;
        TEST_ASSERT(fluid_sample_validate(sample, buf_size) == FLUID_FAILED);
    }
}

int main(void)
{
    fluid_sample_t* sample = new_fluid_sample();

    test_sample_flags(sample);
    test_sample_end_bounds(sample);

    delete_fluid_sample(sample);

    return EXIT_SUCCESS;
}
