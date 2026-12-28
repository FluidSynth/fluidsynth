/* Regression test for GHSA-4246-788v-frpf
 *
 * The TCP command server has no ownership handoff for fluid_client_t /
 * fluid_thread_t: the client thread removes itself from the server list and
 * then frees its own client and std::thread object, while
 * delete_fluid_server() -> fluid_client_quit() joins the same thread and then
 * deletes the already freed client/thread. Tearing the server down while
 * clients are still connected therefore hits a use-after-free/double-free
 * and a socket double-close.
 *
 * Expected failure (unfixed): ASan reports heap-use-after-free / double-free
 * or the child dies from SIGABRT/SIGSEGV during delete_fluid_server().
 * Expected result (fixed): the child tears the server down cleanly. */

#include "test_server_common.h"

#define NUM_CLIENTS 3

int main(void)
{
    pid_t pid;
    int status;

    TEST_DISABLE_STDOUT_BUFFERING();

    pid = fork();
    TEST_ASSERT(pid >= 0);

    if(pid == 0)
    {
        fluid_settings_t *settings;
        fluid_synth_t *synth;
        fluid_server_t *server;
        int port = 0;
        int fds[NUM_CLIENTS];
        int i;

        settings = new_fluid_settings();

        if(settings == NULL)
        {
            _exit(2);
        }

        fluid_settings_setint(settings, "shell.port", 0);
        synth = new_fluid_synth(settings);
        server = (synth != NULL) ? new_fluid_server2(settings, synth, NULL, NULL) : NULL;

        if(server == NULL || fluid_settings_getint(settings, "shell.port", &port) == FLUID_FAILED)
        {
            _exit(3);
        }

        for(i = 0; i < NUM_CLIENTS; i++)
        {
            fds[i] = connect_local(port);

            if(fds[i] < 0)
            {
                _exit(4);
            }
        }

        /* Let the client threads enter their read loops. */
        fluid_msleep(200);

        /* Tear the server down while the clients are still connected. */
        delete_fluid_server(server);

        for(i = 0; i < NUM_CLIENTS; i++)
        {
            close(fds[i]);
        }

        delete_fluid_synth(synth);
        delete_fluid_settings(settings);
        _exit(0);
    }

    status = wait_child(pid);

    if(status < 0)
    {
        fprintf(stderr, "FAIL: lifecycle test child timed out\n");
        return EXIT_FAILURE;
    }

    if(WIFSIGNALED(status))
    {
        fprintf(stderr, "FAIL: server teardown crashed with signal %d (client/thread use-after-free or double-free)\n", WTERMSIG(status));
        return EXIT_FAILURE;
    }

    if(WEXITSTATUS(status) != 0)
    {
        fprintf(stderr, "FAIL: server teardown failed with exit code %d\n", WEXITSTATUS(status));
        return EXIT_FAILURE;
    }

    return EXIT_SUCCESS;
}
