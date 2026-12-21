#include "gf5_json.h"

#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>

#define GF5_JSON_MAX_INPUT (64u * 1024u * 1024u)

typedef struct {
    char *key;
    size_t key_len;
    gf5_json_t *value;
} json_member_t;

struct gf5_json {
    gf5_json_type_t type;
    union {
        int boolean;
        struct {
            char *ptr;
            size_t len;
        } string;
        struct {
            char *ptr;
            size_t len;
        } number;
        struct {
            gf5_json_t **items;
            size_t count;
            size_t cap;
        } array;
        struct {
            json_member_t *members;
            size_t count;
            size_t cap;
        } object;
    } as;
};

typedef struct {
    const char *s;
    size_t len;
    size_t pos;
    unsigned depth;
    unsigned nodes;
    int failed;
    char *err;
    size_t err_size;
} parser_t;

/* ------------------------------------------------------------------------- */
/* Error helpers                                                              */
/* ------------------------------------------------------------------------- */

static void *parse_fail(parser_t *p, const char *fmt, ...) {
    va_list ap;
    char msg[256];

    if (p->failed) {
        return NULL;
    }
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    p->failed = 1;
    if (p->err && p->err_size > 0) {
        snprintf(p->err, p->err_size, "JSON error at byte %zu: %s",
                 p->pos, msg);
    }
    return NULL;
}

static void skip_ws(parser_t *p) {
    while (p->pos < p->len) {
        char c = p->s[p->pos];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            p->pos++;
        } else {
            break;
        }
    }
}

/* ------------------------------------------------------------------------- */
/* UTF-8 validation                                                           */
/* ------------------------------------------------------------------------- */

static int utf8_sequence_len(const unsigned char *s, size_t avail,
                             size_t *seq_len) {
    unsigned char c = s[0];

    if (c < 0x80u) {
        *seq_len = 1;
        return 0;
    }
    if (c >= 0xC2u && c <= 0xDFu) {
        if (avail < 2 || (s[1] & 0xC0u) != 0x80u) return -1;
        *seq_len = 2;
        return 0;
    }
    if (c == 0xE0u) {
        if (avail < 3 || s[1] < 0xA0u || s[1] > 0xBFu ||
            (s[2] & 0xC0u) != 0x80u) return -1;
        *seq_len = 3;
        return 0;
    }
    if ((c >= 0xE1u && c <= 0xECu) || (c >= 0xEEu && c <= 0xEFu)) {
        if (avail < 3 || (s[1] & 0xC0u) != 0x80u ||
            (s[2] & 0xC0u) != 0x80u) return -1;
        *seq_len = 3;
        return 0;
    }
    if (c == 0xEDu) {
        if (avail < 3 || s[1] < 0x80u || s[1] > 0x9Fu ||
            (s[2] & 0xC0u) != 0x80u) return -1;
        *seq_len = 3;
        return 0;
    }
    if (c == 0xF0u) {
        if (avail < 4 || s[1] < 0x90u || s[1] > 0xBFu ||
            (s[2] & 0xC0u) != 0x80u || (s[3] & 0xC0u) != 0x80u) return -1;
        *seq_len = 4;
        return 0;
    }
    if (c >= 0xF1u && c <= 0xF3u) {
        if (avail < 4 || (s[1] & 0xC0u) != 0x80u ||
            (s[2] & 0xC0u) != 0x80u || (s[3] & 0xC0u) != 0x80u) return -1;
        *seq_len = 4;
        return 0;
    }
    if (c == 0xF4u) {
        if (avail < 4 || s[1] < 0x80u || s[1] > 0x8Fu ||
            (s[2] & 0xC0u) != 0x80u || (s[3] & 0xC0u) != 0x80u) return -1;
        *seq_len = 4;
        return 0;
    }
    return -1;
}

