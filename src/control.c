/* control.c: the NDJSON control channel on stdin. */
#include "control.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* A cursor over one line of JSON. */
struct scan {
    const char *at;
    const char *end;
};

static void skip_space(struct scan *s)
{
    while (s->at < s->end && (*s->at == ' ' || *s->at == '\t' || *s->at == '\r'))
        s->at++;
}

static bool take(struct scan *s, char c)
{
    skip_space(s);
    if (s->at < s->end && *s->at == c) {
        s->at++;
        return true;
    }
    return false;
}

static bool take_word(struct scan *s, const char *word)
{
    size_t n = strlen(word);
    if ((size_t)(s->end - s->at) >= n && memcmp(s->at, word, n) == 0) {
        s->at += n;
        return true;
    }
    return false;
}

/* A JSON string into OUT (CAP bytes, NUL-terminated).  Escapes other than
 * \uXXXX are decoded; \u is refused, as no message here needs it. */
static bool scan_string(struct scan *s, char *out, size_t cap)
{
    size_t n = 0;
    if (!take(s, '"'))
        return false;
    while (s->at < s->end && *s->at != '"') {
        char c = *s->at++;
        if ((unsigned char)c < 0x20)
            return false;
        if (c == '\\') {
            if (s->at == s->end)
                return false;
            switch (*s->at++) {
            case '"': c = '"'; break;
            case '\\': c = '\\'; break;
            case '/': c = '/'; break;
            case 'n': c = '\n'; break;
            case 't': c = '\t'; break;
            case 'r': c = '\r'; break;
            case 'b': c = '\b'; break;
            case 'f': c = '\f'; break;
            default: return false;
            }
        }
        if (n + 1 >= cap)
            return false;
        out[n++] = c;
    }
    if (s->at == s->end)
        return false;
    s->at++;
    out[n] = '\0';
    return true;
}

/* A JSON number into *NUMBER, finite. */
static bool scan_number(struct scan *s, double *number)
{
    char text[32];
    size_t n = 0;
    while (s->at < s->end && strchr("+-0123456789.eE", *s->at)) {
        if (n + 1 >= sizeof text)
            return false;
        text[n++] = *s->at++;
    }
    text[n] = '\0';
    char *end;
    *number = n ? strtod(text, &end) : 0;
    return n && end == text + n && isfinite(*number);
}

enum value_kind { VALUE_STRING, VALUE_TRUE, VALUE_FALSE, VALUE_NUMBER, VALUE_OTHER };

static bool scan_value(struct scan *s, enum value_kind *kind, char *out, size_t cap,
                       double *number)
{
    skip_space(s);
    if (s->at < s->end && *s->at == '"') {
        *kind = VALUE_STRING;
        return scan_string(s, out, cap);
    }
    if (take_word(s, "true")) {
        *kind = VALUE_TRUE;
        return true;
    }
    if (take_word(s, "false")) {
        *kind = VALUE_FALSE;
        return true;
    }
    if (take_word(s, "null")) {
        *kind = VALUE_OTHER;
        return true;
    }
    *kind = VALUE_NUMBER;
    return scan_number(s, number);
}

/* What a message's members said, beyond its fields. */
struct seen {
    char type[16];
    bool code, pressed, buttons;
};

/* A "key": value member into MSG and SEEN.  False when malformed. */
static bool take_member(struct scan *s, struct control_msg *msg, struct seen *seen)
{
    char key[32], value[CONTROL_MAX_CODE];
    enum value_kind kind;
    double number = 0;
    if (!scan_string(s, key, sizeof key) || !take(s, ':')
        || !scan_value(s, &kind, value, sizeof value, &number))
        return false;
    if (strcmp(key, "type") == 0) {
        if (kind != VALUE_STRING || strlen(value) >= sizeof seen->type)
            return false;
        strcpy(seen->type, value);
    } else if (strcmp(key, "code") == 0) {
        if (kind != VALUE_STRING)
            return false;
        strcpy(msg->code, value);
        seen->code = true;
    } else if (strcmp(key, "pressed") == 0 || strcmp(key, "repeat") == 0) {
        if (kind != VALUE_TRUE && kind != VALUE_FALSE)
            return false;
        *(key[0] == 'p' ? &msg->pressed : &msg->repeat) = kind == VALUE_TRUE;
        seen->pressed |= key[0] == 'p';
    } else if (strcmp(key, "dx") == 0 || strcmp(key, "dy") == 0) {
        if (kind != VALUE_NUMBER)
            return false;
        number = fmax(-CONTROL_MAX_MOTION, fmin(CONTROL_MAX_MOTION, number));
        *(key[1] == 'x' ? &msg->dx : &msg->dy) = number;
    } else if (strcmp(key, "buttons") == 0) {
        if (kind != VALUE_NUMBER || number != floor(number) || number < 0
            || number > CONTROL_MAX_BUTTONS)
            return false;
        msg->buttons = (uint32_t)number;
        seen->buttons = true;
    }
    return true;
}

/* MSG's type, from what SEEN says: 0, or -1 for no message we know. */
static int settle_type(const struct seen *seen, struct control_msg *msg)
{
    if (strcmp(seen->type, "key") == 0 && seen->code && seen->pressed)
        msg->type = CONTROL_KEY;
    else if (strcmp(seen->type, "mouse") == 0 && seen->buttons)
        msg->type = CONTROL_MOUSE;
    else if (strcmp(seen->type, "reset") == 0)
        msg->type = CONTROL_RESET;
    else if (strcmp(seen->type, "quit") == 0)
        msg->type = CONTROL_QUIT;
    else
        return -1;
    return 0;
}

int control_parse(const char *line, size_t len, struct control_msg *msg)
{
    struct scan s = { line, line + len };
    struct seen seen = { "", false, false, false };
    memset(msg, 0, sizeof *msg);
    if (!take(&s, '{'))
        return -1;
    if (!take(&s, '}')) {
        do {
            if (!take_member(&s, msg, &seen))
                return -1;
        } while (take(&s, ','));
        if (!take(&s, '}'))
            return -1;
    }
    skip_space(&s);
    if (s.at != s.end)
        return -1;
    return settle_type(&seen, msg);
}

void control_reader_init(struct control_reader *reader)
{
    reader->len = 0;
    reader->overlong = false;
}

int control_feed(struct control_reader *reader, const char *bytes, size_t len,
                 control_handler handler, void *data)
{
    int bad = 0;
    for (size_t i = 0; i < len; i++) {
        char c = bytes[i];
        if (c != '\n') {
            if (reader->len < sizeof reader->buf)
                reader->buf[reader->len++] = c;
            else
                reader->overlong = true;
            continue;
        }
        struct control_msg msg;
        if (reader->overlong || control_parse(reader->buf, reader->len, &msg) < 0) {
            /* An empty line is not an error, only nothing. */
            if (reader->overlong || reader->len > 0)
                bad++;
        } else {
            handler(&msg, data);
        }
        reader->len = 0;
        reader->overlong = false;
    }
    return bad;
}
