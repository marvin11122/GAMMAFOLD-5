#define _GNU_SOURCE
#include "team_ai.h"

#include <errno.h>
#include <ctype.h>
#include <fcntl.h>
#include <limits.h>
#include <netdb.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define GF5_MAX_HTTP_RESPONSE (16u * 1024u * 1024u)
#define GF5_MAX_HTTP_HEADERS (64u * 1024u)

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

/* ------------------------------------------------------------------------- */
/* Error helper + byte buffer                                                 */
/* ------------------------------------------------------------------------- */

static void set_err(char *err, size_t err_size, const char *fmt, ...) {
    va_list ap;

    if (!err || err_size == 0) {
        return;
    }
    va_start(ap, fmt);
    vsnprintf(err, err_size, fmt, ap);
    va_end(ap);
}

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} bytebuf_t;

static void bb_init(bytebuf_t *b) {
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

static void bb_free(bytebuf_t *b) {
    free(b->data);
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

static int bb_append(bytebuf_t *b, const void *src, size_t n) {
    size_t need;
    size_t ncap;
    char *grown;

    if (n > 0 && src == NULL) {
        return -1;
    }
    if (n > SIZE_MAX - b->len - 1) {
        return -1;
    }
    need = b->len + n + 1;
    if (need > b->cap) {
        ncap = b->cap ? b->cap : 4096;
        while (ncap < need) {
            if (ncap > SIZE_MAX / 2) {
                ncap = need;
                break;
            }
            ncap *= 2;
        }
        grown = (char *)realloc(b->data, ncap);
        if (!grown) {
            return -1;
        }
        b->data = grown;
        b->cap = ncap;
    }
    if (n > 0) {
        memcpy(b->data + b->len, src, n);
    }
    b->len += n;
    b->data[b->len] = '\0';
    return 0;
}

static char *copy_cstr(const char *s) {
    size_t n = strlen(s);
    char *out = (char *)malloc(n + 1);
    if (out) {
        memcpy(out, s, n + 1);
    }
    return out;
}

/* ------------------------------------------------------------------------- */
/* Minimal JSON string decoding (assistant message content)                   */
/* ------------------------------------------------------------------------- */

static int hex_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int append_utf8(char *out, size_t *pos, unsigned cp) {
    if (cp <= 0x7Fu) {
        out[(*pos)++] = (char)cp;
    } else if (cp <= 0x7FFu) {
        out[(*pos)++] = (char)(0xC0u | (cp >> 6));
        out[(*pos)++] = (char)(0x80u | (cp & 0x3Fu));
    } else if (cp <= 0xFFFFu) {
        out[(*pos)++] = (char)(0xE0u | (cp >> 12));
        out[(*pos)++] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        out[(*pos)++] = (char)(0x80u | (cp & 0x3Fu));
    } else if (cp <= 0x10FFFFu) {
        out[(*pos)++] = (char)(0xF0u | (cp >> 18));
        out[(*pos)++] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
        out[(*pos)++] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        out[(*pos)++] = (char)(0x80u | (cp & 0x3Fu));
    } else {
        return -1;
    }
    return 0;
}

/* s points at the first byte after the opening quote. */
static char *decode_json_string(const char *s) {
    size_t cap = strlen(s) + 1;
    size_t pos = 0;
    char *out = (char *)malloc(cap);
    const char *p = s;

    if (!out) {
        return NULL;
    }
    while (*p && *p != '"') {
        unsigned char c = (unsigned char)*p++;

        if (c != '\\') {
            out[pos++] = (char)c;
            continue;
        }
        if (*p == '\0') {
            free(out);
            return NULL;
        }
        switch (*p++) {
        case '"':  out[pos++] = '"';  break;
        case '\\': out[pos++] = '\\'; break;
        case '/':  out[pos++] = '/';  break;
        case 'b':  out[pos++] = '\b'; break;
        case 'f':  out[pos++] = '\f'; break;
        case 'n':  out[pos++] = '\n'; break;
        case 'r':  out[pos++] = '\r'; break;
        case 't':  out[pos++] = '\t'; break;
        case 'u': {
            unsigned cp;
            int h0, h1, h2, h3;

            h0 = hex_value(p[0]);
            h1 = hex_value(p[1]);
            h2 = hex_value(p[2]);
            h3 = hex_value(p[3]);
            if (h0 < 0 || h1 < 0 || h2 < 0 || h3 < 0) {
                free(out);
                return NULL;
            }
            cp = (unsigned)((h0 << 12) | (h1 << 8) | (h2 << 4) | h3);
            p += 4;
            if (cp >= 0xD800u && cp <= 0xDBFFu) {
                int l0, l1, l2, l3;
                unsigned lo = 0;
                int have_pair = 0;

                if (p[0] == '\\' && p[1] == 'u') {
                    l0 = hex_value(p[2]);
                    l1 = hex_value(p[3]);
                    l2 = hex_value(p[4]);
                    l3 = hex_value(p[5]);
                    if (l0 >= 0 && l1 >= 0 && l2 >= 0 && l3 >= 0) {
                        lo = (unsigned)((l0 << 12) | (l1 << 8) | (l2 << 4) | l3);
                        if (lo >= 0xDC00u && lo <= 0xDFFFu) {
                            cp = 0x10000u + ((cp - 0xD800u) << 10) + (lo - 0xDC00u);
                            p += 6;
                            have_pair = 1;
                        }
                    }
                }
                if (!have_pair) {
                    cp = 0xFFFDu;
                }
            } else if (cp >= 0xDC00u && cp <= 0xDFFFu) {
                cp = 0xFFFDu;
            }
            if (append_utf8(out, &pos, cp) != 0) {
                free(out);
                return NULL;
            }
            break;
        }
        default:
            free(out);
            return NULL;
        }
    }
    if (*p != '"') {
        free(out);
        return NULL;
    }
    out[pos] = '\0';
    return out;
}

static char *extract_message_content(const char *body) {
    const char *message = strstr(body, "\"message\"");
    const char *p = message ? message : body;

    for (;;) {
        const char *key = strstr(p, "\"content\"");
        const char *q;

        if (!key) {
            return NULL;
        }
        q = key + 9;
        while (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n') {
            q++;
        }
        if (*q == ':') {
            q++;
            while (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n') {
                q++;
            }
            if (*q == '"') {
                return decode_json_string(q + 1);
            }
            if (strncmp(q, "null", 4) == 0) {
                p = q + 4;
                continue;
            }
            return NULL;
        }
        p = key + 9;
    }
}

/* ------------------------------------------------------------------------- */
/* URL parsing + TCP connect                                                  */
/* ------------------------------------------------------------------------- */

typedef struct {
    char host[256];
    char port[16];
    char host_header[288];
    char request_path[768];
} http_target_t;

static int parse_http_url(const char *url, http_target_t *target,
                          char *err, size_t err_size) {
    const char *authority;
    const char *authority_end;
    const char *path;
    const char *host_start;
    const char *host_end;
    const char *port_start = NULL;
    size_t host_len;
    size_t path_len = 0;
    char *port_end = NULL;
    long port_number = 80;

    if (!url || strncmp(url, "http://", 7) != 0) {
        set_err(err, err_size, "only http:// URLs are supported (default %s)",
                GF5_DEFAULT_LLM_URL);
        return -1;
    }
    authority = url + 7;
    path = strpbrk(authority, "/?#");
    authority_end = path ? path : authority + strlen(authority);
    if (authority == authority_end ||
        memchr(authority, '@', (size_t)(authority_end - authority)) != NULL) {
        set_err(err, err_size, "invalid URL authority: %s", url);
        return -1;
    }
    if (path && *path != '/') {
        set_err(err, err_size, "query strings and fragments are not valid base URLs");
        return -1;
    }

    if (*authority == '[') {
        const char *close = (const char *)memchr(authority, ']', (size_t)(authority_end - authority));
        if (!close) {
            set_err(err, err_size, "unterminated IPv6 host in URL");
            return -1;
        }
        host_start = authority + 1;
        host_end = close;
        if (close + 1 < authority_end) {
            if (close[1] != ':') {
                set_err(err, err_size, "invalid text after IPv6 host");
                return -1;
            }
            port_start = close + 2;
        }
    } else {
        const char *colon = (const char *)memchr(authority, ':',
                                                 (size_t)(authority_end - authority));
        if (colon && memchr(colon + 1, ':', (size_t)(authority_end - colon - 1))) {
            set_err(err, err_size, "IPv6 literals must use bracket notation");
            return -1;
        }
        host_start = authority;
        host_end = colon ? colon : authority_end;
        if (colon) {
            port_start = colon + 1;
        }
    }

    host_len = (size_t)(host_end - host_start);
    if (host_len == 0 || host_len >= sizeof(target->host)) {
        set_err(err, err_size, "invalid host in URL");
        return -1;
    }
    memcpy(target->host, host_start, host_len);
    target->host[host_len] = '\0';

    if (port_start) {
        const char *p;
        if (port_start >= authority_end) {
            set_err(err, err_size, "URL port is empty");
            return -1;
        }
        for (p = port_start; p < authority_end; p++) {
            if (!isdigit((unsigned char)*p)) {
                set_err(err, err_size, "URL port must contain decimal digits only");
                return -1;
            }
        }
        port_number = strtol(port_start, &port_end, 10);
        if (!port_end || port_end != authority_end || port_number < 1 || port_number > 65535) {
            set_err(err, err_size, "URL port is outside 1..65535");
            return -1;
        }
    }
    snprintf(target->port, sizeof(target->port), "%ld", port_number);
    if (*authority == '[') {
        if (snprintf(target->host_header, sizeof(target->host_header),
                     "[%s]:%s", target->host, target->port) >= (int)sizeof(target->host_header)) {
            set_err(err, err_size, "IPv6 host header too long");
            return -1;
        }
    } else if (snprintf(target->host_header, sizeof(target->host_header),
                        "%s:%s", target->host, target->port) >= (int)sizeof(target->host_header)) {
        set_err(err, err_size, "host header too long");
        return -1;
    }

    if (path) {
        const char *end = url + strlen(url);
        const char *trimmed = end;
        const char *p;
        for (p = path; p < end; p++) {
            if ((unsigned char)*p <= 0x20 || *p == '\\' || *p == '?' || *p == '#') {
                set_err(err, err_size, "invalid character in URL base path");
                return -1;
            }
        }
        while (trimmed > path && trimmed[-1] == '/') {
            trimmed--;
        }
        path_len = (size_t)(trimmed - path);
    }
    if (path_len + sizeof("/v1/chat/completions") > sizeof(target->request_path)) {
        set_err(err, err_size, "URL base path is too long");
        return -1;
    }
    if (path_len > 0) {
        memcpy(target->request_path, path, path_len);
    }
    memcpy(target->request_path + path_len, "/v1/chat/completions",
           sizeof("/v1/chat/completions"));
    return 0;
}

static long long monotonic_ms(void) {
    struct timespec ts;

    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (long long)ts.tv_sec * 1000LL + (long long)(ts.tv_nsec / 1000000L);
}

static int set_nonblocking(int fd, char *err, size_t err_size) {
    int flags = fcntl(fd, F_GETFL, 0);

    if (flags < 0) {
        set_err(err, err_size, "fcntl(F_GETFL) failed: %s", strerror(errno));
        return -1;
    }
    if (fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
        set_err(err, err_size, "fcntl(F_SETFL, O_NONBLOCK) failed: %s",
                strerror(errno));
        return -1;
    }
    return 0;
}

static int connect_timeout_ms(void) {
    const char *env = getenv("GF5_LLM_CONNECT_TIMEOUT_MS");
    long v;

    if (!env || !*env) {
        return 10000;
    }
    v = strtol(env, NULL, 10);
    if (v < 100) {
        v = 100;
    }
    if (v > 600000) {
        v = 600000;
    }
    return (int)v;
}

static int connect_target(const http_target_t *target, char *err,
                          size_t err_size) {
    struct addrinfo hints;
    struct addrinfo *res = NULL;
    struct addrinfo *rp;
    int fd = -1;
    int gai;
    int timeout_ms = connect_timeout_ms();
    long long deadline = monotonic_ms() + timeout_ms;
    int last_errno = 0;
    int timed_out = 0;

    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    gai = getaddrinfo(target->host, target->port, &hints, &res);
    if (gai != 0) {
        set_err(err, err_size, "cannot resolve %s:%s: %s",
                target->host, target->port, gai_strerror(gai));
        return -1;
    }
    for (rp = res; rp != NULL; rp = rp->ai_next) {
        int rc;
        int soerr = 0;
        socklen_t soerr_len = sizeof(soerr);

        fd = socket(rp->ai_family, rp->ai_socktype, rp->ai_protocol);
        if (fd < 0) {
            last_errno = errno;
            continue;
        }
        if (set_nonblocking(fd, err, err_size) != 0) {
            last_errno = errno;
            close(fd);
            fd = -1;
            continue;
        }
        rc = connect(fd, rp->ai_addr, rp->ai_addrlen);
        if (rc == 0) {
            break;
        }
        if (errno == EINPROGRESS || errno == EINTR) {
            for (;;) {
                struct pollfd pfd;
                long long rem = deadline - monotonic_ms();
                int pr;

                if (rem <= 0) {
                    timed_out = 1;
                    break;
                }
                pfd.fd = fd;
                pfd.events = POLLOUT;
                pfd.revents = 0;
                pr = poll(&pfd, 1, (int)(rem > INT_MAX ? INT_MAX : rem));
                if (pr < 0) {
                    if (errno == EINTR) {
                        continue;
                    }
                    last_errno = errno;
                    break;
                }
                if (pr == 0) {
                    timed_out = 1;
                    break;
                }
                if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr,
                               &soerr_len) != 0) {
                    last_errno = errno;
                    break;
                }
                if (soerr == 0) {
                    rc = 0;
                    break;
                }
                last_errno = soerr;
                break;
            }
            if (rc == 0) {
                break;
            }
        } else {
            last_errno = errno;
        }
        close(fd);
        fd = -1;
        if (timed_out) {
            break;
        }
    }
    freeaddrinfo(res);
    if (fd < 0) {
        if (timed_out) {
            set_err(err, err_size, "connect to %s:%s timed out after %d ms",
                    target->host, target->port, timeout_ms);
        } else {
            set_err(err, err_size, "cannot connect to %s:%s: %s",
                    target->host, target->port,
                    strerror(last_errno ? last_errno : errno));
        }
    }
    return fd;
}