static size_t put_utf8(char *buf, size_t pos, unsigned cp) {
    if (cp <= 0x7Fu) {
        buf[pos++] = (char)cp;
    } else if (cp <= 0x7FFu) {
        buf[pos++] = (char)(0xC0u | (cp >> 6));
        buf[pos++] = (char)(0x80u | (cp & 0x3Fu));
    } else if (cp <= 0xFFFFu) {
        buf[pos++] = (char)(0xE0u | (cp >> 12));
        buf[pos++] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        buf[pos++] = (char)(0x80u | (cp & 0x3Fu));
    } else {
        buf[pos++] = (char)(0xF0u | (cp >> 18));
        buf[pos++] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
        buf[pos++] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        buf[pos++] = (char)(0x80u | (cp & 0x3Fu));
    }
    return pos;
}

static int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int parse_hex4(parser_t *p, unsigned *out) {
    int h0, h1, h2, h3;

    if (p->len - p->pos < 4) {
        return -1;
    }
    h0 = hex_digit(p->s[p->pos]);
    h1 = hex_digit(p->s[p->pos + 1]);
    h2 = hex_digit(p->s[p->pos + 2]);
    h3 = hex_digit(p->s[p->pos + 3]);
    if (h0 < 0 || h1 < 0 || h2 < 0 || h3 < 0) {
        return -1;
    }
    p->pos += 4;
    *out = (unsigned)((h0 << 12) | (h1 << 8) | (h2 << 4) | h3);
    return 0;
}

/* Current byte must be '"'. Produces a malloc'd buffer (possibly containing
 * embedded NUL bytes; *out_len tracks the real length) with a trailing NUL. */
static int parse_string_raw(parser_t *p, char **out, size_t *out_len) {
    size_t cap;
    char *buf;
    size_t n = 0;

    if (p->pos >= p->len || p->s[p->pos] != '"') {
        parse_fail(p, "expected string");
        return -1;
    }
    p->pos++;
    if (p->len > SIZE_MAX - 1) {
        parse_fail(p, "input too large");
        return -1;
    }
    cap = (p->len - p->pos) + 1;
    if (cap == 0) {
        cap = 1;
    }
    buf = (char *)malloc(cap);
    if (!buf) {
        parse_fail(p, "out of memory");
        return -1;
    }

    while (p->pos < p->len) {
        unsigned char c = (unsigned char)p->s[p->pos++];

        if (c == '"') {
            buf[n] = '\0';
            *out = buf;
            *out_len = n;
            return 0;
        }
        if (c < 0x20u) {
            free(buf);
            parse_fail(p, "unescaped control byte in string");
            return -1;
        }
        if (c == '\\') {
            char esc;
            if (p->pos >= p->len) {
                free(buf);
                parse_fail(p, "unterminated escape");
                return -1;
            }
            esc = p->s[p->pos++];
            switch (esc) {
            case '"':  buf[n++] = '"';  break;
            case '\\': buf[n++] = '\\'; break;
            case '/':  buf[n++] = '/';  break;
            case 'b':  buf[n++] = '\b'; break;
            case 'f':  buf[n++] = '\f'; break;
            case 'n':  buf[n++] = '\n'; break;
            case 'r':  buf[n++] = '\r'; break;
            case 't':  buf[n++] = '\t'; break;
            case 'u': {
                unsigned cp;
                if (parse_hex4(p, &cp) != 0) {
                    free(buf);
                    parse_fail(p, "invalid \\u escape");
                    return -1;
                }
                if (cp >= 0xD800u && cp <= 0xDBFFu) {
                    unsigned lo;
                    if (p->len - p->pos < 6 || p->s[p->pos] != '\\' ||
                        p->s[p->pos + 1] != 'u') {
                        free(buf);
                        parse_fail(p, "unpaired high surrogate");
                        return -1;
                    }
                    p->pos += 2;
                    if (parse_hex4(p, &lo) != 0 || lo < 0xDC00u ||
                        lo > 0xDFFFu) {
                        free(buf);
                        parse_fail(p, "invalid low surrogate");
                        return -1;
                    }
                    cp = 0x10000u + ((cp - 0xD800u) << 10) + (lo - 0xDC00u);
                } else if (cp >= 0xDC00u && cp <= 0xDFFFu) {
                    free(buf);
                    parse_fail(p, "unpaired low surrogate");
                    return -1;
                }
                n = put_utf8(buf, n, cp);
                break;
            }
            default:
                free(buf);
                parse_fail(p, "invalid escape sequence");
                return -1;
            }
            continue;
        }
        if (c < 0x80u) {
            buf[n++] = (char)c;
            continue;
        }
        {
            size_t seq_len = 0;
            p->pos--;
            if (utf8_sequence_len((const unsigned char *)p->s + p->pos,
                                  p->len - p->pos, &seq_len) != 0) {
                free(buf);
                parse_fail(p, "invalid UTF-8 sequence");
                return -1;
            }
            memcpy(buf + n, p->s + p->pos, seq_len);
            n += seq_len;
            p->pos += seq_len;
        }
    }
    free(buf);
    parse_fail(p, "unterminated string");
    return -1;
}

