#include <errno.h>
#include <fcntl.h>
#include <ps5/kernel.h>
#include <ps5/klog.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "fg_state.h"

#define PS_GAME_STATE_PID_PATH "/data/ps_game_state_lib.pid"
#define LEGACY_FG_STATE_PID_PATH "/data/fg_standalone.pid"

int fg_state_server_run(uint16_t port);

static void elevate_credentials(void)
{
    uint8_t caps[16];
    memset(caps, 0xff, sizeof(caps));
    kernel_set_ucred_authid(getpid(), 0x3800000000010003l);
    kernel_set_ucred_caps(getpid(), caps);
}

static void remove_pidfile(void)
{
    unlink(PS_GAME_STATE_PID_PATH);
}

static void on_signal(int sig)
{
    (void)sig;
    remove_pidfile();
    _exit(0);
}

static void stop_pid_from_file(const char *path)
{
    int fd;
    char buf[24];
    pid_t oldpid = 0;

    fd = open(path, O_RDONLY);
    if (fd >= 0) {
        memset(buf, 0, sizeof(buf));
        if (read(fd, buf, sizeof(buf) - 1) > 0)
            oldpid = (pid_t)atoi(buf);
        close(fd);
    }
    if (oldpid > 0 && oldpid != getpid() && kill(oldpid, 0) == 0) {
        klog_printf("ps_game_state_lib: killing previous pid=%d from %s", oldpid, path);
        kill(oldpid, SIGKILL);
        for (int i = 0; i < 20; i++) {
            if (kill(oldpid, 0) != 0)
                break;
            usleep(100000);
        }
    }
    unlink(path);
}

static void stop_previous(void)
{
    stop_pid_from_file(PS_GAME_STATE_PID_PATH);
    stop_pid_from_file(LEGACY_FG_STATE_PID_PATH);
}

static void write_pidfile(void)
{
    int fd = open(PS_GAME_STATE_PID_PATH, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    char buf[24];
    int n;
    if (fd < 0)
        return;
    n = snprintf(buf, sizeof(buf), "%d", getpid());
    if (n > 0)
        (void)write(fd, buf, (size_t)n);
    close(fd);
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);
    signal(SIGHUP, SIG_IGN);
    signal(SIGTERM, on_signal);
    signal(SIGINT, on_signal);

    elevate_credentials();
    stop_previous();

    if (daemon(0, 0) != 0) {
        klog_printf("ps_game_state_lib: daemon failed errno=%d", errno);
        return 1;
    }

    elevate_credentials();
    write_pidfile();
    klog_printf("ps_game_state_lib.elf daemon pid=%d fw=0x%08x port=%u",
                getpid(), kernel_get_fw_version(), FG_STATE_DEFAULT_PORT);
    return fg_state_server_run(FG_STATE_DEFAULT_PORT);
}
