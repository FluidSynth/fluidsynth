#pragma once

/* Shared helpers for the TCP command-server regression tests
 * (findings #67, #108, #110, #111).
 *
 * Every test runs the potentially crashing scenario in a forked child so
 * that a sanitizer abort / signal in the child can be observed and reported
 * by the parent instead of killing the test binary itself. */

#include "test.h"
#include "fluidsynth.h"
#include "fluid_sys.h"

#include <errno.h>
#include <signal.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>

static int connect_local(int port)
{
    int fd;
    struct sockaddr_in addr;

    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    fd = socket(AF_INET, SOCK_STREAM, 0);

    if(fd < 0)
    {
        fprintf(stderr, "error socket(): %s\n", strerror(errno));
        return -1;
    }

    if(connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0)
    {
        fprintf(stderr, "error connect(): %s\n", strerror(errno));
        close(fd);
        return -1;
    }

    return fd;
}

/* Wait up to 8 s for the child. Returns the raw wait status, or -1 on
 * timeout (the child is then killed to avoid leaking it). */
static int wait_child(pid_t pid)
{
    int status = 0;
    int i;

    for(i = 0; i < 80; i++)
    {
        pid_t r = waitpid(pid, &status, WNOHANG);

        if(r == pid)
        {
            return status;
        }

        if(r < 0)
        {
            return -1;
        }

        fluid_msleep(100);
    }

    kill(pid, SIGKILL);
    waitpid(pid, &status, 0);
    return -1;
}