/* ------------------------------------------------------------------------- */
/* Parser                                                                     */
/* ------------------------------------------------------------------------- */

static gf5_json_t *parse_value(parser_t *p);

static gf5_json_t *node_new(parser_t *p, gf5_json_type_t type) {
    gf5_json_t *v;

    if (p->nodes >= GF5_JSON_MAX_NODES) {
        parse_fail(p, "node limit exceeded");
        return NULL;
    }
    v = (gf5_json_t *)calloc(1, sizeof(*v));
    if (!v) {
        parse_fail(p, "out of memory");
        return NULL;
    }
    v->type = type;
    p->nodes++;
    return v;
}

static void json_free_internal(gf5_json_t *v) {
    size_t i;

    if (!v) {
        return;
    }
    switch (v->type) {
    case GF5_JSON_STRING:
        free(v->as.string.ptr);
        break;
    case GF5_JSON_NUMBER:
        free(v->as.number.ptr);
        break;
    case GF5_JSON_ARRAY:
        for (i = 0; i < v->as.array.count; i++) {
            json_free_internal(v->as.array.items[i]);
        }
        free(v->as.array.items);
        break;
    case GF5_JSON_OBJECT:
        for (i = 0; i < v->as.object.count; i++) {
            free(v->as.object.members[i].key);
            json_free_internal(v->as.object.members[i].value);
        }
        free(v->as.object.members);
        break;
    default:
        break;
    }
    free(v);
}

void gf5_json_free(gf5_json_t *value) {
    json_free_internal(value);
}

static gf5_json_t *parse_number(parser_t *p) {
    size_t start = p->pos;
    size_t end;
    gf5_json_t *v;
    char *copy;

    if (p->pos < p->len && p->s[p->pos] == '-') {
        p->pos++;
    }
    if (p->pos >= p->len) {
        return parse_fail(p, "incomplete number");
    }
    if (p->s[p->pos] == '0') {
        p->pos++;
        if (p->pos < p->len && p->s[p->pos] >= '0' && p->s[p->pos] <= '9') {
            return parse_fail(p, "leading zero in number");
        }
    } else if (p->s[p->pos] >= '1' && p->s[p->pos] <= '9') {
        while (p->pos < p->len && p->s[p->pos] >= '0' &&
               p->s[p->pos] <= '9') {
            p->pos++;
        }
    } else {
        return parse_fail(p, "invalid number");
    }
    if (p->pos < p->len && p->s[p->pos] == '.') {
        p->pos++;
        if (p->pos >= p->len || p->s[p->pos] < '0' || p->s[p->pos] > '9') {
            return parse_fail(p, "fraction requires digits");
        }
        while (p->pos < p->len && p->s[p->pos] >= '0' &&
               p->s[p->pos] <= '9') {
            p->pos++;
        }
    }
    if (p->pos < p->len && (p->s[p->pos] == 'e' || p->s[p->pos] == 'E')) {
        p->pos++;
        if (p->pos < p->len &&
            (p->s[p->pos] == '+' || p->s[p->pos] == '-')) {
            p->pos++;
        }
        if (p->pos >= p->len || p->s[p->pos] < '0' || p->s[p->pos] > '9') {
            return parse_fail(p, "exponent requires digits");
        }
        while (p->pos < p->len && p->s[p->pos] >= '0' &&
               p->s[p->pos] <= '9') {
            p->pos++;
        }
    }
    end = p->pos;
    v = node_new(p, GF5_JSON_NUMBER);
    if (!v) {
        return NULL;
    }
    copy = (char *)malloc(end - start + 1);
    if (!copy) {
        json_free_internal(v);
        return parse_fail(p, "out of memory");
    }
    memcpy(copy, p->s + start, end - start);
    copy[end - start] = '\0';
    v->as.number.ptr = copy;
    v->as.number.len = end - start;
    return v;
}

