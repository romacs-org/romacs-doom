/* session.c: one run of the program, between Romacs and a frame source. */
#define _GNU_SOURCE
#include "session.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "control.h"

struct session session;

static struct control_reader control;
static volatile sig_atomic_t stop_signal;
static int control_out = -1;
static uint32_t fps_window_start;
static uint32_t fps_frames;
static bool fps_started;

static void on_signal(int signo)
{
    stop_signal = signo;
}

static void cleanup(void)
{
    frames_close(&session.frames);
}

static void default_quit(void)
{
    exit(0);
}

static void end(void)
{
    /* Quit through the frame source, so Doom saves its settings. */
    void (*quit)(void) = session.quit;
    session.quit = default_quit; /* a quit that pumps cannot recurse */
    quit();
    exit(0);
}

static int write_all(int fd, const char *bytes, size_t len)
{
    while (len > 0) {
        ssize_t n = write(fd, bytes, len);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return -1;
        bytes += n;
        len -= (size_t)n;
    }
    return 0;
}

/* The ready line, with PATH escaped as a JSON string. */
static void announce(int fd, const char *path, uint32_t width, uint32_t height)
{
    char line[512];
    size_t n = (size_t)snprintf(line, sizeof line, "{\"type\":\"ready\",\"frame_socket\":\"");
    for (const char *p = path; *p && n + 8 < sizeof line; p++) {
        unsigned char c = (unsigned char)*p;
        if (c == '"' || c == '\\')
            n += (size_t)snprintf(line + n, sizeof line - n, "\\%c", c);
        else if (c < 0x20)
            n += (size_t)snprintf(line + n, sizeof line - n, "\\u%04x", c);
        else
            line[n++] = (char)c;
    }
    n += (size_t)snprintf(line + n, sizeof line - n, "\",\"width\":%u,\"height\":%u}\n", width,
                          height);
    if (n >= sizeof line || write_all(fd, line, n) < 0) {
        fprintf(stderr, "romacs-game-doom: cannot announce readiness\n");
        exit(1);
    }
}

void session_start(const char *path, uint32_t width, uint32_t height)
{
    struct sigaction ignore = { .sa_handler = SIG_IGN };
    sigaction(SIGPIPE, &ignore, NULL);
    struct sigaction stop = { .sa_handler = on_signal };
    sigaction(SIGTERM, &stop, NULL);
    sigaction(SIGINT, &stop, NULL);
    sigaction(SIGHUP, &stop, NULL);

    /* Stdout is the control channel and Doom prints freely: keep a private
     * descriptor for our lines and send everything else to stderr. */
    int out = fcntl(STDOUT_FILENO, F_DUPFD_CLOEXEC, 3);
    if (out < 0 || dup2(STDERR_FILENO, STDOUT_FILENO) < 0) {
        perror("romacs-game-doom: stdout");
        exit(1);
    }
    int flags = fcntl(STDIN_FILENO, F_GETFL);
    if (flags >= 0)
        fcntl(STDIN_FILENO, F_SETFL, flags | O_NONBLOCK);

    session.quit = default_quit;
    input_init(&session.input);
    control_reader_init(&control);
    if (frames_open(&session.frames, path, width, height) < 0)
        exit(1);
    atexit(cleanup);
    /* One line is all we say, but stdout stays open, silent, until we
     * exit: GNU Emacs takes the end of a live process's output for
     * nothing, and polls it without rest until the process exits. */
    announce(out, path, width, height);
    int out_flags = fcntl(out, F_GETFL);
    if (out_flags >= 0)
        fcntl(out, F_SETFL, out_flags | O_NONBLOCK);
    control_out = out;
    fps_started = false;
    fps_frames = 0;
}

/* Report average frame rate once per second on the private control stdout.
 * Non-blocking: a full pipe simply skips the sample instead of stalling. */
static void report_fps(void)
{
    if (control_out < 0 || session.frames.state != FRAMES_READY)
        return;
    uint32_t now = session_ticks_ms();
    if (!fps_started) {
        fps_started = true;
        fps_window_start = now;
        fps_frames = 1;
        return;
    }
    fps_frames++;
    uint32_t elapsed = now - fps_window_start;
    if (elapsed < 1000)
        return;
    uint32_t fps = (uint32_t)(((uint64_t)fps_frames * 1000u + elapsed / 2u) / elapsed);
    fps_window_start = now;
    fps_frames = 0;
    char line[64];
    int n = snprintf(line, sizeof line, "{\"type\":\"stats\",\"fps\":%u}\n", fps);
    if (n > 0 && (size_t)n < sizeof line) {
        ssize_t ignored = write(control_out, line, (size_t)n);
        (void)ignored;
    }
}

static void on_control(const struct control_msg *msg, void *data)
{
    bool *quit = data;
    switch (msg->type) {
    case CONTROL_KEY:
        input_key(&session.input, msg->code, msg->pressed, msg->repeat);
        break;
    case CONTROL_MOUSE:
        input_mouse(&session.input, msg->dx, msg->dy, msg->buttons);
        break;
    case CONTROL_RESET:
        input_reset(&session.input);
        break;
    case CONTROL_QUIT:
        *quit = true;
        break;
    }
}

/* Read what stdin holds.  False once the session should end. */
static bool read_control(void)
{
    char buf[4096];
    for (;;) {
        ssize_t n = read(STDIN_FILENO, buf, sizeof buf);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0)
            return errno == EAGAIN || errno == EWOULDBLOCK;
        if (n == 0)
            return false; /* Romacs is gone */
        bool quit = false;
        int bad = control_feed(&control, buf, (size_t)n, on_control, &quit);
        if (bad)
            fprintf(stderr, "romacs-game-doom: ignored %d malformed control line(s)\n", bad);
        if (quit)
            return false;
    }
}

void session_pump(int timeout_ms)
{
    uint32_t deadline = session_ticks_ms() + (uint32_t)(timeout_ms > 0 ? timeout_ms : 0);
    for (;;) {
        if (stop_signal)
            end();
        struct pollfd fds[2] = {
            { .fd = STDIN_FILENO, .events = POLLIN },
            { .fd = frames_poll_fd(&session.frames), .events = POLLIN },
        };
        int left = (int)(deadline - session_ticks_ms());
        if (left < 0)
            left = 0;
        int ready = poll(fds, 2, left);
        if (ready < 0 && errno != EINTR) {
            perror("romacs-game-doom: poll");
            end();
        }
        if (ready > 0) {
            if (fds[0].revents && !read_control())
                end();
            if (fds[1].revents && frames_on_readable(&session.frames) < 0)
                end();
        }
        if (left == 0)
            return;
    }
}

void session_present(const uint32_t *pixels)
{
    frames_present(&session.frames, pixels);
    if (session.frames.state == FRAMES_CLOSED)
        end();
    report_fps();
}

uint32_t session_ticks_ms(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint32_t)((uint64_t)now.tv_sec * 1000 + (uint64_t)now.tv_nsec / 1000000);
}
