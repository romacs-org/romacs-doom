/* channel.h: romacs-record records over an AF_UNIX stream socket.
 *
 * Descriptors ride as SCM_RIGHTS on the first byte of a send, as in
 * romacs-record's channel.rs.  Received records are reassembled by a
 * bounded decoder: this producer only ever receives small records. */
#ifndef ROMACS_DOOM_CHANNEL_H
#define ROMACS_DOOM_CHANNEL_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include "wire.h"

/* The largest record we accept from the peer (hello, ack): far below
 * WIRE_MAX_PAYLOAD, so a misbehaving peer cannot make us allocate. */
#define CHANNEL_MAX_RECORD 4096u

/* Send all LEN bytes on blocking SOCK, FD (or -1 for none) with the first
 * byte.  Never raises SIGPIPE.  0, or -1 with errno set. */
int channel_send(int sock, const uint8_t *bytes, size_t len, int fd);

/* Send one record: header (SEQ, CLASS_ID, KIND) then PAYLOAD, with FD
 * (or -1) on its first byte.  0, or -1 with errno set. */
int channel_send_record(int sock, uint64_t seq, uint16_t class_id, uint16_t kind,
                        const uint8_t *payload, uint32_t len, int fd);

/* Receive what is pending on SOCK without blocking.  Any descriptor that
 * arrives is closed: this side expects none.  Returns the byte count,
 * 0 at the peer's end, -1 with errno set (EAGAIN when nothing is pending). */
ssize_t channel_receive(int sock, uint8_t *buf, size_t cap);

/* Like channel_receive, but keeps up to MAX_FDS received descriptors in
 * FDS (close-on-exec) and stores their count in *NFDS; extras are closed. */
ssize_t channel_receive_fds(int sock, uint8_t *buf, size_t cap, int *fds, size_t max_fds,
                            size_t *nfds);

struct decoder {
    uint8_t buf[WIRE_HEADER + CHANNEL_MAX_RECORD];
    size_t len;
    size_t consumed;
};

void decoder_init(struct decoder *decoder);
/* Room for more bytes: at most *CAP bytes may be written at the result,
 * then reported with decoder_commit. */
uint8_t *decoder_space(struct decoder *decoder, size_t *cap);
void decoder_commit(struct decoder *decoder, size_t len);
/* The next whole record: 1 with HEADER and *PAYLOAD (valid until the next
 * call) set, 0 when more bytes are needed, -1 when the stream is unusable
 * (a payload over CHANNEL_MAX_RECORD). */
int decoder_next(struct decoder *decoder, struct wire_header *header, const uint8_t **payload);

#endif