static gf5_json_t *parse_array(parser_t *p) {
    gf5_json_t *arr;

    if (p->depth >= GF5_JSON_MAX_DEPTH) {
        return parse_fail(p, "nesting depth limit exceeded");
    }
    p->depth++;
    p->pos++; /* '[' */
    arr = node_new(p, GF5_JSON_ARRAY);
    if (!arr) {
        p->depth--;
        return NULL;
    }
    skip_ws(p);
    if (p->pos < p->len && p->s[p->pos] == ']') {
        p->pos++;
        p->depth--;
        return arr;
    }
    for (;;) {
        gf5_json_t *item;
        gf5_json_t **grown;

        skip_ws(p);
        item = parse_value(p);
        if (!item) {
            json_free_internal(arr);
            p->depth--;
            return NULL;
        }
        if (arr->as.array.count == arr->as.array.cap) {
            size_t ncap = arr->as.array.cap ? arr->as.array.cap * 2 : 8;
            if (ncap > GF5_JSON_MAX_NODES ||
                ncap > SIZE_MAX / sizeof(*grown)) {
                json_free_internal(item);
                json_free_internal(arr);
                p->depth--;
                return parse_fail(p, "array too large");
            }
            grown = (gf5_json_t **)realloc(arr->as.array.items,
                                           ncap * sizeof(*grown));
            if (!grown) {
                json_free_internal(item);
                json_free_internal(arr);
                p->depth--;
                return parse_fail(p, "out of memory");
            }
            arr->as.array.items = grown;
            arr->as.array.cap = ncap;
        }
        arr->as.array.items[arr->as.array.count++] = item;
        skip_ws(p);
        if (p->pos < p->len && p->s[p->pos] == ',') {
            p->pos++;
            continue;
        }
        if (p->pos < p->len && p->s[p->pos] == ']') {
            p->pos++;
            p->depth--;
            return arr;
        }
        json_free_internal(arr);
        p->depth--;
        return parse_fail(p, "expected ',' or ']'");
    }
}

static int object_has_key(const gf5_json_t *obj, const char *key,
                          size_t key_len) {
    size_t i;
    for (i = 0; i < obj->as.object.count; i++) {
        const json_member_t *m = &obj->as.object.members[i];
        if (m->key_len == key_len && memcmp(m->key, key, key_len) == 0) {
            return 1;
        }
    }
    return 0;
}

