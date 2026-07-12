#include "fg_state.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include <ps5/klog.h>

#ifndef SO_NOSIGPIPE
#define SO_NOSIGPIPE 0x1022
#endif

static int send_all(int fd, const void *buf, size_t len)
{
    const unsigned char *p = (const unsigned char *)buf;
    while (len > 0) {
        ssize_t n = send(fd, p, len, 0);
        if (n <= 0)
            return -1;
        p += n;
        len -= (size_t)n;
    }
    return 0;
}

static int recv_all(int fd, void *buf, size_t len)
{
    unsigned char *p = (unsigned char *)buf;
    while (len > 0) {
        ssize_t n = recv(fd, p, len, 0);
        if (n <= 0)
            return -1;
        p += n;
        len -= (size_t)n;
    }
    return 0;
}

static void ignore_sigpipe_sock(int fd)
{
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
}

static void handle_client(int fd)
{
    struct fg_state_packet req;
    uint32_t status;

    ignore_sigpipe_sock(fd);
    if (recv_all(fd, &req, sizeof(req)) != 0)
        return;
    if (req.magic != FG_STATE_MAGIC || req.cmd != FG_STATE_CMD_QUERY) {
        status = FG_STATE_STATUS_ERROR;
        (void)send_all(fd, &status, sizeof(status));
        return;
    }
    if (req.datalen) {
        char discard[64];
        uint32_t left = req.datalen;
        while (left > 0) {
            size_t chunk = left > sizeof(discard) ? sizeof(discard) : left;
            if (recv_all(fd, discard, chunk) != 0)
                return;
            left -= (uint32_t)chunk;
        }
    }

    struct fg_state_response resp;
    (void)fg_state_query(&resp);
    status = FG_STATE_STATUS_OK;
    if (send_all(fd, &status, sizeof(status)) != 0
        || send_all(fd, &resp, FG_STATE_RESPONSE_SIZE) != 0) {
        klog_printf("ps_game_state_lib: send failed errno=%d", errno);
    }
}

int fg_state_server_run(uint16_t port)
{
    int one = 1;
    int listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd < 0) {
        klog_printf("ps_game_state_lib: socket failed errno=%d", errno);
        return -1;
    }

    setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    ignore_sigpipe_sock(listen_fd);

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);

    if (bind(listen_fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        klog_printf("ps_game_state_lib: bind port %u failed errno=%d", port, errno);
        close(listen_fd);
        return -1;
    }
    if (listen(listen_fd, 8) != 0) {
        klog_printf("ps_game_state_lib: listen failed errno=%d", errno);
        close(listen_fd);
        return -1;
    }

    klog_printf("ps_game_state_lib: listening port=%u response=%u", port,
                FG_STATE_RESPONSE_SIZE);
    for (;;) {
        struct sockaddr_in peer;
        socklen_t peer_len = sizeof(peer);
        int fd = accept(listen_fd, (struct sockaddr *)&peer, &peer_len);
        if (fd < 0) {
            if (errno == EINTR)
                continue;
            klog_printf("ps_game_state_lib: accept failed errno=%d", errno);
            sleep(1);
            continue;
        }
        handle_client(fd);
        close(fd);
    }
}
