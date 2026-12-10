/* channel.c: romacs-record records over an AF_UNIX stream socket. */
#define _GNU_SOURCE
#include "channel.h"

#include <errno.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <unistd.h>

static ssize_t send_some(int sock, const uint8_t *bytes, size_t len, int fd)
{
    struct iovec iov = { .iov_base = (void *)bytes, .iov_len = len };
    struct msghdr msg = { .msg_iov = &iov, .msg_iovlen = 1 };
    union {
        char space[CMSG_SPACE(sizeof(int))];
        struct cmsghdr align;
    } control;
    if (fd >= 0) {
        memset(&control, 0, sizeof control);
        msg.msg_control = control.space;
        msg.msg_controllen = sizeof control.space;
        struct cmsghdr *cmsg = CMSG_FIRSTHDR(&msg);
        cmsg->cmsg_level = SOL_SOCKET;
        cmsg->cmsg_type = SCM_RIGHTS;
        cmsg->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(cmsg), &fd, sizeof(int));
    }
    ssize_t sent;
    do
        sent = sendmsg(sock, &msg, MSG_NOSIGNAL);
    while (sent < 0 && errno == EINTR);
    return sent;
}

int channel_send(int sock, const uint8_t *bytes, size_t len, int fd)
{
    if (len == 0 && fd >= 0) {
        errno = EINVAL; /* a descriptor needs a byte to ride on */
        return -1;
    }
    while (len > 0) {
        ssize_t sent = send_some(sock, bytes, len, fd);
        if (sent < 0)
            return -1;
        if (sent == 0) {
            errno = EPIPE;
            return -1;
        }
        bytes += sent;
        len -= (size_t)sent;
        fd = -1; /* the descriptor went with the first byte */
    }
    return 0;
}

int channel_send_record(int sock, uint64_t seq, uint16_t class_id, uint16_t kind,
                        const uint8_t *payload, uint32_t len, int fd)
{
    uint8_t record[WIRE_HEADER + CHANNEL_MAX_RECORD];
    if (len > CHANNEL_MAX_RECORD) {
        errno = EMSGSIZE;
        return -1;
    }
    struct wire_header header = { .seq = seq, .class_id = class_id, .kind = kind, .len = len };
    wire_header_encode(&header, record);
    if (len)
        memcpy(record + WIRE_HEADER, payload, len);
    return channel_send(sock, record, WIRE_HEADER + len, fd);
}

ssize_t channel_receive_fds(int sock, uint8_t *buf, size_t cap, int *fds, size_t max_fds,
                            size_t *nfds)
{
    struct iovec iov = { .iov_base = buf, .iov_len = cap };
    union {
        char space[CMSG_SPACE(8 * sizeof(int))];
        struct cmsghdr align;
    } control;
    struct msghdr msg = {
        .msg_iov = &iov,
        .msg_iovlen = 1,
        .msg_control = control.space,
        .msg_controllen = sizeof control.space,
    };
    ssize_t got;
    do
        got = recvmsg(sock, &msg, MSG_DONTWAIT | MSG_CMSG_CLOEXEC);
    while (got < 0 && errno == EINTR);
    *nfds = 0;
    if (got < 0)
        return -1;
    for (struct cmsghdr *cmsg = CMSG_FIRSTHDR(&msg); cmsg; cmsg = CMSG_NXTHDR(&msg, cmsg)) {
        if (cmsg->cmsg_level != SOL_SOCKET || cmsg->cmsg_type != SCM_RIGHTS)
            continue;
        size_t count = (cmsg->cmsg_len - CMSG_LEN(0)) / sizeof(int);
        for (size_t i = 0; i < count; i++) {
            int fd;
            memcpy(&fd, CMSG_DATA(cmsg) + i * sizeof(int), sizeof fd);
            if (*nfds < max_fds)
                fds[(*nfds)++] = fd;
            else
                close(fd);
        }
    }
    if (msg.msg_flags & MSG_CTRUNC) {
        for (size_t i = 0; i < *nfds; i++)
            close(fds[i]);
        *nfds = 0;
        errno = EPROTO;
        return -1;
    }
    return got;
}

ssize_t channel_receive(int sock, uint8_t *buf, size_t cap)
{
    size_t nfds;
    return channel_receive_fds(sock, buf, cap, NULL, 0, &nfds);
}

void decoder_init(struct decoder *decoder)
{
    decoder->len = 0;
    decoder->consumed = 0;
}

uint8_t *decoder_space(struct decoder *decoder, size_t *cap)
{
    if (decoder->consumed > 0) {
        memmove(decoder->buf, decoder->buf + decoder->consumed, decoder->len - decoder->consumed);
        decoder->len -= decoder->consumed;
        decoder->consumed = 0;
    }
    *cap = sizeof decoder->buf - decoder->len;
    return decoder->buf + decoder->len;
}

void decoder_commit(struct decoder *decoder, size_t len)
{
    decoder->len += len;
}

int decoder_next(struct decoder *decoder, struct wire_header *header, const uint8_t **payload)
{
    size_t pending = decoder->len - decoder->consumed;
    const uint8_t *at = decoder->buf + decoder->consumed;
    if (pending < WIRE_HEADER)
        return 0;
    if (wire_header_decode(at, header) < 0 || header->len > CHANNEL_MAX_RECORD)
        return -1;
    if (pending - WIRE_HEADER < header->len)
        return 0;
    *payload = at + WIRE_HEADER;
    decoder->consumed += WIRE_HEADER + header->len;
    return 1;
}