static gf5_json_t *parse_object(parser_t *p) {
    gf5_json_t *obj;

    if (p->depth >= GF5_JSON_MAX_DEPTH) {
        return parse_fail(p, "nesting depth limit exceeded");
    }
    p->depth++;
    p->pos++; /* '{' */
    obj = node_new(p, GF5_JSON_OBJECT);
    if (!obj) {
        p->depth--;
        return NULL;
    }
    skip_ws(p);
    if (p->pos < p->len && p->s[p->pos] == '}') {
        p->pos++;
        p->depth--;
        return obj;
    }
    for (;;) {
        char *key = NULL;
        size_t key_len = 0;
        gf5_json_t *val;
        json_member_t *grown;

        skip_ws(p);
        if (p->pos >= p->len || p->s[p->pos] != '"') {
            json_free_internal(obj);
            p->depth--;
            return parse_fail(p, "expected object key string");
        }
        if (parse_string_raw(p, &key, &key_len) != 0) {
            json_free_internal(obj);
            p->depth--;
            return NULL;
        }
        if (object_has_key(obj, key, key_len)) {
            free(key);
            json_free_internal(obj);
            p->depth--;
            return parse_fail(p, "duplicate object key");
        }
        skip_ws(p);
        if (p->pos >= p->len || p->s[p->pos] != ':') {
            free(key);
            json_free_internal(obj);
            p->depth--;
            return parse_fail(p, "expected ':' after object key");
        }
        p->pos++;
        skip_ws(p);
        val = parse_value(p);
        if (!val) {
            free(key);
            json_free_internal(obj);
            p->depth--;
            return NULL;
        }
        if (obj->as.object.count == obj->as.object.cap) {
            size_t ncap = obj->as.object.cap ? obj->as.object.cap * 2 : 8;
            if (ncap > GF5_JSON_MAX_NODES ||
                ncap > SIZE_MAX / sizeof(*grown)) {
                free(key);
                json_free_internal(val);
                json_free_internal(obj);
                p->depth--;
                return parse_fail(p, "object too large");
            }
            grown = (json_member_t *)realloc(obj->as.object.members,
                                             ncap * sizeof(*grown));
            if (!grown) {
                free(key);
                json_free_internal(val);
                json_free_internal(obj);
                p->depth--;
                return parse_fail(p, "out of memory");
            }
            obj->as.object.members = grown;
            obj->as.object.cap = ncap;
        }
        {
            json_member_t *m = &obj->as.object.members[obj->as.object.count];
            m->key = key;
            m->key_len = key_len;
            m->value = val;
            obj->as.object.count++;
        }
        skip_ws(p);
        if (p->pos < p->len && p->s[p->pos] == ',') {
            p->pos++;
            continue;
        }
        if (p->pos < p->len && p->s[p->pos] == '}') {
            p->pos++;
            p->depth--;
            return obj;
        }
        json_free_internal(obj);
        p->depth--;
        return parse_fail(p, "expected ',' or '}'");
    }
}

static gf5_json_t *parse_value(parser_t *p) {
    size_t seq_len;
    gf5_json_t *v;

    skip_ws(p);
    if (p->pos >= p->len) {
        return parse_fail(p, "unexpected end of input");
    }
    switch (p->s[p->pos]) {
    case '{':
        return parse_object(p);
    case '[':
        return parse_array(p);
    case '"': {
        char *str = NULL;
        size_t len = 0;
        if (parse_string_raw(p, &str, &len) != 0) {
            return NULL;
        }
        v = node_new(p, GF5_JSON_STRING);
        if (!v) {
            free(str);
            return NULL;
        }
        v->as.string.ptr = str;
        v->as.string.len = len;
        return v;
    }
    case 't':
        if (p->len - p->pos >= 4 && memcmp(p->s + p->pos, "true", 4) == 0) {
            p->pos += 4;
            v = node_new(p, GF5_JSON_BOOL);
            if (v) v->as.boolean = 1;
            return v;
        }
        return parse_fail(p, "invalid literal");
    case 'f':
        if (p->len - p->pos >= 5 && memcmp(p->s + p->pos, "false", 5) == 0) {
            p->pos += 5;
            v = node_new(p, GF5_JSON_BOOL);
            if (v) v->as.boolean = 0;
            return v;
        }
        return parse_fail(p, "invalid literal");
    case 'n':
        if (p->len - p->pos >= 4 && memcmp(p->s + p->pos, "null", 4) == 0) {
            p->pos += 4;
            return node_new(p, GF5_JSON_NULL);
        }
        return parse_fail(p, "invalid literal");
    default:
        if (p->s[p->pos] == '-' ||
            (p->s[p->pos] >= '0' && p->s[p->pos] <= '9')) {
            return parse_number(p);
        }
        /* Validate raw UTF-8 sequences so the error message stays useful for
         * bytes outside ASCII that cannot start a JSON token. */
        (void)utf8_sequence_len((const unsigned char *)p->s + p->pos,
                                p->len - p->pos, &seq_len);
        return parse_fail(p, "unexpected token");
    }
}