static int send_all_deadline(int fd, const char *data, size_t len,
                             long long deadline_ms, char *err,
                             size_t err_size) {
    size_t sent = 0;

    while (sent < len) {
        ssize_t n = send(fd, data + sent, len - sent, MSG_NOSIGNAL);

        if (n > 0) {
            sent += (size_t)n;
            continue;
        }
        if (n == 0) {
            set_err(err, err_size, "send returned 0 bytes");
            return -1;
        }
        if (errno == EINTR) {
            continue;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            for (;;) {
                struct pollfd pfd;
                long long rem = deadline_ms - monotonic_ms();
                int pr;

                if (rem <= 0) {
                    set_err(err, err_size, "send timed out");
                    return -1;
                }
                pfd.fd = fd;
                pfd.events = POLLOUT;
                pfd.revents = 0;
                pr = poll(&pfd, 1, (int)(rem > INT_MAX ? INT_MAX : rem));
                if (pr < 0) {
                    if (errno == EINTR) {
                        continue;
                    }
                    set_err(err, err_size, "poll during send failed: %s",
                            strerror(errno));
                    return -1;
                }
                if (pr == 0) {
                    set_err(err, err_size, "send timed out");
                    return -1;
                }
                if (pfd.revents & (POLLERR | POLLNVAL)) {
                    set_err(err, err_size, "socket error while sending");
                    return -1;
                }
                break;
            }
            continue;
        }
        set_err(err, err_size, "send failed: %s", strerror(errno));
        return -1;
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* HTTP response parsing                                                      */
/* ------------------------------------------------------------------------- */

static void parse_headers(const char *headers, size_t header_len,
                          int *status_out, long long *content_length_out,
                          int *chunked_out) {
    const char *p = headers;
    const char *end = headers + header_len;
    int first = 1;

    *status_out = 0;
    *content_length_out = -1;
    *chunked_out = 0;
    if (header_len >= 4) {
        end -= 4;
    }
    while (p < end) {
        const char *eol = (const char *)memmem(p, (size_t)(end - p), "\r\n", 2);
        size_t line_len = eol ? (size_t)(eol - p) : (size_t)(end - p);

        if (first) {
            const char *sp = (const char *)memchr(p, ' ', line_len);
            if (sp && sp + 1 < p + line_len) {
                *status_out = atoi(sp + 1);
            }
            first = 0;
        } else if (line_len >= 15 && strncasecmp(p, "Content-Length:", 15) == 0) {
            const char *v = p + 15;
            const char *line_end = p + line_len;
            long long parsed = 0;
            int digits = 0;
            while (v < line_end && (*v == ' ' || *v == '\t')) {
                v++;
            }
            while (v < line_end && *v >= '0' && *v <= '9') {
                if (parsed <= (long long)GF5_MAX_HTTP_RESPONSE) {
                    parsed = parsed * 10 + (*v - '0');
                }
                digits++;
                v++;
            }
            while (v < line_end && (*v == ' ' || *v == '\t')) {
                v++;
            }
            if (digits == 0 || v != line_end) {
                *content_length_out = -2;
            } else {
                *content_length_out = parsed;
            }
        } else if (line_len >= 18 && strncasecmp(p, "Transfer-Encoding:", 18) == 0) {
            const char *v = p + 18;
            const char *line_end = p + line_len;
            while (v < line_end && (*v == ' ' || *v == '\t')) {
                v++;
            }
            if (memmem(v, (size_t)(line_end - v), "chunked", 7) != NULL) {
                *chunked_out = 1;
            }
        }
        if (!eol) {
            break;
        }
        p = eol + 2;
    }
}

static int response_done(const bytebuf_t *buf) {
    const char *sep = (const char *)memmem(buf->data, buf->len, "\r\n\r\n", 4);
    size_t header_len;
    int status;
    long long content_length;
    int chunked;

    if (!sep) {
        return 0;
    }
    header_len = (size_t)(sep - buf->data) + 4;
    parse_headers(buf->data, header_len, &status, &content_length, &chunked);
    (void)status;
    if (content_length == -2) {
        return 1;
    }
    if (chunked) {
        if (buf->len >= header_len + 5) {
            const char *tail = buf->data + buf->len - 5;
            if (memcmp(tail, "0\r\n\r\n", 5) == 0) {
                return 1;
            }
        }
        return 0;
    }
    if (content_length >= 0 && buf->len >= header_len + (size_t)content_length) {
        return 1;
    }
    return 0;
}

static int decode_chunked(const char *body, size_t len, bytebuf_t *out) {
    size_t pos = 0;
    int terminated = 0;

    while (pos < len) {
        size_t line_end = pos;
        size_t i;
        unsigned long long size = 0;
        int digits = 0;

        while (line_end + 1 < len &&
               !(body[line_end] == '\r' && body[line_end + 1] == '\n')) {
            line_end++;
        }
        if (line_end + 1 >= len) {
            return -1;
        }
        i = pos;
        while (i < line_end) {
            char c = body[i];
            unsigned d;

            if (c >= '0' && c <= '9') {
                d = (unsigned)(c - '0');
            } else if (c >= 'a' && c <= 'f') {
                d = (unsigned)(c - 'a' + 10);
            } else if (c >= 'A' && c <= 'F') {
                d = (unsigned)(c - 'A' + 10);
            } else {
                break;
            }
            if (size > (SIZE_MAX - d) / 16u) {
                return -1;
            }
            size = size * 16u + d;
            digits++;
            i++;
        }
        if (!digits) {
            return -1;
        }
        pos = line_end + 2;
        if (size == 0) {
            terminated = 1;
            break;
        }
        if (size > (unsigned long long)(len - pos)) {
            return -1;
        }
        if (bb_append(out, body + pos, (size_t)size) != 0) {
            return -1;
        }
        pos += (size_t)size;
        if (pos + 1 < len && body[pos] == '\r' && body[pos + 1] == '\n') {
            pos += 2;
        } else if (pos < len && body[pos] == '\n') {
            pos += 1;
        } else {
            return -1;
        }
    }
    return terminated ? 0 : -1;
}

/* ------------------------------------------------------------------------- */
/* Public llama.cpp client                                                    */
/* ------------------------------------------------------------------------- */

static long response_timeout_sec(void) {
    const char *timeout_env = getenv("GF5_LLM_TIMEOUT");
    long timeout_sec = 300;

    if (timeout_env && *timeout_env) {
        long v = strtol(timeout_env, NULL, 10);
        if (v > 0) {
            timeout_sec = v > 3600 ? 3600 : v;
        }
    }
    return timeout_sec;
}

static char *llm_post_json(const char *url, const char *body, size_t body_len,
                           int raw_json, char *err, size_t err_size) {
    http_target_t target;
    char *result = NULL;
    char req_headers[1024];
    bytebuf_t resp;
    bytebuf_t payload;
    int payload_init = 0;
    int fd = -1;
    int header_n;
    int status = 0;
    int chunked = 0;
    long long content_length = -1;
    long timeout_sec = response_timeout_sec();
    long long deadline;
    const char *sep;
    size_t header_len;

    if (err && err_size > 0) {
        err[0] = '\0';
    }
    bb_init(&resp);
    bb_init(&payload);

    if (parse_http_url(url ? url : GF5_DEFAULT_LLM_URL, &target,
                       err, err_size) != 0) {
        return NULL;
    }

    fd = connect_target(&target, err, err_size);
    if (fd < 0) {
        return NULL;
    }
    deadline = monotonic_ms() + timeout_sec * 1000LL;

    header_n = snprintf(req_headers, sizeof(req_headers),
                        "POST %s HTTP/1.1\r\n"
                        "Host: %s\r\n"
                        "Content-Type: application/json\r\n"
                        "Accept: application/json\r\n"
                        "Content-Length: %zu\r\n"
                        "Connection: close\r\n"
                        "\r\n",
                        target.request_path, target.host_header, body_len);
    if (header_n <= 0 || (size_t)header_n >= sizeof(req_headers)) {
        set_err(err, err_size, "request headers too long");
        goto cleanup;
    }
    if (send_all_deadline(fd, req_headers, (size_t)header_n, deadline,
                          err, err_size) != 0 ||
        send_all_deadline(fd, body, body_len, deadline, err, err_size) != 0) {
        goto cleanup;
    }

    for (;;) {
        char chunk[8192];
        ssize_t n = recv(fd, chunk, sizeof(chunk), 0);

        if (n > 0) {
            const char *header_end;
            if ((size_t)n > GF5_MAX_HTTP_RESPONSE - resp.len) {
                set_err(err, err_size, "HTTP response exceeds %u-byte limit",
                        (unsigned)GF5_MAX_HTTP_RESPONSE);
                goto cleanup;
            }
            if (bb_append(&resp, chunk, (size_t)n) != 0) {
                set_err(err, err_size, "out of memory while reading response");
                goto cleanup;
            }
            header_end = (const char *)memmem(resp.data, resp.len,
                                               "\r\n\r\n", 4);
            if (!header_end && resp.len > GF5_MAX_HTTP_HEADERS) {
                set_err(err, err_size, "HTTP response headers exceed %u-byte limit",
                        (unsigned)GF5_MAX_HTTP_HEADERS);
                goto cleanup;
            }
            if (header_end &&
                (size_t)(header_end - resp.data) + 4 > GF5_MAX_HTTP_HEADERS) {
                set_err(err, err_size, "HTTP response headers exceed %u-byte limit",
                        (unsigned)GF5_MAX_HTTP_HEADERS);
                goto cleanup;
            }
            if (response_done(&resp)) {
                break;
            }
        } else if (n == 0) {
            break;
        } else if (errno == EINTR) {
            continue;
        } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
            struct pollfd pfd;
            long long rem = deadline - monotonic_ms();
            int pr;

            if (rem <= 0) {
                set_err(err, err_size,
                        "llama.cpp response timed out after %ld seconds",
                        timeout_sec);
                goto cleanup;
            }
            pfd.fd = fd;
            pfd.events = POLLIN;
            pfd.revents = 0;
            pr = poll(&pfd, 1, (int)(rem > INT_MAX ? INT_MAX : rem));
            if (pr < 0) {
                if (errno == EINTR) {
                    continue;
                }
                set_err(err, err_size, "poll during recv failed: %s",
                        strerror(errno));
                goto cleanup;
            }
            if (pr == 0) {
                set_err(err, err_size,
                        "llama.cpp response timed out after %ld seconds",
                        timeout_sec);
                goto cleanup;
            }
            if (pfd.revents & POLLNVAL) {
                set_err(err, err_size, "invalid socket while reading response");
                goto cleanup;
            }
            continue;
        } else {
            set_err(err, err_size, "recv from llama.cpp failed: %s",
                    strerror(errno));
            goto cleanup;
        }
    }
    close(fd);
    fd = -1;

    if (resp.len == 0) {
        set_err(err, err_size, "empty response from llama.cpp at %s",
                url ? url : GF5_DEFAULT_LLM_URL);
        goto cleanup;
    }
    sep = (const char *)memmem(resp.data, resp.len, "\r\n\r\n", 4);
    if (!sep) {
        set_err(err, err_size, "malformed HTTP response (no header end)");
        goto cleanup;
    }
    header_len = (size_t)(sep - resp.data) + 4;
    parse_headers(resp.data, header_len, &status, &content_length, &chunked);
    if (content_length == -2) {
        set_err(err, err_size, "invalid HTTP Content-Length");
        goto cleanup;
    }
    if (content_length > (long long)GF5_MAX_HTTP_RESPONSE) {
        set_err(err, err_size, "HTTP Content-Length exceeds %u-byte limit",
                (unsigned)GF5_MAX_HTTP_RESPONSE);
        goto cleanup;
    }
    payload_init = 1;
    if (chunked) {
        if (decode_chunked(resp.data + header_len, resp.len - header_len,
                           &payload) != 0) {
            set_err(err, err_size, "invalid chunked HTTP response body");
            goto cleanup;
        }
    } else if (bb_append(&payload, resp.data + header_len,
                         resp.len - header_len) != 0) {
        set_err(err, err_size, "out of memory while decoding HTTP body");
        goto cleanup;
    }

    if (!chunked && content_length >= 0 &&
        (unsigned long long)content_length != (unsigned long long)payload.len) {
        set_err(err, err_size,
                "truncated HTTP response: expected %lld body bytes, received %zu",
                content_length, payload.len);
        goto cleanup;
    }
    if (status != 200) {
        set_err(err, err_size, "llama.cpp returned HTTP %d: %.400s",
                status, payload.data ? payload.data : "");
        goto cleanup;
    }
    if (raw_json) {
        result = copy_cstr(payload.data ? payload.data : "");
        if (!result) {
            set_err(err, err_size, "out of memory");
        }
    } else {
        result = extract_message_content(payload.data ? payload.data : "");
        if (!result) {
            set_err(err, err_size,
                    "no assistant content in llama.cpp response: %.400s",
                    payload.data ? payload.data : "");
        }
    }

cleanup:
    if (fd >= 0) {
        close(fd);
    }
    if (payload_init) {
        bb_free(&payload);
    }
    bb_free(&resp);
    return result;
}

char *gf5_llm_ask_raw(const char *url, const char *model,
                      const char *system_prompt, const char *user_prompt,
                      int max_tokens, double temperature, int raw_json,
                      char *err, size_t err_size) {
    char *body;
    char *result;
    size_t body_len;

    if (err && err_size > 0) {
        err[0] = '\0';
    }
    body_len = gf5_format_chat_json_raw(system_prompt, user_prompt, model,
                                        max_tokens, temperature, NULL, 0);
    if (body_len == 0) {
        set_err(err, err_size, "cannot build raw chat request payload");
        return NULL;
    }
    body = (char *)malloc(body_len + 1);
    if (!body) {
        set_err(err, err_size, "out of memory while building payload");
        return NULL;
    }
    gf5_format_chat_json_raw(system_prompt, user_prompt, model, max_tokens,
                             temperature, body, body_len + 1);
    result = llm_post_json(url, body, body_len, raw_json, err, err_size);
    free(body);
    return result;
}

char *gf5_llm_ask(const char *url, const char *model, const char *agent_id,
                  const char *prompt, int team_mode, int verbose,
                  int max_tokens, double temperature, int raw_json,
                  char *err, size_t err_size) {
    char *body;
    char *result;
    size_t body_len;

    if (err && err_size > 0) {
        err[0] = '\0';
    }
    body_len = gf5_format_chat_json(agent_id, prompt, team_mode, verbose,
                                    model, max_tokens, temperature, NULL, 0);
    if (body_len == 0) {
        set_err(err, err_size, "cannot build chat request payload");
        return NULL;
    }
    body = (char *)malloc(body_len + 1);
    if (!body) {
        set_err(err, err_size, "out of memory while building payload");
        return NULL;
    }
    gf5_format_chat_json(agent_id, prompt, team_mode, verbose,
                         model, max_tokens, temperature, body, body_len + 1);
    result = llm_post_json(url, body, body_len, raw_json, err, err_size);
    free(body);
    return result;
}

int gf5_llm_ask_buf(const char *url, const char *model, const char *agent_id,
                    const char *prompt, int team_mode, int verbose,
                    int max_tokens, double temperature, int raw_json,
                    char *out, size_t out_size, size_t *out_len,
                    char *err, size_t err_size) {
    char *result;
    size_t len;

    if (err && err_size > 0) {
        err[0] = '\0';
    }
    result = gf5_llm_ask(url, model, agent_id, prompt, team_mode, verbose,
                         max_tokens, temperature, raw_json, err, err_size);
    if (!result) {
        return -1;
    }
    len = strlen(result);
    if (out_len) {
        *out_len = len;
    }
    if (!out || out_size == 0) {
        set_err(err, err_size, "output buffer missing");
        free(result);
        return -1;
    }
    if (len + 1 > out_size) {
        set_err(err, err_size,
                "output buffer too small (%zu bytes needed, %zu available)",
                len + 1, out_size);
        free(result);
        return -1;
    }
    memcpy(out, result, len + 1);
    free(result);
    return 0;
}
