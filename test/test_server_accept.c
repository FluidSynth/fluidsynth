/* Regression test for GHSA-2wc5-h2vp-54wh
 *
 * fluid_server_socket_run() treated every accept() failure as fatal
 * ("server_socket->cont = 0; return"), so a transient resource error such as
 * EMFILE/ENFILE permanently killed the TCP command listener. Any peer could
 * trigger this by driving the process to its file-descriptor limit and then
 * connecting. accept() failures caused by resource exhaustion must be
 * non-fatal: the listener has to keep accepting once resources are free.
 *
 * Expected failure (unfixed): after the accept() EMFILE the server thread
 * exits, the second connection is never served and the client read times out.
 * Expected result (fixed): the second connection is accepted and "help"
 * returns a reply. */

#include "test_server_common.h"
#include <fcntl.h>
#include <poll.h>
#include <sys/resource.h>

struct sync_msg
{
    char tag;
    int port;
};

static ssize_t read_tag(int fd, char want)
{
    char c;

    for(;;)
    {
        ssize_t n = read(fd, &c, 1);

        if(n == 1)
        {
            if(c == want)
            {
                return 1;
            }

            continue;
        }

        return -1;
    }
}

int main(void)
{
    int sync_pipe[2];   /* child -> parent */
    int cmd_pipe[2];    /* parent -> child */
    pid_t pid;
    int status;
    struct sync_msg msg;
    ssize_t n;
    int fd;
    char buf[512];
    int got_reply = 0;
    struct pollfd pfd;

    TEST_DISABLE_STDOUT_BUFFERING();
    signal(SIGPIPE, SIG_IGN);

    TEST_ASSERT(pipe(sync_pipe) == 0);
    TEST_ASSERT(pipe(cmd_pipe) == 0);

    pid = fork();
    TEST_ASSERT(pid >= 0);

    if(pid == 0)
    {
        fluid_settings_t *settings;
        fluid_synth_t *synth;
        fluid_server_t *server;
        struct rlimit rl;
        int port = 0;
        int exhaust[512];
        int nfds = 0;
        int i;
        char c;

        close(sync_pipe[0]);
        close(cmd_pipe[1]);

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

        msg.tag = 'R';
        msg.port = port;
        TEST_ASSERT(write(sync_pipe[1], &msg, sizeof(msg)) == (ssize_t)sizeof(msg));

        /* Force accept() to fail with EMFILE by exhausting the descriptor
         * table (the listening socket and the sync pipe stay open). */
        rl.rlim_cur = 256;
        rl.rlim_max = 256;
        setrlimit(RLIMIT_NOFILE, &rl);

        for(i = 0; i < 512; i++)
        {
            int e = open("/dev/null", O_RDONLY);

            if(e < 0)
            {
                break;
            }

            exhaust[nfds++] = e;
        }

        TEST_ASSERT(write(sync_pipe[1], "X", 1) == 1);

        /* Wait until the controller has queued a connection that makes the
         * server's accept() hit EMFILE, then release the descriptors. */
        TEST_ASSERT(read_tag(cmd_pipe[0], 'G') == 1);

        for(i = 0; i < nfds; i++)
        {
            close(exhaust[i]);
        }

        TEST_ASSERT(write(sync_pipe[1], "Y", 1) == 1);

        TEST_ASSERT(read_tag(cmd_pipe[0], 'Q') == 1);

        delete_fluid_server(server);
        delete_fluid_synth(synth);
        delete_fluid_settings(settings);
        _exit(0);
    }

    close(sync_pipe[1]);
    close(cmd_pipe[0]);

    n = read(sync_pipe[0], &msg, sizeof(msg));
    TEST_ASSERT(n == (ssize_t)sizeof(msg) && msg.tag == 'R');

    TEST_ASSERT(read_tag(sync_pipe[0], 'X') == 1);

    /* Queue one connection while the child has no descriptors left, so its
     * accept() fails with EMFILE. */
    fd = connect_local(msg.port);
    TEST_ASSERT(fd >= 0);
    fluid_msleep(200);
    close(fd);

    TEST_ASSERT(write(cmd_pipe[1], "G", 1) == 1);
    TEST_ASSERT(read_tag(sync_pipe[0], 'Y') == 1);

    /* Give the server thread a moment to get back into accept(). */
    fluid_msleep(200);

    /* The listener must still work. */
    fd = connect_local(msg.port);

    if(fd >= 0)
    {
        TEST_ASSERT(send(fd, "help\n", 5, 0) == 5);

        pfd.fd = fd;
        pfd.events = POLLIN;

        if(poll(&pfd, 1, 3000) > 0)
        {
            n = recv(fd, buf, sizeof(buf), 0);

            if(n > 0)
            {
                got_reply = 1;
            }
        }

        close(fd);
    }

    TEST_ASSERT(write(cmd_pipe[1], "Q", 1) == 1);
    status = wait_child(pid);

    if(!got_reply)
    {
        fprintf(stderr, "FAIL: TCP command listener was lost after an accept() EMFILE; second client got no reply\n");
        return EXIT_FAILURE;
    }

    TEST_ASSERT(status >= 0 && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    return EXIT_SUCCESS;
}
