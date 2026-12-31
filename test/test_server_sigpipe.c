/* Regression test for GHSA-hm5q-5q4x-53pw
 *
 * The TCP command server writes command replies to the client socket with an
 * unchecked write(2). A remote client that sends one command ("help") and
 * closes without draining the reply lets the default SIGPIPE disposition
 * terminate the whole fluidsynth process.
 *
 * Expected failure (unfixed): the server child dies with SIGPIPE.
 * Expected result (fixed): the server survives the aborted client. */

#include "test_server_common.h"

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
        int fd;
#if defined(MSG_NOSIGNAL) || defined(SO_NOSIGPIPE)
        struct sigaction sigpipe_before;
        struct sigaction sigpipe_after;

        if(sigaction(SIGPIPE, NULL, &sigpipe_before) != 0)
        {
            _exit(2);
        }
#endif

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

#if defined(MSG_NOSIGNAL) || defined(SO_NOSIGPIPE)
        /* SIGPIPE is suppressed per socket; the server must not change the
         * process-wide disposition. */
        if(sigaction(SIGPIPE, NULL, &sigpipe_after) == 0
           && sigpipe_after.sa_handler != sigpipe_before.sa_handler)
        {
            fprintf(stderr, "FAIL: server creation changed the process-wide SIGPIPE disposition\n");
            _exit(6);
        }
#endif

        fd = connect_local(port);

        if(fd < 0)
        {
            _exit(4);
        }

        if(send(fd, "help\n", 5, 0) != 5)
        {
            _exit(5);
        }

        /* Close without draining the reply: the server's next socket write
         * raises SIGPIPE with the default disposition. */
        close(fd);
        fluid_msleep(800);

        delete_fluid_server(server);
        delete_fluid_synth(synth);
        delete_fluid_settings(settings);
        _exit(0);
    }

    status = wait_child(pid);

    if(status >= 0 && WIFSIGNALED(status) && WTERMSIG(status) == SIGPIPE)
    {
        fprintf(stderr, "FAIL(#108): command server process was killed by SIGPIPE after a client sent 'help' and closed without draining the reply\n");
        return EXIT_FAILURE;
    }

    FLUID_LOG(FLUID_ERR, "Status: %i; WIFEXITED(status): %i; WEXITSTATUS(status): %i", status, WIFEXITED(status), WEXITSTATUS(status));
    TEST_ASSERT(status >= 0 && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    return EXIT_SUCCESS;
}
