#include "test.h"
#include "utils/fluid_list.h"

/* Regression test for fluid_list_reverse(), used by the SoundFont loader
 * to build preset/instrument lists in linear time (prepend + reverse)
 * instead of quadratic fluid_list_append() tail scans. */
int main(void)
{
    fluid_list_t *list = NULL;
    fluid_list_t *p;
    int i;

    TEST_DISABLE_STDOUT_BUFFERING();

    /* empty and single-element lists */
    TEST_ASSERT(fluid_list_reverse(NULL) == NULL);
    list = fluid_list_prepend(NULL, (void *)(long)42);
    list = fluid_list_reverse(list);
    TEST_ASSERT(list != NULL && (long)fluid_list_get(list) == 42);
    TEST_ASSERT(fluid_list_next(list) == NULL);
    delete_fluid_list(list);

    /* prepend 0..999, reverse must restore insertion order */
    list = NULL;
    for(i = 0; i < 1000; i++)
    {
        list = fluid_list_prepend(list, (void *)(long)i);
    }
    list = fluid_list_reverse(list);
    i = 0;
    for(p = list; p != NULL; p = fluid_list_next(p), i++)
    {
        TEST_ASSERT((long)fluid_list_get(p) == i);
    }
    TEST_ASSERT(i == 1000);
    delete_fluid_list(list);

    return EXIT_SUCCESS;
}
