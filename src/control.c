/* control.c: the NDJSON control channel on stdin. */
#include "control.h"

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

/* A number; *UINT set when it is a whole number that fits 32 bits. */
static bool scan_number(struct scan *s, bool *is_uint, uint32_t *uint)
{
    const char *start = s->at;
    uint64_t v = 0;
    *is_uint = true;
    while (s->at < s->end && strchr("+-0123456789.eE", *s->at)) {
        char c = *s->at++;
        if (c < '0' || c > '9' || v > UINT32_MAX)
            *is_uint = false;
        else
            v = v * 10 + (uint64_t)(c - '0');
    }
    *is_uint = *is_uint && s->at > start && v <= UINT32_MAX;
    *uint = (uint32_t)v;
    return s->at > start;
}

enum value_kind { VALUE_STRING, VALUE_TRUE, VALUE_FALSE, VALUE_UINT, VALUE_OTHER };

static bool scan_value(struct scan *s, enum value_kind *kind, char *out, size_t cap,
                       uint32_t *uint)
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
    *kind = VALUE_OTHER;
    if (take_word(s, "null"))
        return true;
    bool is_uint;
    if (!scan_number(s, &is_uint, uint))
        return false;
    if (is_uint)
        *kind = VALUE_UINT;
    return true;
}

int control_parse(const char *line, size_t len, struct control_msg *msg)
{
    struct scan s = { line, line + len };
    char type[16] = "";
    bool has_code = false, has_pressed = false, has_width = false, has_height = false;
    memset(msg, 0, sizeof *msg);
    if (!take(&s, '{'))
        return -1;
    if (!take(&s, '}')) {
        do {
            char key[32], value[CONTROL_MAX_CODE];
            enum value_kind kind;
            uint32_t number = 0;
            if (!scan_string(&s, key, sizeof key) || !take(&s, ':')
                || !scan_value(&s, &kind, value, sizeof value, &number))
                return -1;
            if (strcmp(key, "type") == 0) {
                if (kind != VALUE_STRING || strlen(value) >= sizeof type)
                    return -1;
                strcpy(type, value);
            } else if (strcmp(key, "code") == 0) {
                if (kind != VALUE_STRING)
                    return -1;
                strcpy(msg->code, value);
                has_code = true;
            } else if (strcmp(key, "pressed") == 0 || strcmp(key, "repeat") == 0) {
                if (kind != VALUE_TRUE && kind != VALUE_FALSE)
                    return -1;
                if (key[0] == 'p') {
                    msg->pressed = kind == VALUE_TRUE;
                    has_pressed = true;
                } else {
                    msg->repeat = kind == VALUE_TRUE;
                }
            } else if (strcmp(key, "width") == 0 || strcmp(key, "height") == 0) {
                if (kind != VALUE_UINT)
                    return -1;
                if (key[0] == 'w') {
                    msg->width = number;
                    has_width = true;
                } else {
                    msg->height = number;
                    has_height = true;
                }
            }
        } while (take(&s, ','));
        if (!take(&s, '}'))
            return -1;
    }
    skip_space(&s);
    if (s.at != s.end)
        return -1;
    if (strcmp(type, "key") == 0 && has_code && has_pressed)
        msg->type = CONTROL_KEY;
    else if (strcmp(type, "reset") == 0)
        msg->type = CONTROL_RESET;
    else if (strcmp(type, "resize") == 0 && has_width && has_height)
        msg->type = CONTROL_RESIZE;
    else if (strcmp(type, "quit") == 0)
        msg->type = CONTROL_QUIT;
    else
        return -1;
    return 0;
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