int gf5_json_parse(const char *text, size_t len, gf5_json_t **out,
                   char *err, size_t err_size) {
    parser_t p;
    gf5_json_t *root;

    if (out) {
        *out = NULL;
    }
    if (err && err_size > 0) {
        err[0] = '\0';
    }
    if (!out) {
        return -1;
    }
    if (!text) {
        if (err && err_size > 0) {
            snprintf(err, err_size, "JSON error: NULL input");
        }
        return -1;
    }
    if (len > GF5_JSON_MAX_INPUT) {
        if (err && err_size > 0) {
            snprintf(err, err_size, "JSON error: input exceeds %u bytes",
                     (unsigned)GF5_JSON_MAX_INPUT);
        }
        return -1;
    }
    memset(&p, 0, sizeof(p));
    p.s = text;
    p.len = len;
    p.err = err;
    p.err_size = err_size;

    skip_ws(&p);
    if (p.pos >= p.len) {
        parse_fail(&p, "empty input");
        return -1;
    }
    root = parse_value(&p);
    if (!root) {
        return -1;
    }
    skip_ws(&p);
    if (p.pos != p.len) {
        json_free_internal(root);
        parse_fail(&p, "trailing data after JSON value");
        return -1;
    }
    *out = root;
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Accessors                                                                  */
/* ------------------------------------------------------------------------- */

gf5_json_type_t gf5_json_type(const gf5_json_t *value) {
    return value ? value->type : GF5_JSON_NULL;
}

int gf5_json_is_null(const gf5_json_t *value) {
    return value && value->type == GF5_JSON_NULL;
}

int gf5_json_is_bool(const gf5_json_t *value) {
    return value && value->type == GF5_JSON_BOOL;
}

int gf5_json_is_number(const gf5_json_t *value) {
    return value && value->type == GF5_JSON_NUMBER;
}

int gf5_json_is_string(const gf5_json_t *value) {
    return value && value->type == GF5_JSON_STRING;
}

int gf5_json_is_array(const gf5_json_t *value) {
    return value && value->type == GF5_JSON_ARRAY;
}

int gf5_json_is_object(const gf5_json_t *value) {
    return value && value->type == GF5_JSON_OBJECT;
}

const gf5_json_t *gf5_json_object_get(const gf5_json_t *object,
                                      const char *key) {
    size_t i;
    size_t key_len;

    if (!object || object->type != GF5_JSON_OBJECT || !key) {
        return NULL;
    }
    key_len = strlen(key);
    for (i = 0; i < object->as.object.count; i++) {
        const json_member_t *m = &object->as.object.members[i];
        if (m->key_len == key_len && memcmp(m->key, key, key_len) == 0) {
            return m->value;
        }
    }
    return NULL;
}

size_t gf5_json_object_count(const gf5_json_t *object) {
    return (object && object->type == GF5_JSON_OBJECT)
               ? object->as.object.count : 0;
}

const char *gf5_json_object_key_at(const gf5_json_t *object, size_t index,
                                   size_t *key_len) {
    if (!object || object->type != GF5_JSON_OBJECT ||
        index >= object->as.object.count) {
        return NULL;
    }
    if (key_len) {
        *key_len = object->as.object.members[index].key_len;
    }
    return object->as.object.members[index].key;
}

const gf5_json_t *gf5_json_object_value_at(const gf5_json_t *object,
                                           size_t index) {
    if (!object || object->type != GF5_JSON_OBJECT ||
        index >= object->as.object.count) {
        return NULL;
    }
    return object->as.object.members[index].value;
}

size_t gf5_json_array_count(const gf5_json_t *array) {
    return (array && array->type == GF5_JSON_ARRAY)
               ? array->as.array.count : 0;
}

const gf5_json_t *gf5_json_array_get(const gf5_json_t *array, size_t index) {
    if (!array || array->type != GF5_JSON_ARRAY ||
        index >= array->as.array.count) {
        return NULL;
    }
    return array->as.array.items[index];
}

const char *gf5_json_string(const gf5_json_t *value, size_t *len) {
    if (!value || value->type != GF5_JSON_STRING) {
        if (len) {
            *len = 0;
        }
        return NULL;
    }
    if (len) {
        *len = value->as.string.len;
    }
    return value->as.string.ptr;
}

int gf5_json_string_cstr(const gf5_json_t *value, const char **out) {
    if (out) {
        *out = NULL;
    }
    if (!value || value->type != GF5_JSON_STRING) {
        return -1;
    }
    if (memchr(value->as.string.ptr, '\0', value->as.string.len) != NULL) {
        return -1;
    }
    if (out) {
        *out = value->as.string.ptr;
    }
    return 0;
}

int gf5_json_bool(const gf5_json_t *value, int *out) {
    if (!value || value->type != GF5_JSON_BOOL) {
        return -1;
    }
    if (out) {
        *out = value->as.boolean;
    }
    return 0;
}

int gf5_json_int64(const gf5_json_t *value, long long *out) {
    const char *raw;
    size_t len;
    size_t i;
    char *end = NULL;
    long long v;
    int saved_errno;

    if (!value || value->type != GF5_JSON_NUMBER) {
        return -1;
    }
    raw = value->as.number.ptr;
    len = value->as.number.len;
    if (len == 0) {
        return -1;
    }
    for (i = 0; i < len; i++) {
        if (raw[i] == '-' && i == 0) {
            continue;
        }
        if (raw[i] < '0' || raw[i] > '9') {
            return -1;
        }
    }
    if (len == 1 && raw[0] == '-') {
        return -1;
    }
    errno = 0;
    v = strtoll(raw, &end, 10);
    saved_errno = errno;
    if (end != raw + len || saved_errno == ERANGE) {
        return -1;
    }
    if (out) {
        *out = v;
    }
    return 0;
}

const char *gf5_json_number_raw(const gf5_json_t *value, size_t *len) {
    if (!value || value->type != GF5_JSON_NUMBER) {
        if (len) {
            *len = 0;
        }
        return NULL;
    }
    if (len) {
        *len = value->as.number.len;
    }
    return value->as.number.ptr;
}

/* ------------------------------------------------------------------------- */
/* Canonical writer                                                           */
/* ------------------------------------------------------------------------- */

typedef struct {
    char *out;
    size_t out_size;
    size_t pos;
} json_sink_t;

static void sink_bytes(json_sink_t *s, const char *data, size_t n) {
    if (s->out && s->out_size > 1 && s->pos < s->out_size - 1) {
        size_t avail = s->out_size - 1 - s->pos;
        size_t take = n < avail ? n : avail;
        if (take > 0) {
            memcpy(s->out + s->pos, data, take);
        }
    }
    s->pos += n;
}

static void sink_byte(json_sink_t *s, char c) {
    sink_bytes(s, &c, 1);
}

static void sink_cstr(json_sink_t *s, const char *str) {
    sink_bytes(s, str, strlen(str));
}

static void sink_string(json_sink_t *s, const char *bytes, size_t len) {
    static const char hex[] = "0123456789abcdef";
    size_t i;

    sink_byte(s, '"');
    for (i = 0; i < len; i++) {
        unsigned char c = (unsigned char)bytes[i];
        switch (c) {
        case '"':  sink_cstr(s, "\\\""); break;
        case '\\': sink_cstr(s, "\\\\"); break;
        case '\b': sink_cstr(s, "\\b"); break;
        case '\f': sink_cstr(s, "\\f"); break;
        case '\n': sink_cstr(s, "\\n"); break;
        case '\r': sink_cstr(s, "\\r"); break;
        case '\t': sink_cstr(s, "\\t"); break;
        default:
            if (c < 0x20u) {
                char esc[6];
                esc[0] = '\\';
                esc[1] = 'u';
                esc[2] = '0';
                esc[3] = '0';
                esc[4] = hex[(c >> 4) & 0xFu];
                esc[5] = hex[c & 0xFu];
                sink_bytes(s, esc, 6);
            } else {
                sink_byte(s, (char)c);
            }
            break;
        }
    }
    sink_byte(s, '"');
}

typedef struct {
    const char *key;
    size_t key_len;
    const gf5_json_t *value;
} sorted_member_t;

static int compare_members(const void *a, const void *b) {
    const sorted_member_t *ma = (const sorted_member_t *)a;
    const sorted_member_t *mb = (const sorted_member_t *)b;
    size_t min_len = ma->key_len < mb->key_len ? ma->key_len : mb->key_len;
    int c = memcmp(ma->key, mb->key, min_len);

    if (c != 0) {
        return c;
    }
    if (ma->key_len < mb->key_len) return -1;
    if (ma->key_len > mb->key_len) return 1;
    return 0;
}

static void canonical_sink(const gf5_json_t *value, json_sink_t *s) {
    size_t i;

    if (!value) {
        sink_cstr(s, "null");
        return;
    }
    switch (value->type) {
    case GF5_JSON_NULL:
        sink_cstr(s, "null");
        break;
    case GF5_JSON_BOOL:
        sink_cstr(s, value->as.boolean ? "true" : "false");
        break;
    case GF5_JSON_NUMBER:
        sink_bytes(s, value->as.number.ptr, value->as.number.len);
        break;
    case GF5_JSON_STRING:
        sink_string(s, value->as.string.ptr, value->as.string.len);
        break;
    case GF5_JSON_ARRAY:
        sink_byte(s, '[');
        for (i = 0; i < value->as.array.count; i++) {
            if (i > 0) sink_byte(s, ',');
            canonical_sink(value->as.array.items[i], s);
        }
        sink_byte(s, ']');
        break;
    case GF5_JSON_OBJECT: {
        size_t count = value->as.object.count;
        sorted_member_t *sorted = NULL;

        if (count > 0) {
            sorted = (sorted_member_t *)malloc(count * sizeof(*sorted));
            if (!sorted) {
                sink_cstr(s, "null");
                return;
            }
            for (i = 0; i < count; i++) {
                sorted[i].key = value->as.object.members[i].key;
                sorted[i].key_len = value->as.object.members[i].key_len;
                sorted[i].value = value->as.object.members[i].value;
            }
            qsort(sorted, count, sizeof(*sorted), compare_members);
        }
        sink_byte(s, '{');
        for (i = 0; i < count; i++) {
            if (i > 0) sink_byte(s, ',');
            sink_string(s, sorted[i].key, sorted[i].key_len);
            sink_byte(s, ':');
            canonical_sink(sorted[i].value, s);
        }
        sink_byte(s, '}');
        free(sorted);
        break;
    }
    }
}

size_t gf5_json_write_canonical(const gf5_json_t *value, char *out,
                                size_t out_size) {
    json_sink_t s;
    s.out = out;
    s.out_size = out_size;
    s.pos = 0;
    canonical_sink(value, &s);
    if (out && out_size > 0) {
        size_t nul = s.pos < out_size ? s.pos : out_size - 1;
        out[nul] = '\0';
    }
    return s.pos;
}

size_t gf5_json_write_string(const char *bytes, size_t len, char *out,
                             size_t out_size) {
    json_sink_t s;
    s.out = out;
    s.out_size = out_size;
    s.pos = 0;
    sink_string(&s, bytes ? bytes : "", len);
    if (out && out_size > 0) {
        size_t nul = s.pos < out_size ? s.pos : out_size - 1;
        out[nul] = '\0';
    }
    return s.pos;
}
