#include "team_ai.h"
#include "gf5_json.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#ifndef GF5_PATH_MAX
#define GF5_PATH_MAX 4096
#endif

#define GF5_REQUEST_MAX_BYTES (64u * 1024u)
#define GF5_SUMMARY_MAX 4096u
#define GF5_WARNINGS_MAX 32u
#define GF5_WARNING_MAX 512u
#define GF5_FILES_MAX 256u
#define GF5_FILE_NAME_MAX 255u
#define GF5_TOTAL_CONTENT_MAX (1024u * 1024u)
#define GF5_MODEL_PROMPT_MAX (128u * 1024u)
#define GF5_MANIFEST_MAX_BYTES (1024u * 1024u)
#define GF5_JOURNAL_MAX_BYTES (4u * 1024u * 1024u)
#define GF5_JOURNAL_LINE_MAX 4096u

/* ------------------------------------------------------------------------- */
/* String buffer                                                              */
/* ------------------------------------------------------------------------- */

typedef struct {
    char *data;
    size_t len;
    size_t cap;
    int oom;
} orbuf_t;

static void ob_init(orbuf_t *b) {
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
    b->oom = 0;
}

static void ob_free(orbuf_t *b) {
    free(b->data);
    ob_init(b);
}

static int ob_reserve(orbuf_t *b, size_t extra) {
    size_t need;
    size_t ncap;
    char *grown;

    if (b->oom) {
        return -1;
    }
    if (extra > SIZE_MAX - b->len - 1) {
        b->oom = 1;
        return -1;
    }
    need = b->len + extra + 1;
    if (need <= b->cap) {
        return 0;
    }
    ncap = b->cap ? b->cap : 256;
    while (ncap < need) {
        if (ncap > SIZE_MAX / 2) {
            ncap = need;
            break;
        }
        ncap *= 2;
    }
    grown = (char *)realloc(b->data, ncap);
    if (!grown) {
        b->oom = 1;
        return -1;
    }
    b->data = grown;
    b->cap = ncap;
    return 0;
}

static void ob_append_n(orbuf_t *b, const char *s, size_t n) {
    if (ob_reserve(b, n) != 0) {
        return;
    }
    if (n > 0) {
        memcpy(b->data + b->len, s, n);
    }
    b->len += n;
    b->data[b->len] = '\0';
}

static void ob_append(orbuf_t *b, const char *s) {
    ob_append_n(b, s, strlen(s));
}

static void ob_append_c(orbuf_t *b, char c) {
    ob_append_n(b, &c, 1);
}

static void ob_append_fmt(orbuf_t *b, const char *fmt, ...) {
    char tmp[256];
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n < 0) {
        b->oom = 1;
        return;
    }
    if ((size_t)n < sizeof(tmp)) {
        ob_append_n(b, tmp, (size_t)n);
        return;
    }
    {
        char *big = (char *)malloc((size_t)n + 1);
        if (!big) {
            b->oom = 1;
            return;
        }
        va_start(ap, fmt);
        vsnprintf(big, (size_t)n + 1, fmt, ap);
        va_end(ap);
        ob_append_n(b, big, (size_t)n);
        free(big);
    }
}

static void ob_json_string_n(orbuf_t *b, const char *bytes, size_t len) {
    size_t i;

    ob_append_c(b, '"');
    for (i = 0; i < len; i++) {
        unsigned char c = (unsigned char)bytes[i];
        switch (c) {
        case '"':  ob_append(b, "\\\""); break;
        case '\\': ob_append(b, "\\\\"); break;
        case '\b': ob_append(b, "\\b"); break;
        case '\f': ob_append(b, "\\f"); break;
        case '\n': ob_append(b, "\\n"); break;
        case '\r': ob_append(b, "\\r"); break;
        case '\t': ob_append(b, "\\t"); break;
        default:
            if (c < 0x20u) {
                ob_append_fmt(b, "\\u%04x", (unsigned)c);
            } else {
                ob_append_c(b, (char)c);
            }
            break;
        }
    }
    ob_append_c(b, '"');
}

static void ob_json_string(orbuf_t *b, const char *s) {
    ob_json_string_n(b, s ? s : "", s ? strlen(s) : 0);
}

static size_t ob_emit(const orbuf_t *b, char *out, size_t out_size) {
    if (out && out_size > 0) {
        size_t n = b->len;
        if (n > out_size - 1) {
            n = out_size - 1;
        }
        if (n > 0 && b->data) {
            memcpy(out, b->data, n);
        }
        out[n] = '\0';
    }
    return b->len;
}

static int failf(char *err, size_t err_size, const char *fmt, ...) {
    va_list ap;

    if (err && err_size > 0) {
        va_start(ap, fmt);
        vsnprintf(err, err_size, fmt, ap);
        va_end(ap);
    }
    return -1;
}

/* ------------------------------------------------------------------------- */
/* Stage registry                                                             */
/* ------------------------------------------------------------------------- */

typedef struct {
    const char *stage_id;
    const char *name;
    const char *owner_agent_id;
    const char *objective;
    const char *acceptance;
} stage_spec_t;

static const stage_spec_t gf5_stages[GF5_TEAM_STAGE_COUNT] = {
    {
        "product_owner",
        "Product Owner",
        "architect",
        "Normalize the user request into requirements, constraints and acceptance criteria.",
        "Payload object contains requirements, constraints and acceptance_criteria arrays."
    },
    {
        "architect",
        "Architect",
        "architect",
        "Define component boundaries, data flow and an implementation plan.",
        "Payload object contains components, data_flow and plan."
    },
    {
        "designer",
        "Designer",
        "designer",
        "Define the interaction and visual contract only where relevant.",
        "Payload object contains a visual_contract object and a relevant boolean."
    },
    {
        "developer",
        "Developer",
        "engineer",
        "Produce the implementation artifacts as a files array.",
        "Payload object contains files with safe relative names, non-empty content and index.html. Total content at most 1048576 bytes."
    },
    {
        "qa_specialist",
        "QA Specialist",
        "minimalist",
        "Inspect the developer artifact and return a QA verdict; deterministic checks run outside the model.",
        "Envelope is a valid artifact; deterministic QA validates the developer payload and its verdict is authoritative."
    }
};

/* ------------------------------------------------------------------------- */
/* Filesystem helpers                                                         */
/* ------------------------------------------------------------------------- */

static int path_join(char *dst, size_t cap, const char *a, const char *b) {
    int n;

    if (!a || !b || !*a || !*b) {
        return -1;
    }
    n = snprintf(dst, cap, "%s/%s", a, b);
    if (n <= 0 || (size_t)n >= cap) {
        return -1;
    }
    return 0;
}

static int mkdir_p(const char *path, char *err, size_t err_size) {
    char tmp[GF5_PATH_MAX];
    size_t len;
    char *p;

    if (!path || !*path) {
        return failf(err, err_size, "empty directory path");
    }
    len = strlen(path);
    if (len >= sizeof(tmp)) {
        return failf(err, err_size, "directory path too long");
    }
    memcpy(tmp, path, len + 1);
    while (len > 1 && tmp[len - 1] == '/') {
        tmp[--len] = '\0';
    }
    p = tmp + (tmp[0] == '/' ? 1 : 0);
    for (; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            if (tmp[0] != '\0' && mkdir(tmp, 0700) != 0 && errno != EEXIST) {
                return failf(err, err_size, "cannot create directory %s: %s",
                              tmp, strerror(errno));
            }
            *p = '/';
        }
    }
    if (mkdir(tmp, 0700) != 0 && errno != EEXIST) {
        return failf(err, err_size, "cannot create directory %s: %s",
                      tmp, strerror(errno));
    }
    return 0;
}

static int file_exists(const char *path) {
    struct stat st;
    return stat(path, &st) == 0;
}

static int read_file_bounded(const char *path, size_t max, char **out,
                             size_t *out_len, char *err, size_t err_size) {
    int fd;
    struct stat st;
    orbuf_t b;
    char chunk[8192];

    *out = NULL;
    *out_len = 0;
    fd = open(path, O_RDONLY);
    if (fd < 0) {
        return failf(err, err_size, "cannot open %s: %s", path,
                      strerror(errno));
    }
    if (fstat(fd, &st) != 0) {
        int e = errno;
        close(fd);
        return failf(err, err_size, "cannot stat %s: %s", path, strerror(e));
    }
    if (S_ISDIR(st.st_mode)) {
        close(fd);
        return failf(err, err_size, "%s is a directory", path);
    }
    ob_init(&b);
    for (;;) {
        ssize_t n = read(fd, chunk, sizeof(chunk));
        if (n > 0) {
            if ((size_t)n > max - b.len) {
                close(fd);
                ob_free(&b);
                return failf(err, err_size, "%s exceeds %zu-byte limit",
                              path, max);
            }
            ob_append_n(&b, chunk, (size_t)n);
            if (b.oom) {
                close(fd);
                ob_free(&b);
                return failf(err, err_size, "out of memory reading %s", path);
            }
        } else if (n == 0) {
            break;
        } else if (errno == EINTR) {
            continue;
        } else {
            int e = errno;
            close(fd);
            ob_free(&b);
            return failf(err, err_size, "read %s failed: %s", path,
                          strerror(e));
        }
    }
    close(fd);
    if (!b.data) {
        b.data = (char *)malloc(1);
        if (!b.data) {
            return failf(err, err_size, "out of memory reading %s", path);
        }
        b.data[0] = '\0';
    }
    *out = b.data;
    *out_len = b.len;
    return 0;
}

static int write_file_atomic(const char *path, const char *data, size_t len,
                             char *err, size_t err_size) {
    char tmp[GF5_PATH_MAX + 64];
    int fd;
    size_t off = 0;
    int n;

    n = snprintf(tmp, sizeof(tmp), "%s.tmp.%ld", path, (long)getpid());
    if (n <= 0 || (size_t)n >= sizeof(tmp)) {
        return failf(err, err_size, "temporary path too long for %s", path);
    }
    fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) {
        return failf(err, err_size, "cannot create %s: %s", tmp,
                      strerror(errno));
    }
    while (off < len) {
        ssize_t w = write(fd, data + off, len - off);
        if (w > 0) {
            off += (size_t)w;
        } else if (w < 0 && errno == EINTR) {
            continue;
        } else {
            int e = errno;
            close(fd);
            unlink(tmp);
            return failf(err, err_size, "write %s failed: %s", tmp,
                          strerror(e));
        }
    }
    if (fsync(fd) != 0 && errno != EINVAL) {
        int e = errno;
        close(fd);
        unlink(tmp);
        return failf(err, err_size, "fsync %s failed: %s", tmp, strerror(e));
    }
    if (close(fd) != 0) {
        int e = errno;
        unlink(tmp);
        return failf(err, err_size, "close %s failed: %s", tmp, strerror(e));
    }
    if (rename(tmp, path) != 0) {
        int e = errno;
        unlink(tmp);
        return failf(err, err_size, "rename %s -> %s failed: %s",
                      tmp, path, strerror(e));
    }
    return 0;
}

static int append_file(const char *path, const char *data, size_t len,
                       char *err, size_t err_size) {
    int fd;
    size_t off = 0;

    fd = open(path, O_WRONLY | O_CREAT | O_APPEND, 0600);
    if (fd < 0) {
        return failf(err, err_size, "cannot open journal %s: %s", path,
                      strerror(errno));
    }
    while (off < len) {
        ssize_t w = write(fd, data + off, len - off);
        if (w > 0) {
            off += (size_t)w;
        } else if (w < 0 && errno == EINTR) {
            continue;
        } else {
            int e = errno;
            close(fd);
            return failf(err, err_size, "journal write %s failed: %s", path,
                          strerror(e));
        }
    }
    if (close(fd) != 0) {
        return failf(err, err_size, "journal close %s failed: %s", path,
                      strerror(errno));
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Hashing / digests                                                          */
/* ------------------------------------------------------------------------- */

static uint64_t hash_bytes(const char *data, size_t len) {
    return gf5_mix64(gf5_fnv1a64((const uint8_t *)data, len));
}

static void digest_to_hex(uint64_t h, char out[19]) {
    snprintf(out, 19, "0x%016llx", (unsigned long long)h);
}

static int parse_digest_hex(const char *s, uint64_t *out) {
    size_t i;
    char *end = NULL;
    unsigned long long v;

    if (!s || strlen(s) != 18 || s[0] != '0' || s[1] != 'x') {
        return -1;
    }
    for (i = 2; i < 18; i++) {
        char c = s[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
              (c >= 'A' && c <= 'F'))) {
            return -1;
        }
    }
    errno = 0;
    v = strtoull(s + 2, &end, 16);
    if (errno == ERANGE || end == NULL || *end != '\0') {
        return -1;
    }
    *out = (uint64_t)v;
    return 0;
}

static int validate_run_id(const char *id) {
    size_t i;
    size_t len;

    if (!id) {
        return -1;
    }
    len = strlen(id);
    if (len == 0 || len > 64 || strcmp(id, ".") == 0 ||
        strcmp(id, "..") == 0) {
        return -1;
    }
    for (i = 0; i < len; i++) {
        char c = id[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.')) {
            return -1;
        }
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Run manifest                                                               */
/* ------------------------------------------------------------------------- */

typedef struct {
    char run_id[80];
    char request_digest[32];
    char provider[32];
    char status[32];
    int completed_stages;
    char last_output_digest[32];
    char *request;
} manifest_t;

static void manifest_init(manifest_t *m, const char *run_id, const char *request,
                          const char *provider) {
    memset(m, 0, sizeof(*m));
    snprintf(m->run_id, sizeof(m->run_id), "%s", run_id);
    snprintf(m->provider, sizeof(m->provider), "%s", provider);
    snprintf(m->status, sizeof(m->status), "running");
    m->completed_stages = 0;
    m->last_output_digest[0] = '\0';
    m->request = (char *)malloc(strlen(request) + 1);
    if (m->request) {
        strcpy(m->request, request);
        digest_to_hex(hash_bytes(request, strlen(request)), m->request_digest);
    }
}

static void manifest_free(manifest_t *m) {
    free(m->request);
    m->request = NULL;
}

static int manifest_status_allowed(const char *s) {
    return strcmp(s, "running") == 0 || strcmp(s, "pass") == 0 ||
           strcmp(s, "needs_revision") == 0 || strcmp(s, "fail") == 0 ||
           strcmp(s, "failed") == 0;
}

static int write_manifest(const char *root_dir, const manifest_t *m,
                          char *err, size_t err_size) {
    char path[GF5_PATH_MAX];
    orbuf_t b;
    int join_ok;

    if (!m->request || !m->request_digest[0]) {
        return failf(err, err_size, "manifest is not initialized");
    }
    join_ok = path_join(path, sizeof(path), root_dir, "manifest.json");
    if (join_ok != 0) {
        return failf(err, err_size, "manifest path too long");
    }
    ob_init(&b);
    ob_append(&b, "{\n  \"schema_version\": 1,\n  \"run_id\": ");
    ob_json_string(&b, m->run_id);
    ob_append(&b, ",\n  \"request\": ");
    ob_json_string(&b, m->request);
    ob_append(&b, ",\n  \"request_digest\": ");
    ob_json_string(&b, m->request_digest);
    ob_append(&b, ",\n  \"provider\": ");
    ob_json_string(&b, m->provider);
    ob_append(&b, ",\n  \"status\": ");
    ob_json_string(&b, m->status);
    ob_append_fmt(&b, ",\n  \"completed_stages\": %d", m->completed_stages);
    ob_append(&b, ",\n  \"last_output_digest\": ");
    ob_json_string(&b, m->last_output_digest);
    ob_append_fmt(&b, ",\n  \"updated_at\": %lld\n}\n",
                  (long long)time(NULL));
    if (b.oom) {
        ob_free(&b);
        return failf(err, err_size, "out of memory building manifest");
    }
    if (write_file_atomic(path, b.data, b.len, err, err_size) != 0) {
        ob_free(&b);
        return -1;
    }
    ob_free(&b);
    return 0;
}

static int manifest_get_string(const gf5_json_t *root, const char *key,
                               char *dst, size_t dst_size, char *err,
                               size_t err_size) {
    const gf5_json_t *v = gf5_json_object_get(root, key);
    const char *s = NULL;
    size_t len = 0;

    if (!v || !gf5_json_is_string(v)) {
        return failf(err, err_size, "manifest field %s must be a string", key);
    }
    s = gf5_json_string(v, &len);
    if (!s || len >= dst_size || memchr(s, '\0', len) != NULL) {
        return failf(err, err_size, "manifest field %s is invalid or too long", key);
    }
    memcpy(dst, s, len);
    dst[len] = '\0';
    return 0;
}

static int manifest_parse_file(const char *path, manifest_t *m,
                               char *err, size_t err_size) {
    char *text = NULL;
    size_t text_len = 0;
    gf5_json_t *root = NULL;
    char jerr[256];
    const gf5_json_t *v;
    long long schema;
    long long completed;
    size_t req_len = 0;
    const char *req;
    size_t i;
    int rc = -1;

    memset(m, 0, sizeof(*m));
    if (read_file_bounded(path, GF5_MANIFEST_MAX_BYTES, &text, &text_len,
                          err, err_size) != 0) {
        return -1;
    }
    if (gf5_json_parse(text, text_len, &root, jerr, sizeof(jerr)) != 0) {
        failf(err, err_size, "manifest is not valid JSON: %s", jerr);
        goto cleanup;
    }
    if (!gf5_json_is_object(root)) {
        failf(err, err_size, "manifest root must be an object");
        goto cleanup;
    }
    for (i = 0; i < gf5_json_object_count(root); i++) {
        size_t klen = 0;
        const char *key = gf5_json_object_key_at(root, i, &klen);
        if (!((klen == 14 && memcmp(key, "schema_version", 14) == 0) ||
              (klen == 6 && memcmp(key, "run_id", 6) == 0) ||
              (klen == 7 && memcmp(key, "request", 7) == 0) ||
              (klen == 14 && memcmp(key, "request_digest", 14) == 0) ||
              (klen == 8 && memcmp(key, "provider", 8) == 0) ||
              (klen == 6 && memcmp(key, "status", 6) == 0) ||
              (klen == 16 && memcmp(key, "completed_stages", 16) == 0) ||
              (klen == 18 && memcmp(key, "last_output_digest", 18) == 0) ||
              (klen == 10 && memcmp(key, "updated_at", 10) == 0))) {
            failf(err, err_size, "manifest has unknown field");
            goto cleanup;
        }
    }
    v = gf5_json_object_get(root, "schema_version");
    if (!v || gf5_json_int64(v, &schema) != 0 || schema != 1) {
        failf(err, err_size, "manifest schema_version must be 1");
        goto cleanup;
    }
    if (manifest_get_string(root, "run_id", m->run_id, sizeof(m->run_id),
                            err, err_size) != 0 ||
        manifest_get_string(root, "provider", m->provider, sizeof(m->provider),
                            err, err_size) != 0 ||
        manifest_get_string(root, "status", m->status, sizeof(m->status),
                            err, err_size) != 0 ||
        manifest_get_string(root, "request_digest", m->request_digest,
                            sizeof(m->request_digest), err, err_size) != 0 ||
        manifest_get_string(root, "last_output_digest", m->last_output_digest,
                            sizeof(m->last_output_digest), err, err_size) != 0) {
        goto cleanup;
    }
    v = gf5_json_object_get(root, "request");
    if (!v || !gf5_json_is_string(v)) {
        failf(err, err_size, "manifest field request must be a string");
        goto cleanup;
    }
    req = gf5_json_string(v, &req_len);
    if (!req || req_len > GF5_REQUEST_MAX_BYTES ||
        memchr(req, '\0', req_len) != NULL) {
        failf(err, err_size, "manifest request is invalid");
        goto cleanup;
    }
    m->request = (char *)malloc(req_len + 1);
    if (!m->request) {
        failf(err, err_size, "out of memory parsing manifest");
        goto cleanup;
    }
    memcpy(m->request, req, req_len);
    m->request[req_len] = '\0';
    v = gf5_json_object_get(root, "completed_stages");
    if (!v || gf5_json_int64(v, &completed) != 0 || completed < 0 ||
        completed > (long long)GF5_TEAM_STAGE_COUNT) {
        failf(err, err_size, "manifest completed_stages is invalid");
        goto cleanup;
    }
    m->completed_stages = (int)completed;
    v = gf5_json_object_get(root, "updated_at");
    if (!v || !gf5_json_is_number(v)) {
        failf(err, err_size, "manifest updated_at must be a number");
        goto cleanup;
    }
    if (!manifest_status_allowed(m->status)) {
        failf(err, err_size, "manifest status is invalid: %s", m->status);
        goto cleanup;
    }
    if (strcmp(m->provider, "mock") != 0 && strcmp(m->provider, "llama") != 0) {
        failf(err, err_size, "manifest provider is invalid: %s", m->provider);
        goto cleanup;
    }
    if (validate_run_id(m->run_id) != 0) {
        failf(err, err_size, "manifest run_id is invalid");
        goto cleanup;
    }
    {
        uint64_t digest = 0;
        char computed[19];
        if (parse_digest_hex(m->request_digest, &digest) != 0) {
            failf(err, err_size, "manifest request_digest is invalid");
            goto cleanup;
        }
        digest_to_hex(hash_bytes(m->request, req_len), computed);
        if (strcasecmp(computed, m->request_digest) != 0) {
            failf(err, err_size, "manifest request_digest mismatch");
            goto cleanup;
        }
    }
    if (m->completed_stages == 0) {
        if (m->last_output_digest[0] != '\0') {
            failf(err, err_size, "manifest with 0 completed stages has a digest");
            goto cleanup;
        }
    } else {
        uint64_t dummy = 0;
        if (parse_digest_hex(m->last_output_digest, &dummy) != 0) {
            failf(err, err_size, "manifest last_output_digest is invalid");
            goto cleanup;
        }
    }
    rc = 0;

cleanup:
    gf5_json_free(root);
    free(text);
    if (rc != 0) {
        free(m->request);
        memset(m, 0, sizeof(*m));
    }
    return rc;
}

/* ------------------------------------------------------------------------- */
/* Digest computation                                                         */
/* ------------------------------------------------------------------------- */

typedef struct {
    char run_id[80];
    char stage_id[32];
    char status[32];
    char summary[GF5_SUMMARY_MAX + 1];
    const gf5_json_t *payload;
    const gf5_json_t *warnings;
    uint64_t input_digest;
    uint64_t output_digest;
    int has_digests;
} artifact_t;

static int compute_input_digest(const char *run_id, const char *stage_id,
                                const char *request, const char *prior_digest,
                                uint64_t *out, char *err, size_t err_size) {
    orbuf_t b;

    ob_init(&b);
    ob_append(&b, "gf5-input-v1\nrun_id=");
    ob_append(&b, run_id);
    ob_append(&b, "\nstage=");
    ob_append(&b, stage_id);
    ob_append(&b, "\nrequest=");
    ob_append(&b, request);
    ob_append(&b, "\nprior_digest=");
    ob_append(&b, (prior_digest && *prior_digest) ? prior_digest : "root");
    ob_append_c(&b, '\n');
    if (b.oom) {
        ob_free(&b);
        return failf(err, err_size, "out of memory computing input digest");
    }
    *out = hash_bytes(b.data, b.len);
    ob_free(&b);
    return 0;
}

static int append_canonical(orbuf_t *b, const gf5_json_t *v, char *err,
                            size_t err_size) {
    size_t needed = gf5_json_write_canonical(v, NULL, 0);
    char *tmp = (char *)malloc(needed + 1);
    if (!tmp) {
        return failf(err, err_size, "out of memory serializing JSON");
    }
    gf5_json_write_canonical(v, tmp, needed + 1);
    ob_append_n(b, tmp, needed);
    free(tmp);
    if (b->oom) {
        return failf(err, err_size, "out of memory serializing JSON");
    }
    return 0;
}

static int compute_output_digest(const artifact_t *a, uint64_t input_digest,
                                 uint64_t *out, char *err, size_t err_size) {
    orbuf_t b;
    char inhex[19];

    digest_to_hex(input_digest, inhex);
    ob_init(&b);
    ob_append(&b, "gf5-output-v1\n{\"input_digest\":");
    ob_json_string(&b, inhex);
    ob_append(&b, ",\"payload\":");
    if (append_canonical(&b, a->payload, err, err_size) != 0) {
        ob_free(&b);
        return -1;
    }
    ob_append(&b, ",\"run_id\":");
    ob_json_string(&b, a->run_id);
    ob_append(&b, ",\"schema_version\":1,\"stage_id\":");
    ob_json_string(&b, a->stage_id);
    ob_append(&b, ",\"status\":");
    ob_json_string(&b, a->status);
    ob_append(&b, ",\"summary\":");
    ob_json_string(&b, a->summary);
    ob_append(&b, ",\"warnings\":");
    if (append_canonical(&b, a->warnings, err, err_size) != 0) {
        ob_free(&b);
        return -1;
    }
    ob_append_c(&b, '}');
    if (b.oom) {
        ob_free(&b);
        return failf(err, err_size, "out of memory computing output digest");
    }
    *out = hash_bytes(b.data, b.len);
    ob_free(&b);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Artifact envelope validation                                               */
/* ------------------------------------------------------------------------- */

static int json_required_string(const gf5_json_t *obj, const char *key,
                                const char **out, size_t *out_len,
                                char *err, size_t err_size) {
    const gf5_json_t *v = gf5_json_object_get(obj, key);
    size_t len = 0;
    const char *s;

    if (!v || !gf5_json_is_string(v)) {
        return failf(err, err_size, "artifact field %s must be a string", key);
    }
    s = gf5_json_string(v, &len);
    if (!s || memchr(s, '\0', len) != NULL) {
        return failf(err, err_size, "artifact field %s contains NUL", key);
    }
    *out = s;
    *out_len = len;
    return 0;
}

static int envelope_key_allowed(const char *key, size_t len) {
    static const char *const allowed[] = {
        "schema_version", "run_id", "stage_id", "status", "summary",
        "payload", "warnings", "input_digest", "output_digest"
    };
    size_t i;

    for (i = 0; i < sizeof(allowed) / sizeof(allowed[0]); i++) {
        if (strlen(allowed[i]) == len && memcmp(allowed[i], key, len) == 0) {
            return 1;
        }
    }
    return 0;
}

static int validate_envelope(const char *text, size_t len, int stored,
                             const char *expected_run_id,
                             const char *expected_stage_id,
                             uint64_t expected_input_digest,
                             gf5_json_t **root_out, artifact_t *art,
                             char *err, size_t err_size) {
    gf5_json_t *root = NULL;
    char jerr[256];
    const gf5_json_t *v;
    long long schema;
    const char *s;
    size_t slen;
    size_t i;
    int is_qa = strcmp(expected_stage_id, "qa_specialist") == 0;

    *root_out = NULL;
    memset(art, 0, sizeof(*art));
    if (len > GF5_ARTIFACT_MAX_BYTES) {
        return failf(err, err_size,
                     "artifact exceeds %u-byte limit (%zu bytes)",
                     (unsigned)GF5_ARTIFACT_MAX_BYTES, len);
    }
    if (gf5_json_parse(text, len, &root, jerr, sizeof(jerr)) != 0) {
        return failf(err, err_size, "invalid artifact JSON: %s", jerr);
    }
    if (!gf5_json_is_object(root)) {
        failf(err, err_size, "artifact root must be a JSON object");
        goto fail;
    }
    for (i = 0; i < gf5_json_object_count(root); i++) {
        size_t klen = 0;
        const char *key = gf5_json_object_key_at(root, i, &klen);
        if (!envelope_key_allowed(key, klen)) {
            failf(err, err_size, "artifact has unknown field %.*s",
                  (int)(klen > 64 ? 64 : klen), key);
            goto fail;
        }
        if (!stored && ((klen == 12 && memcmp(key, "input_digest", 12) == 0) ||
                        (klen == 13 && memcmp(key, "output_digest", 13) == 0))) {
            failf(err, err_size,
                  "candidate artifact must not supply digests");
            goto fail;
        }
    }
    v = gf5_json_object_get(root, "schema_version");
    if (!v || gf5_json_int64(v, &schema) != 0 ||
        schema != GF5_ARTIFACT_SCHEMA_VERSION) {
        failf(err, err_size, "artifact schema_version must be %d",
              GF5_ARTIFACT_SCHEMA_VERSION);
        goto fail;
    }
    if (json_required_string(root, "run_id", &s, &slen,
                             err, err_size) != 0) {
        goto fail;
    }
    if (slen >= sizeof(art->run_id) || strcmp(s, expected_run_id) != 0) {
        failf(err, err_size, "artifact run_id mismatch");
        goto fail;
    }
    memcpy(art->run_id, s, slen + 1);

    if (json_required_string(root, "stage_id", &s, &slen,
                             err, err_size) != 0) {
        goto fail;
    }
    if (slen >= sizeof(art->stage_id) || strcmp(s, expected_stage_id) != 0) {
        failf(err, err_size, "artifact stage_id mismatch (expected %s)",
              expected_stage_id);
        goto fail;
    }
    memcpy(art->stage_id, s, slen + 1);

    if (json_required_string(root, "status", &s, &slen,
                             err, err_size) != 0) {
        goto fail;
    }
    if (slen >= sizeof(art->status)) {
        failf(err, err_size, "artifact status is too long");
        goto fail;
    }
    if (is_qa) {
        if (stored) {
            if (strcmp(s, "pass") != 0 && strcmp(s, "fail") != 0 &&
                strcmp(s, "needs_revision") != 0) {
                failf(err, err_size, "stored QA artifact has invalid status: %s", s);
                goto fail;
            }
        } else {
            if (strcmp(s, "ok") != 0 && strcmp(s, "pass") != 0 &&
                strcmp(s, "fail") != 0 && strcmp(s, "needs_revision") != 0) {
                failf(err, err_size, "QA candidate has invalid status: %s", s);
                goto fail;
            }
        }
    } else if (strcmp(s, "ok") != 0) {
        failf(err, err_size, "stage %s artifact status must be \"ok\"", expected_stage_id);
        goto fail;
    }
    memcpy(art->status, s, slen + 1);

    if (json_required_string(root, "summary", &s, &slen,
                             err, err_size) != 0) {
        goto fail;
    }
    if (slen == 0 || slen > GF5_SUMMARY_MAX) {
        failf(err, err_size, "artifact summary must be 1..%u bytes",
              (unsigned)GF5_SUMMARY_MAX);
        goto fail;
    }
    memcpy(art->summary, s, slen);
    art->summary[slen] = '\0';

    v = gf5_json_object_get(root, "payload");
    if (!v || !gf5_json_is_object(v)) {
        failf(err, err_size, "artifact payload must be an object");
        goto fail;
    }
    art->payload = v;

    v = gf5_json_object_get(root, "warnings");
    if (!v || !gf5_json_is_array(v)) {
        failf(err, err_size, "artifact warnings must be an array");
        goto fail;
    }
    if (gf5_json_array_count(v) > GF5_WARNINGS_MAX) {
        failf(err, err_size, "artifact has too many warnings (max %u)",
              (unsigned)GF5_WARNINGS_MAX);
        goto fail;
    }
    for (i = 0; i < gf5_json_array_count(v); i++) {
        const gf5_json_t *w = gf5_json_array_get(v, i);
        size_t wlen = 0;
        const char *ws;
        if (!w || !gf5_json_is_string(w)) {
            failf(err, err_size, "artifact warning %zu is not a string", i);
            goto fail;
        }
        ws = gf5_json_string(w, &wlen);
        if (!ws || wlen > GF5_WARNING_MAX || memchr(ws, '\0', wlen) != NULL) {
            failf(err, err_size, "artifact warning %zu is invalid", i);
            goto fail;
        }
    }
    art->warnings = v;

    if (stored) {
        uint64_t in_digest = 0;
        uint64_t out_digest = 0;
        uint64_t computed = 0;
        char derr[128];

        if (json_required_string(root, "input_digest", &s, &slen,
                                 err, err_size) != 0) {
            goto fail;
        }
        if (parse_digest_hex(s, &in_digest) != 0) {
            failf(err, err_size, "artifact input_digest is malformed");
            goto fail;
        }
        if (in_digest != expected_input_digest) {
            failf(err, err_size, "artifact input_digest mismatch");
            goto fail;
        }
        if (json_required_string(root, "output_digest", &s, &slen,
                                 err, err_size) != 0) {
            goto fail;
        }
        if (parse_digest_hex(s, &out_digest) != 0) {
            failf(err, err_size, "artifact output_digest is malformed");
            goto fail;
        }
        if (compute_output_digest(art, expected_input_digest, &computed,
                                  derr, sizeof(derr)) != 0) {
            failf(err, err_size, "cannot recompute output_digest: %s", derr);
            goto fail;
        }
        if (computed != out_digest) {
            failf(err, err_size, "artifact output_digest mismatch");
            goto fail;
        }
        art->input_digest = in_digest;
        art->output_digest = out_digest;
        art->has_digests = 1;
    }

    *root_out = root;
    return 0;

fail:
    gf5_json_free(root);
    return -1;
}

static int build_artifact_json(const artifact_t *art, uint64_t input_digest,
                               uint64_t output_digest, char **out,
                               size_t *out_len, char *err, size_t err_size) {
    orbuf_t b;
    char inhex[19];
    char outhex[19];

    digest_to_hex(input_digest, inhex);
    digest_to_hex(output_digest, outhex);
    ob_init(&b);
    ob_append(&b, "{\n  \"schema_version\": 1,\n  \"run_id\": ");
    ob_json_string(&b, art->run_id);
    ob_append(&b, ",\n  \"stage_id\": ");
    ob_json_string(&b, art->stage_id);
    ob_append(&b, ",\n  \"status\": ");
    ob_json_string(&b, art->status);
    ob_append(&b, ",\n  \"summary\": ");
    ob_json_string(&b, art->summary);
    ob_append(&b, ",\n  \"payload\": ");
    if (append_canonical(&b, art->payload, err, err_size) != 0) {
        ob_free(&b);
        return -1;
    }
    ob_append(&b, ",\n  \"warnings\": ");
    if (append_canonical(&b, art->warnings, err, err_size) != 0) {
        ob_free(&b);
        return -1;
    }
    ob_append(&b, ",\n  \"input_digest\": ");
    ob_json_string(&b, inhex);
    ob_append(&b, ",\n  \"output_digest\": ");
    ob_json_string(&b, outhex);
    ob_append(&b, "\n}\n");
    if (b.oom) {
        ob_free(&b);
        return failf(err, err_size, "out of memory building artifact JSON");
    }
    if (b.len > GF5_ARTIFACT_MAX_BYTES) {
        size_t len = b.len;
        ob_free(&b);
        return failf(err, err_size,
                     "stored artifact exceeds %u-byte limit (%zu bytes)",
                     (unsigned)GF5_ARTIFACT_MAX_BYTES, len);
    }
    *out = b.data;
    *out_len = b.len;
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Journal events                                                             */
/* ------------------------------------------------------------------------- */

static int journal_simple(const char *journal_path, const char *event,
                          const char *run_id, const char *status,
                          int completed_stages, char *err, size_t err_size) {
    orbuf_t b;
    int rc;

    ob_init(&b);
    ob_append(&b, "{\"event\":");
    ob_json_string(&b, event);
    ob_append(&b, ",\"run_id\":");
    ob_json_string(&b, run_id);
    ob_append(&b, ",\"status\":");
    ob_json_string(&b, status);
    ob_append_fmt(&b, ",\"completed_stages\":%d}\n", completed_stages);
    if (b.oom) {
        ob_free(&b);
        return failf(err, err_size, "out of memory writing journal");
    }
    rc = append_file(journal_path, b.data, b.len, err, err_size);
    ob_free(&b);
    return rc;
}


static int journal_event_string(const gf5_json_t *event, const char *key,
                                char *dst, size_t dst_size,
                                char *err, size_t err_size) {
    const gf5_json_t *v = gf5_json_object_get(event, key);
    const char *s = NULL;
    size_t len = 0;
    if (!v || !gf5_json_is_string(v))
        return failf(err, err_size, "journal field %s must be a string", key);
    s = gf5_json_string(v, &len);
    if (!s || len == 0 || len >= dst_size || memchr(s, '\0', len) != NULL)
        return failf(err, err_size, "journal field %s is invalid", key);
    memcpy(dst, s, len);
    dst[len] = '\0';
    return 0;
}

static int journal_keys_exact(const gf5_json_t *event,
                              const char *const *keys, size_t key_count) {
    size_t i;
    if (!gf5_json_is_object(event) || gf5_json_object_count(event) != key_count)
        return 0;
    for (i = 0; i < gf5_json_object_count(event); i++) {
        size_t klen = 0, j;
        const char *key = gf5_json_object_key_at(event, i, &klen);
        int found = 0;
        for (j = 0; j < key_count; j++) {
            if (strlen(keys[j]) == klen && memcmp(key, keys[j], klen) == 0) {
                found = 1; break;
            }
        }
        if (!found) return 0;
    }
    return 1;
}

static int journal_validate_resume(const char *path, const char *run_id,
                                   int completed, const char *manifest_status,
                                   const char stage_status[GF5_TEAM_STAGE_COUNT][32],
                                   const char stage_digest[GF5_TEAM_STAGE_COUNT][32],
                                   char *err, size_t err_size) {
    static const char *const simple_keys[] = {
        "event", "run_id", "status", "completed_stages"
    };
    static const char *const stage_keys[] = {
        "event", "run_id", "stage_index", "stage_id", "status", "output_digest"
    };
    char *data = NULL;
    size_t data_len = 0, pos = 0, line_no = 0, stage_count = 0;
    int started = 0, can_advance = 0, finished = 0, rc = -1;
    if (read_file_bounded(path, GF5_JOURNAL_MAX_BYTES, &data, &data_len,
                          err, err_size) != 0) return -1;
    if (data_len == 0 || data[data_len - 1] != '\n') {
        failf(err, err_size, "journal is empty or has an incomplete final line");
        goto cleanup;
    }
    while (pos < data_len) {
        char jerr[256], event_name[32], event_run[80], status[32];
        const char *const *keys;
        size_t key_count, line_len;
        const char *nl = (const char *)memchr(data + pos, '\n', data_len - pos);
        gf5_json_t *root = NULL;
        const gf5_json_t *v;
        long long count = -1;
        if (!nl) { failf(err, err_size, "journal line %zu is truncated", line_no + 1); goto cleanup; }
        line_len = (size_t)(nl - (data + pos)); line_no++;
        if (line_len == 0 || line_len > GF5_JOURNAL_LINE_MAX) {
            failf(err, err_size, "journal line %zu is empty or exceeds limit", line_no); goto cleanup;
        }
        if (gf5_json_parse(data + pos, line_len, &root, jerr, sizeof(jerr)) != 0) {
            failf(err, err_size, "journal line %zu is invalid JSON: %s", line_no, jerr); goto cleanup;
        }
        if (!gf5_json_is_object(root) ||
            journal_event_string(root, "event", event_name, sizeof(event_name), err, err_size) != 0 ||
            journal_event_string(root, "run_id", event_run, sizeof(event_run), err, err_size) != 0) {
            gf5_json_free(root); goto cleanup;
        }
        if (strcmp(event_run, run_id) != 0) {
            failf(err, err_size, "journal line %zu run_id mismatch", line_no);
            gf5_json_free(root); goto cleanup;
        }
        if (strcmp(event_name, "stage_validated") == 0) {
            keys = stage_keys; key_count = sizeof(stage_keys) / sizeof(stage_keys[0]);
        } else {
            keys = simple_keys; key_count = sizeof(simple_keys) / sizeof(simple_keys[0]);
        }
        if (!journal_keys_exact(root, keys, key_count) ||
            journal_event_string(root, "status", status, sizeof(status), err, err_size) != 0) {
            failf(err, err_size, "journal line %zu has an invalid event schema", line_no);
            gf5_json_free(root); goto cleanup;
        }
        v = gf5_json_object_get(root, "completed_stages");
        if (strcmp(event_name, "stage_validated") != 0 &&
            (!v || gf5_json_int64(v, &count) != 0 || count < 0 ||
             count > (long long)GF5_TEAM_STAGE_COUNT)) {
            failf(err, err_size, "journal line %zu has invalid completed_stages", line_no);
            gf5_json_free(root); goto cleanup;
        }
        if (strcmp(event_name, "run_started") == 0) {
            if (started || line_no != 1 || strcmp(status, "running") != 0 || count != 0) {
                failf(err, err_size, "journal run_started is misplaced or inconsistent");
                gf5_json_free(root); goto cleanup;
            }
            started = 1; can_advance = 1;
        } else if (!started) {
            failf(err, err_size, "journal must begin with run_started");
            gf5_json_free(root); goto cleanup;
        } else if (strcmp(event_name, "stage_validated") == 0) {
            char stage_id[64], digest[32];
            long long index = -1;
            if (!can_advance || stage_count >= (size_t)completed ||
                stage_count >= GF5_TEAM_STAGE_COUNT) {
                failf(err, err_size, "journal stage event is out of sequence");
                gf5_json_free(root); goto cleanup;
            }
            v = gf5_json_object_get(root, "stage_index");
            if (!v || gf5_json_int64(v, &index) != 0 ||
                index != (long long)stage_count + 1 ||
                journal_event_string(root, "stage_id", stage_id, sizeof(stage_id), err, err_size) != 0 ||
                journal_event_string(root, "output_digest", digest, sizeof(digest), err, err_size) != 0 ||
                strcmp(stage_id, gf5_stages[stage_count].stage_id) != 0 ||
                strcmp(status, stage_status[stage_count]) != 0 ||
                strcmp(digest, stage_digest[stage_count]) != 0) {
                failf(err, err_size, "journal stage %zu does not match validated artifact", stage_count + 1);
                gf5_json_free(root); goto cleanup;
            }
            stage_count++;
        } else if (strcmp(event_name, "run_failed") == 0) {
            if (!can_advance || count != (long long)stage_count || strcmp(status, "failed") != 0) {
                failf(err, err_size, "journal run_failed is inconsistent");
                gf5_json_free(root); goto cleanup;
            }
            can_advance = 0;
        } else if (strcmp(event_name, "run_resumed") == 0) {
            if (finished || count != (long long)stage_count || count != completed ||
                strcmp(status, manifest_status) != 0) {
                failf(err, err_size, "journal run_resumed is inconsistent");
                gf5_json_free(root); goto cleanup;
            }
            can_advance = 1;
        } else if (strcmp(event_name, "run_finished") == 0) {
            if (!can_advance || stage_count != GF5_TEAM_STAGE_COUNT ||
                count != (long long)GF5_TEAM_STAGE_COUNT ||
                strcmp(status, stage_status[GF5_TEAM_STAGE_COUNT - 1]) != 0) {
                failf(err, err_size, "journal run_finished is inconsistent");
                gf5_json_free(root); goto cleanup;
            }
            finished = 1; can_advance = 0;
        } else {
            failf(err, err_size, "journal line %zu has unknown event %s", line_no, event_name);
            gf5_json_free(root); goto cleanup;
        }
        gf5_json_free(root);
        pos += line_len + 1;
    }
    if (!started || stage_count != (size_t)completed ||
        (completed == (int)GF5_TEAM_STAGE_COUNT && !finished) ||
        (completed < (int)GF5_TEAM_STAGE_COUNT && finished)) {
        failf(err, err_size, "journal history does not match manifest checkpoint");
        goto cleanup;
    }
    rc = 0;
cleanup:
    free(data);
    return rc;
}


static int journal_stage(const char *journal_path, const char *run_id,
                         int stage_index, const char *stage_id,
                         const char *status, const char *output_digest,
                         char *err, size_t err_size) {
    orbuf_t b;
    int rc;

    ob_init(&b);
    ob_append(&b, "{\"event\":\"stage_validated\",\"run_id\":");
    ob_json_string(&b, run_id);
    ob_append_fmt(&b, ",\"stage_index\":%d,\"stage_id\":", stage_index);
    ob_json_string(&b, stage_id);
    ob_append(&b, ",\"status\":");
    ob_json_string(&b, status);
    ob_append(&b, ",\"output_digest\":");
    ob_json_string(&b, output_digest);
    ob_append(&b, "}\n");
    if (b.oom) {
        ob_free(&b);
        return failf(err, err_size, "out of memory writing journal");
    }
    rc = append_file(journal_path, b.data, b.len, err, err_size);
    ob_free(&b);
    return rc;
}

/* ------------------------------------------------------------------------- */
/* Deterministic QA (outside the model)                                       */
/* ------------------------------------------------------------------------- */

static int qa_path_safe(const char *name) {
    const char *seg;
    const char *p;

    if (!name || !*name || name[0] == '/' || name[0] == '\\') {
        return 0;
    }
    seg = name;
    for (p = name;; p++) {
        if (*p == '/' || *p == '\0') {
            size_t len = (size_t)(p - seg);
            if (len == 0) {
                return 0;
            }
            if (len == 1 && seg[0] == '.') {
                return 0;
            }
            if (len == 2 && seg[0] == '.' && seg[1] == '.') {
                return 0;
            }
            if (*p == '\0') {
                break;
            }
            seg = p + 1;
        } else {
            unsigned char c = (unsigned char)*p;
            if (c == '\\' || c == ':' || c < 0x20u) {
                return 0;
            }
        }
    }
    return 1;
}

static void qa_add_check(orbuf_t *checks, const char *name, int passed,
                         int *passed_count, int *total_count) {
    if (*total_count > 0) {
        ob_append_c(checks, ',');
    }
    ob_append(checks, "{\"name\":");
    ob_json_string(checks, name);
    ob_append(checks, ",\"passed\":");
    ob_append(checks, passed ? "true" : "false");
    ob_append_c(checks, '}');
    (*total_count)++;
    if (passed) {
        (*passed_count)++;
    }
}

static int deterministic_qa(const gf5_json_t *dev_payload,
                            const char *dev_output_digest,
                            const char *model_summary,
                            char **payload_out, char *verdict_out,
                            size_t verdict_size, int *passed_out,
                            int *total_out, char *err, size_t err_size) {
    int payload_object = gf5_json_is_object(dev_payload);
    const gf5_json_t *files = payload_object
        ? gf5_json_object_get(dev_payload, "files") : NULL;
    int files_array = files && gf5_json_is_array(files);
    size_t file_count = files_array ? gf5_json_array_count(files) : 0;
    int files_present = files_array && file_count >= 1 &&
                        file_count <= GF5_FILES_MAX;
    int entries_valid = files_present ? 1 : 0;
    int paths_safe = 1;
    int no_dups = 1;
    int index_present = 0;
    int size_ok = 1;
    size_t total_content = 0;
    const char *seen_names[GF5_FILES_MAX];
    size_t seen_count = 0;
    int c_payload = payload_object;
    int c_files = c_payload && files_present;
    int c_entries;
    int c_paths;
    int c_dups;
    int c_index;
    int c_size;
    int passed_count = 0;
    int total_count = 0;
    size_t i;
    const char *verdict;
    orbuf_t checks;
    orbuf_t payload;

    if (files_present) {
        for (i = 0; i < file_count; i++) {
            const gf5_json_t *f = gf5_json_array_get(files, i);
            const gf5_json_t *nv;
            const gf5_json_t *cv;
            const gf5_json_t *lv;
            size_t nlen = 0;
            size_t clen = 0;
            const char *ns;
            const char *cs;

            if (!f || !gf5_json_is_object(f)) {
                entries_valid = 0;
                continue;
            }
            nv = gf5_json_object_get(f, "name");
            cv = gf5_json_object_get(f, "content");
            lv = gf5_json_object_get(f, "language");
            if (!nv || !gf5_json_is_string(nv)) {
                entries_valid = 0;
            } else {
                ns = gf5_json_string(nv, &nlen);
                if (!ns || nlen == 0 || nlen > GF5_FILE_NAME_MAX ||
                    memchr(ns, '\0', nlen) != NULL) {
                    entries_valid = 0;
                } else {
                    size_t j;
                    if (!qa_path_safe(ns)) {
                        paths_safe = 0;
                    }
                    for (j = 0; j < seen_count; j++) {
                        if (strcmp(seen_names[j], ns) == 0) {
                            no_dups = 0;
                            break;
                        }
                    }
                    if (seen_count < GF5_FILES_MAX) {
                        seen_names[seen_count++] = ns;
                    }
                    if (strcmp(ns, "index.html") == 0) {
                        index_present = 1;
                    }
                }
            }
            if (!cv || !gf5_json_is_string(cv)) {
                entries_valid = 0;
            } else {
                cs = gf5_json_string(cv, &clen);
                if (!cs || clen == 0 || memchr(cs, '\0', clen) != NULL) {
                    entries_valid = 0;
                } else if (clen > GF5_TOTAL_CONTENT_MAX - total_content) {
                    size_ok = 0;
                    total_content = GF5_TOTAL_CONTENT_MAX + 1;
                } else {
                    total_content += clen;
                }
            }
            if (lv) {
                size_t llen = 0;
                const char *ls;
                if (!gf5_json_is_string(lv)) {
                    entries_valid = 0;
                } else {
                    ls = gf5_json_string(lv, &llen);
                    if (!ls || llen > 64 || memchr(ls, '\0', llen) != NULL) {
                        entries_valid = 0;
                    }
                }
            }
        }
    } else {
        entries_valid = 0;
        paths_safe = 0;
        no_dups = 0;
        index_present = 0;
        size_ok = 0;
    }
    c_entries = c_files && entries_valid;
    c_paths = c_entries && paths_safe;
    c_dups = c_entries && no_dups;
    c_index = c_entries && index_present;
    c_size = c_entries && size_ok;

    if (!c_payload || !c_files || !c_entries || !c_dups || !c_index) {
        verdict = "needs_revision";
    } else if (!c_paths || !c_size) {
        verdict = "fail";
    } else {
        verdict = "pass";
    }
    if (verdict_out && verdict_size > 0) {
        snprintf(verdict_out, verdict_size, "%s", verdict);
    }

    ob_init(&checks);
    qa_add_check(&checks, "payload_object", c_payload,
                 &passed_count, &total_count);
    qa_add_check(&checks, "files_present", c_files,
                 &passed_count, &total_count);
    qa_add_check(&checks, "file_entries_valid", c_entries,
                 &passed_count, &total_count);
    qa_add_check(&checks, "paths_safe", c_paths,
                 &passed_count, &total_count);
    qa_add_check(&checks, "duplicates_absent", c_dups,
                 &passed_count, &total_count);
    qa_add_check(&checks, "index_html_present", c_index,
                 &passed_count, &total_count);
    qa_add_check(&checks, "size_within_limit", c_size,
                 &passed_count, &total_count);

    ob_init(&payload);
    ob_append(&payload, "{\"verdict\":");
    ob_json_string(&payload, verdict);
    ob_append(&payload, ",\"checks\":[");
    if (!checks.oom && checks.data) {
        ob_append_n(&payload, checks.data, checks.len);
    }
    ob_append(&payload, "],\"checked_artifact_output_digest\":");
    ob_json_string(&payload, dev_output_digest);
    ob_append(&payload, ",\"checked_stage_id\":\"developer\",\"model_summary\":");
    ob_json_string(&payload, model_summary ? model_summary : "");
    ob_append_c(&payload, '}');
    ob_free(&checks);
    if (checks.oom || payload.oom) {
        ob_free(&payload);
        return failf(err, err_size, "out of memory building QA payload");
    }
    *payload_out = payload.data;
    if (passed_out) {
        *passed_out = passed_count;
    }
    if (total_out) {
        *total_out = total_count;
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Providers                                                                  */
/* ------------------------------------------------------------------------- */

typedef enum {
    GF5_PROV_OK = 0,
    GF5_PROV_RETRYABLE = 1,
    GF5_PROV_FATAL = 2
} prov_rc_t;

typedef struct {
    const char *run_id;
    const char *stage_id;
    const char *owner_agent_id;
    const char *request;
    const char *prior_artifact_json;
    const char *prior_output_digest;
    const char *url;
    const char *model;
    int stage_index;
    int max_tokens;
    int verbose;
    double temperature;
} stage_call_t;

typedef prov_rc_t (*provider_fn_t)(const stage_call_t *call, char **out_json,
                                   char *err, size_t err_size);

static int env_matches_stage(const char *name, const char *stage_id) {
    const char *v = getenv(name);

    if (!v || !*v) {
        return 0;
    }
    return strcmp(v, stage_id) == 0 || strcmp(v, "all") == 0 ||
           strcmp(v, "*") == 0;
}

static void mock_add_file(orbuf_t *b, int *first, const char *name,
                          const char *content, const char *language) {
    if (!*first) {
        ob_append_c(b, ',');
    }
    *first = 0;
    ob_append(b, "{\"name\":");
    ob_json_string(b, name);
    ob_append(b, ",\"content\":");
    ob_json_string(b, content);
    ob_append(b, ",\"language\":");
    ob_json_string(b, language);
    ob_append_c(b, '}');
}

static const char *mock_index_html(void) {
    return "<!DOCTYPE html>\n"
           "<html lang=\"en\">\n"
           "<head>\n"
           "<meta charset=\"utf-8\">\n"
           "<title>GammaFold 5</title>\n"
           "</head>\n"
           "<body>\n"
           "<main>\n"
           "<h1>GammaFold 5</h1>\n"
           "<p>Staged native orchestration artifact.</p>\n"
           "</main>\n"
           "</body>\n"
           "</html>\n";
}

static prov_rc_t mock_provider(const stage_call_t *call, char **out_json,
                               char *err, size_t err_size) {
    orbuf_t payload;
    orbuf_t env;
    const char *prior = (call->prior_output_digest && *call->prior_output_digest)
                            ? call->prior_output_digest : "root";
    const char *summary = "";
    const char *status = call->stage_index == 4 ? "pass" : "ok";

    *out_json = NULL;
    if (env_matches_stage("GF5_MOCK_FAIL_STAGE", call->stage_id)) {
        failf(err, err_size, "mock provider timeout at stage %s",
              call->stage_id);
        return GF5_PROV_RETRYABLE;
    }

    ob_init(&payload);
    switch (call->stage_index) {
    case 0: {
        char req_hex[19];
        summary = "Requirements normalized.";
        digest_to_hex(hash_bytes(call->request, strlen(call->request)), req_hex);
        ob_append(&payload, "{\"requirements\":[\"Deliver the requested project through the staged workflow.\"],\"constraints\":[\"Preserve the immutable original request.\",\"Validate every artifact before forwarding.\"],\"acceptance_criteria\":[\"All five stages validate.\",\"Deterministic QA passes.\"],\"request_digest\":");
        ob_json_string(&payload, req_hex);
        ob_append(&payload, ",\"based_on\":");
        ob_json_string(&payload, "root");
        ob_append_c(&payload, '}');
        break;
    }
    case 1:
        summary = "Architecture plan produced.";
        ob_append(&payload, "{\"components\":[\"native-core\",\"staged-orchestrator\",\"run-journal\"],\"data_flow\":\"request -> product_owner -> architect -> designer -> developer -> qa_specialist\",\"plan\":[\"Normalize requirements\",\"Validate artifact envelopes\",\"Persist stage artifacts\"],\"based_on\":");
        ob_json_string(&payload, prior);
        ob_append_c(&payload, '}');
        break;
    case 2:
        summary = "Visual contract defined.";
        ob_append(&payload, "{\"visual_contract\":{\"theme\":\"dark glass\",\"colors\":[\"gammaBlue\",\"gammaRed\",\"gammaGreen\",\"gammaYellow\"]},\"relevant\":true,\"based_on\":");
        ob_json_string(&payload, prior);
        ob_append_c(&payload, '}');
        break;
    case 3: {
        const char *reject = getenv("GF5_MOCK_QA_REJECT");
        int first = 1;
        summary = "Implementation files produced.";
        ob_append(&payload, "{\"based_on\":");
        ob_json_string(&payload, prior);
        ob_append(&payload, ",\"files\":[");
        if (reject && strcmp(reject, "empty_files") == 0) {
            /* empty files array */
        } else if (reject && strcmp(reject, "missing_index") == 0) {
            mock_add_file(&payload, &first, "app.js",
                          "console.log('GammaFold 5');\n", "javascript");
        } else if (reject && strcmp(reject, "unsafe_path") == 0) {
            mock_add_file(&payload, &first, "index.html", mock_index_html(), "html");
            mock_add_file(&payload, &first, "../evil.js", "alert(1);\n", "javascript");
        } else if (reject && strcmp(reject, "empty_content") == 0) {
            mock_add_file(&payload, &first, "index.html", "", "html");
        } else if (reject && strcmp(reject, "oversize") == 0) {
            size_t big_len = GF5_TOTAL_CONTENT_MAX + 1024u;
            char *big = (char *)malloc(big_len + 1);
            if (!big) {
                ob_free(&payload);
                failf(err, err_size, "out of memory in mock provider");
                return GF5_PROV_FATAL;
            }
            memset(big, 'a', big_len);
            big[big_len] = '\0';
            if (!first) ob_append_c(&payload, ',');
            first = 0;
            ob_append(&payload, "{\"name\":");
            ob_json_string(&payload, "index.html");
            ob_append(&payload, ",\"content\":");
            ob_json_string_n(&payload, big, big_len);
            ob_append(&payload, ",\"language\":\"html\"}");
            free(big);
        } else {
            mock_add_file(&payload, &first, "index.html", mock_index_html(), "html");
            mock_add_file(&payload, &first, "README.md",
                          "# GammaFold 5\n\nGenerated by the deterministic mock provider.\n",
                          "markdown");
        }
        ob_append(&payload, "]}");
        break;
    }
    default:
        summary = "Model QA inspection completed; deterministic QA is authoritative.";
        ob_append(&payload, "{\"verdict\":\"pass\",\"model_note\":\"Proposed verdict from the model QA stage; deterministic QA is authoritative.\",\"based_on\":");
        ob_json_string(&payload, prior);
        ob_append_c(&payload, '}');
        break;
    }
    if (payload.oom) {
        ob_free(&payload);
        failf(err, err_size, "out of memory in mock provider");
        return GF5_PROV_FATAL;
    }

    if (env_matches_stage("GF5_MOCK_INVALID_STAGE", call->stage_id)) {
        ob_free(&payload);
        *out_json = (char *)malloc(32);
        if (!*out_json) {
            failf(err, err_size, "out of memory in mock provider");
            return GF5_PROV_FATAL;
        }
        strcpy(*out_json, "{\"schema_version\":");
        return GF5_PROV_OK;
    }
    if (env_matches_stage("GF5_MOCK_OVERSIZE_STAGE", call->stage_id)) {
        size_t n = GF5_ARTIFACT_MAX_BYTES + 32u;
        char *huge = (char *)malloc(n + 1);
        if (!huge) {
            ob_free(&payload);
            failf(err, err_size, "out of memory in mock provider");
            return GF5_PROV_FATAL;
        }
        memset(huge, ' ', n);
        huge[n] = '\0';
        *out_json = huge;
        ob_free(&payload);
        return GF5_PROV_OK;
    }

    ob_init(&env);
    ob_append(&env, "{\"schema_version\":1,\"run_id\":");
    ob_json_string(&env, call->run_id);
    ob_append(&env, ",\"stage_id\":");
    ob_json_string(&env, call->stage_id);
    ob_append(&env, ",\"status\":");
    ob_json_string(&env, status);
    ob_append(&env, ",\"summary\":");
    ob_json_string(&env, summary);
    ob_append(&env, ",\"payload\":");
    ob_append_n(&env, payload.data ? payload.data : "{}", payload.len);
    ob_append(&env, ",\"warnings\":[]}");
    ob_free(&payload);
    if (env.oom) {
        ob_free(&env);
        failf(err, err_size, "out of memory in mock provider");
        return GF5_PROV_FATAL;
    }
    if (env_matches_stage("GF5_MOCK_MISSING_PAYLOAD_STAGE", call->stage_id)) {
        /* Rebuild a valid-looking envelope without payload for validation tests. */
        ob_free(&env);
        ob_init(&env);
        ob_append(&env, "{\"schema_version\":1,\"run_id\":");
        ob_json_string(&env, call->run_id);
        ob_append(&env, ",\"stage_id\":");
        ob_json_string(&env, call->stage_id);
        ob_append(&env, ",\"status\":\"ok\",\"summary\":\"missing payload\",\"warnings\":[]}");
    }
    *out_json = env.data;
    return GF5_PROV_OK;
}

static prov_rc_t llama_provider(const stage_call_t *call, char **out_json,
                                char *err, size_t err_size) {
    const stage_spec_t *stage;
    const gf5_agent_t *agent;
    orbuf_t sys;
    orbuf_t user;
    char http_err[512];
    char *text;

    *out_json = NULL;
    if (call->stage_index < 0 ||
        call->stage_index >= (int)GF5_TEAM_STAGE_COUNT) {
        failf(err, err_size, "invalid stage index");
        return GF5_PROV_FATAL;
    }
    stage = &gf5_stages[call->stage_index];
    agent = gf5_agent_by_id(call->owner_agent_id);
    if (!agent) {
        agent = &gf5_agents[0];
    }

    ob_init(&sys);
    ob_append_fmt(&sys,
        "You are GammaFold 5, stage %d/%u: %s.\n"
        "Owner persona: %s (%s).\n%s\n\n"
        "You execute exactly one stage of an observable staged pipeline. "
        "Return one JSON artifact envelope only, with no markdown fences and no prose.\n\n"
        "Envelope keys:\n"
        "- schema_version: integer 1\n"
        "- run_id: \"%s\"\n"
        "- stage_id: \"%s\"\n"
        "- status: \"%s\"\n"
        "- summary: non-empty string, max 4096 bytes\n"
        "- payload: JSON object\n"
        "- warnings: array of strings\n"
        "Do not include input_digest or output_digest; the orchestrator computes "
        "and appends them after validation.\n\n"
        "Minimal valid envelope (all keys required):\n"
        "{\"schema_version\":1,\"run_id\":\"%s\",\"stage_id\":\"%s\",\"status\":\"%s\","
        "\"summary\":\"one sentence\",\"payload\":{},\"warnings\":[]}\n\n"
        "Stage objective: %s\nAcceptance criteria: %s\n",
        call->stage_index + 1, (unsigned)GF5_TEAM_STAGE_COUNT, stage->name,
        agent->name, agent->role, agent->system_instruction,
        call->run_id, stage->stage_id,
        call->stage_index == 4 ? "pass" : "ok",
        call->run_id, stage->stage_id,
        call->stage_index == 4 ? "pass" : "ok",
        stage->objective, stage->acceptance);
    if (call->stage_index == 3) {
        ob_append(&sys,
            "\nDeveloper payload contract: payload must contain \"files\": an array of "
            "{\"name\":\"relative/safe/path\",\"content\":\"...\",\"language\":\"...\"}. "
            "Include \"index.html\". At most 256 files, total content at most 1048576 bytes, "
            "no absolute paths, no parent-directory segments, no duplicates.\n");
    }
    if (call->stage_index == 4) {
        ob_append(&sys,
            "\nQA payload contract: payload is an object with a short inspection note "
            "or proposed verdict. Deterministic checks outside the model are authoritative; "
            "a rejection must never be reported as pass.\n");
    }

    ob_init(&user);
    ob_append(&user, "ORIGINAL REQUEST:\n");
    ob_append(&user, call->request);
    ob_append(&user, "\n\nPREVIOUS VALIDATED ARTIFACT (JSON, or null):\n");
    if (call->prior_artifact_json) {
        ob_append(&user, call->prior_artifact_json);
    } else {
        ob_append(&user, "null");
    }
    ob_append(&user, "\n\nReturn the JSON artifact envelope now.\n");

    if (sys.oom || user.oom || sys.len > GF5_MODEL_PROMPT_MAX ||
        user.len > GF5_MODEL_PROMPT_MAX) {
        ob_free(&sys);
        ob_free(&user);
        failf(err, err_size, "stage %s prompt exceeds %u-byte limit",
              stage->stage_id, (unsigned)GF5_MODEL_PROMPT_MAX);
        return GF5_PROV_FATAL;
    }

    http_err[0] = '\0';
    text = gf5_llm_ask_raw(call->url, call->model, sys.data, user.data,
                           call->max_tokens, call->temperature, 0,
                           http_err, sizeof(http_err));
    ob_free(&sys);
    ob_free(&user);
    if (!text) {
        failf(err, err_size, "%s", http_err[0] ? http_err : "llama.cpp call failed");
        if (strstr(http_err, "only http://") != NULL ||
            strstr(http_err, "invalid host") != NULL ||
            strstr(http_err, "invalid URL") != NULL ||
            strstr(http_err, "returned HTTP 4") != NULL) {
            return GF5_PROV_FATAL;
        }
        return GF5_PROV_RETRYABLE;
    }
    *out_json = text;
    return GF5_PROV_OK;
}

static int invoke_provider(provider_fn_t fn, const stage_call_t *call,
                           int retries, char **out_json,
                           char *err, size_t err_size) {
    int attempts = retries + 1;
    int attempt;
    char last[512];

    last[0] = '\0';
    *out_json = NULL;
    int performed = 0;
    for (attempt = 1; attempt <= attempts; attempt++) {
        char perr[512];
        prov_rc_t rc;

        performed = attempt;
        perr[0] = '\0';
        *out_json = NULL;
        rc = fn(call, out_json, perr, sizeof(perr));
        if (rc == GF5_PROV_OK && *out_json != NULL) {
            return 0;
        }
        if (rc == GF5_PROV_OK) {
            snprintf(last, sizeof(last), "provider returned no output");
            break;
        }
        snprintf(last, sizeof(last), "%s",
                 perr[0] ? perr : "provider error");
        if (rc == GF5_PROV_FATAL) {
            break;
        }
    }
    if (attempts > 1) {
        return failf(err, err_size, "provider failed after %d attempt(s): %s",
                     performed, last);
    }
    return failf(err, err_size, "%s", last);
}

typedef struct {
    const char *provider_name;
    const char *run_id;
    const char *request;
    const char *url;
    const char *model;
    int max_tokens;
    double temperature;
    int retries;
    int verbose;
    const char *root_dir;
    const char *journal_path;
    manifest_t *manifest;
} run_ctx_t;

static int process_stage(const run_ctx_t *ctx, size_t stage_index,
                         const char *prior_artifact_json,
                         const char *prior_digest,
                         char **next_artifact_json, char *out_digest,
                         char *out_status, size_t out_status_size,
                         int *qa_passed, int *qa_total,
                         orbuf_t *report, char *err, size_t err_size) {
    const stage_spec_t *stage = &gf5_stages[stage_index];
    char inhex[19];
    char outhex[19];
    uint64_t input_digest = 0;
    uint64_t output_digest = 0;
    char *cand_json = NULL;
    gf5_json_t *cand_root = NULL;
    gf5_json_t *dev_root = NULL;
    gf5_json_t *det_root = NULL;
    char *det_payload_json = NULL;
    char *stage_json = NULL;
    size_t stage_json_len = 0;
    artifact_t art;
    stage_call_t call;
    provider_fn_t fn;
    char artifact_path[GF5_PATH_MAX];
    int n;
    int rc = -1;

    *next_artifact_json = NULL;
    out_digest[0] = '\0';
    out_status[0] = '\0';
    if (qa_passed) *qa_passed = 0;
    if (qa_total) *qa_total = 0;
    memset(&art, 0, sizeof(art));

    if (compute_input_digest(ctx->run_id, stage->stage_id, ctx->request,
                             prior_digest, &input_digest, err, err_size) != 0) {
        return -1;
    }
    digest_to_hex(input_digest, inhex);

    memset(&call, 0, sizeof(call));
    call.run_id = ctx->run_id;
    call.stage_id = stage->stage_id;
    call.owner_agent_id = stage->owner_agent_id;
    call.request = ctx->request;
    call.prior_artifact_json = prior_artifact_json;
    call.prior_output_digest = prior_digest;
    call.url = ctx->url;
    call.model = ctx->model;
    call.stage_index = (int)stage_index;
    call.max_tokens = ctx->max_tokens;
    call.verbose = ctx->verbose;
    call.temperature = ctx->temperature;
    fn = strcmp(ctx->provider_name, "llama") == 0 ? llama_provider : mock_provider;

    if (invoke_provider(fn, &call, ctx->retries, &cand_json,
                        err, err_size) != 0) {
        goto cleanup;
    }
    if (strlen(cand_json) > GF5_ARTIFACT_MAX_BYTES) {
        failf(err, err_size, "stage %s artifact exceeds %u-byte limit",
              stage->stage_id, (unsigned)GF5_ARTIFACT_MAX_BYTES);
        goto cleanup;
    }
    if (validate_envelope(cand_json, strlen(cand_json), 0, ctx->run_id,
                          stage->stage_id, 0, &cand_root, &art,
                          err, err_size) != 0) {
        goto cleanup;
    }
    free(cand_json);
    cand_json = NULL;

    if (stage_index == GF5_TEAM_STAGE_COUNT - 1) {
        char verdict[32];
        char derr[128];
        int qp = 0;
        int qt = 0;
        const gf5_json_t *dev_payload;

        if (!prior_artifact_json) {
            failf(err, err_size, "QA stage has no developer artifact");
            goto cleanup;
        }
        if (gf5_json_parse(prior_artifact_json, strlen(prior_artifact_json),
                           &dev_root, derr, sizeof(derr)) != 0) {
            failf(err, err_size, "cannot parse developer artifact for QA: %s",
                  derr);
            goto cleanup;
        }
        dev_payload = gf5_json_object_get(dev_root, "payload");
        if (!dev_payload || !gf5_json_is_object(dev_payload)) {
            failf(err, err_size, "developer artifact has no object payload");
            goto cleanup;
        }
        if (deterministic_qa(dev_payload, prior_digest, art.summary,
                             &det_payload_json, verdict, sizeof(verdict),
                             &qp, &qt, err, err_size) != 0) {
            goto cleanup;
        }
        if (gf5_json_parse(det_payload_json, strlen(det_payload_json),
                           &det_root, derr, sizeof(derr)) != 0) {
            failf(err, err_size, "cannot parse deterministic QA payload: %s",
                  derr);
            goto cleanup;
        }
        free(det_payload_json);
        det_payload_json = NULL;
        art.payload = det_root;
        snprintf(art.status, sizeof(art.status), "%s", verdict);
        snprintf(art.summary, sizeof(art.summary),
                 "Deterministic QA: %d/%d checks passed; verdict %s.",
                 qp, qt, verdict);
        if (qa_passed) *qa_passed = qp;
        if (qa_total) *qa_total = qt;
    }

    if (compute_output_digest(&art, input_digest, &output_digest,
                              err, err_size) != 0) {
        goto cleanup;
    }
    digest_to_hex(output_digest, outhex);
    if (build_artifact_json(&art, input_digest, output_digest, &stage_json,
                            &stage_json_len, err, err_size) != 0) {
        goto cleanup;
    }
    n = snprintf(artifact_path, sizeof(artifact_path),
                 "%s/stage-%02zu-%s.json", ctx->root_dir,
                 stage_index + 1, stage->stage_id);
    if (n <= 0 || (size_t)n >= sizeof(artifact_path)) {
        failf(err, err_size, "artifact path too long");
        goto cleanup;
    }
    if (write_file_atomic(artifact_path, stage_json, stage_json_len,
                          err, err_size) != 0) {
        goto cleanup;
    }

    ctx->manifest->completed_stages = (int)stage_index + 1;
    snprintf(ctx->manifest->last_output_digest,
             sizeof(ctx->manifest->last_output_digest), "%s", outhex);
    snprintf(ctx->manifest->status, sizeof(ctx->manifest->status), "running");
    if (write_manifest(ctx->root_dir, ctx->manifest, err, err_size) != 0) {
        goto cleanup;
    }
    if (journal_stage(ctx->journal_path, ctx->run_id, (int)stage_index + 1,
                      stage->stage_id, art.status, outhex,
                      err, err_size) != 0) {
        goto cleanup;
    }
    ob_append_fmt(report,
                  "%zu/%u %s owner=%s status=%s input_digest=%s output_digest=%s\n",
                  stage_index + 1, (unsigned)GF5_TEAM_STAGE_COUNT,
                  stage->stage_id, stage->owner_agent_id, art.status,
                  inhex, outhex);
    if (report->oom) {
        failf(err, err_size, "out of memory building run report");
        goto cleanup;
    }

    *next_artifact_json = stage_json;
    stage_json = NULL;
    snprintf(out_digest, 32, "%s", outhex);
    snprintf(out_status, out_status_size, "%s", art.status);
    rc = 0;

cleanup:
    free(cand_json);
    gf5_json_free(cand_root);
    gf5_json_free(dev_root);
    gf5_json_free(det_root);
    free(det_payload_json);
    free(stage_json);
    return rc;
}

static int canonical_equal(const gf5_json_t *a, const gf5_json_t *b,
                           char *err, size_t err_size) {
    size_t na = gf5_json_write_canonical(a, NULL, 0);
    size_t nb = gf5_json_write_canonical(b, NULL, 0);
    char *ba;
    char *bb;
    int same;

    if (na != nb) {
        return 0;
    }
    ba = (char *)malloc(na + 1);
    bb = (char *)malloc(nb + 1);
    if (!ba || !bb) {
        free(ba);
        free(bb);
        failf(err, err_size, "out of memory comparing canonical JSON");
        return -1;
    }
    gf5_json_write_canonical(a, ba, na + 1);
    gf5_json_write_canonical(b, bb, nb + 1);
    same = memcmp(ba, bb, na) == 0;
    free(ba);
    free(bb);
    return same;
}

static int load_stored_stage(const char *root_dir, size_t stage_index,
                             const char *run_id, const char *request,
                             const char *prior_json, const char *prior_digest,
                             char **out_json, char *out_digest,
                             size_t out_digest_size, char *out_status,
                             size_t out_status_size, int *qa_passed,
                             int *qa_total, char *err, size_t err_size) {
    const stage_spec_t *stage = &gf5_stages[stage_index];
    char path[GF5_PATH_MAX];
    char *text = NULL;
    size_t text_len = 0;
    gf5_json_t *root = NULL;
    artifact_t art;
    uint64_t input_digest = 0;
    int n;
    int rc = -1;

    *out_json = NULL;
    out_digest[0] = '\0';
    out_status[0] = '\0';
    if (qa_passed) *qa_passed = 0;
    if (qa_total) *qa_total = 0;
    memset(&art, 0, sizeof(art));

    if (compute_input_digest(run_id, stage->stage_id, request, prior_digest,
                             &input_digest, err, err_size) != 0) {
        return -1;
    }
    n = snprintf(path, sizeof(path), "%s/stage-%02zu-%s.json", root_dir,
                 stage_index + 1, stage->stage_id);
    if (n <= 0 || (size_t)n >= sizeof(path)) {
        return failf(err, err_size, "stored artifact path too long");
    }
    if (read_file_bounded(path, GF5_ARTIFACT_MAX_BYTES, &text, &text_len,
                          err, err_size) != 0) {
        return -1;
    }
    if (validate_envelope(text, text_len, 1, run_id, stage->stage_id,
                          input_digest, &root, &art, err, err_size) != 0) {
        goto cleanup;
    }
    if (stage_index == GF5_TEAM_STAGE_COUNT - 1) {
        gf5_json_t *dev_root = NULL;
        gf5_json_t *det_root = NULL;
        const gf5_json_t *dev_payload;
        const gf5_json_t *msum;
        const char *model_summary;
        size_t msum_len = 0;
        const char *ms;
        char *det_json = NULL;
        char verdict[32];
        char derr[256];
        int qp = 0;
        int qt = 0;
        int cmp;

        if (!prior_json || !prior_digest) {
            failf(err, err_size, "stored QA artifact without developer artifact");
            goto cleanup;
        }
        if (gf5_json_parse(prior_json, strlen(prior_json), &dev_root,
                           derr, sizeof(derr)) != 0) {
            failf(err, err_size, "stored developer artifact unreadable: %s", derr);
            goto cleanup;
        }
        dev_payload = gf5_json_object_get(dev_root, "payload");
        if (!dev_payload || !gf5_json_is_object(dev_payload)) {
            gf5_json_free(dev_root);
            failf(err, err_size, "stored developer artifact has no object payload");
            goto cleanup;
        }
        msum = gf5_json_object_get(art.payload, "model_summary");
        if (!msum || !gf5_json_is_string(msum)) {
            gf5_json_free(dev_root);
            failf(err, err_size, "stored QA payload has no model_summary string");
            goto cleanup;
        }
        ms = gf5_json_string(msum, &msum_len);
        if (!ms || memchr(ms, '\0', msum_len) != NULL) {
            gf5_json_free(dev_root);
            failf(err, err_size, "stored QA model_summary is invalid");
            goto cleanup;
        }
        model_summary = (char *)malloc(msum_len + 1);
        if (!model_summary) {
            gf5_json_free(dev_root);
            failf(err, err_size, "out of memory validating stored QA artifact");
            goto cleanup;
        }
        memcpy((char *)model_summary, ms, msum_len);
        ((char *)model_summary)[msum_len] = '\0';
        if (deterministic_qa(dev_payload, prior_digest, model_summary,
                             &det_json, verdict, sizeof(verdict), &qp, &qt,
                             err, err_size) != 0) {
            free((char *)model_summary);
            gf5_json_free(dev_root);
            goto cleanup;
        }
        free((char *)model_summary);
        if (gf5_json_parse(det_json, strlen(det_json), &det_root, derr,
                           sizeof(derr)) != 0) {
            free(det_json);
            gf5_json_free(dev_root);
            failf(err, err_size, "cannot parse recomputed QA payload: %s", derr);
            goto cleanup;
        }
        free(det_json);
        cmp = canonical_equal(det_root, art.payload, err, err_size);
        gf5_json_free(det_root);
        gf5_json_free(dev_root);
        if (cmp < 0) {
            goto cleanup;
        }
        if (cmp == 0) {
            failf(err, err_size,
                  "stored QA payload does not match deterministic QA recomputation");
            goto cleanup;
        }
        if (strcmp(art.status, verdict) != 0) {
            failf(err, err_size,
                  "stored QA status %s does not match deterministic verdict %s",
                  art.status, verdict);
            goto cleanup;
        }
        if (qa_passed) *qa_passed = qp;
        if (qa_total) *qa_total = qt;
    }

    if (out_digest_size < 19 || strlen(art.status) >= out_status_size) {
        failf(err, err_size, "output buffers too small for stored stage");
        goto cleanup;
    }
    digest_to_hex(art.output_digest, out_digest);
    snprintf(out_status, out_status_size, "%s", art.status);
    *out_json = text;
    text = NULL;
    rc = 0;

cleanup:
    gf5_json_free(root);
    free(text);
    return rc;
}

int gf5_run_buf(const char *provider, const char *run_id, const char *run_dir,
                const char *request, const char *url, const char *model,
                int max_tokens, double temperature, int resume, int retries,
                int verbose, char *out, size_t out_size, size_t *out_len,
                char *err, size_t err_size) {
    const char *provider_name = provider ? provider : "mock";
    const char *url_s = (url && *url) ? url : GF5_DEFAULT_LLM_URL;
    const char *model_s = (model && *model) ? model : GF5_DEFAULT_LLM_MODEL;
    char root_dir[GF5_PATH_MAX];
    char manifest_path[GF5_PATH_MAX];
    char journal_path[GF5_PATH_MAX];
    manifest_t manifest;
    run_ctx_t ctx;
    orbuf_t report;
    char *prior_json = NULL;
    char prior_digest[32];
    char prior_status[32];
    int qa_passed = 0;
    int qa_total = 0;
    int completed = 0;
    int resume_validated = 0;
    size_t stage_index;
    int rc = -1;

    if (out && out_size > 0) {
        out[0] = '\0';
    }
    if (out_len) {
        *out_len = 0;
    }
    if (err && err_size > 0) {
        err[0] = '\0';
    }
    memset(&manifest, 0, sizeof(manifest));
    memset(&ctx, 0, sizeof(ctx));
    prior_digest[0] = '\0';
    prior_status[0] = '\0';
    ob_init(&report);

    if (strcmp(provider_name, "mock") != 0 &&
        strcmp(provider_name, "llama") != 0) {
        failf(err, err_size, "unknown provider %s (expected mock or llama)",
              provider_name);
        goto cleanup;
    }
    if (validate_run_id(run_id) != 0) {
        failf(err, err_size, "invalid run id (allowed: [A-Za-z0-9._-], 1..64 chars)");
        goto cleanup;
    }
    if (!run_dir || !*run_dir || strlen(run_dir) >= GF5_PATH_MAX / 2) {
        failf(err, err_size, "run directory is missing or too long");
        goto cleanup;
    }
    if (!request) {
        failf(err, err_size, "request must not be null");
        goto cleanup;
    }
    if (strlen(request) > GF5_REQUEST_MAX_BYTES) {
        failf(err, err_size, "request exceeds %u-byte limit",
              (unsigned)GF5_REQUEST_MAX_BYTES);
        goto cleanup;
    }
    if (max_tokens <= 0) {
        max_tokens = GF5_RUN_DEFAULT_MAX_TOKENS;
    }
    if (max_tokens > 1000000) {
        failf(err, err_size, "max_tokens %d exceeds limit", max_tokens);
        goto cleanup;
    }
    if (retries < 0) {
        retries = 0;
    }
    if (retries > 8) {
        retries = 8;
    }

    if (path_join(root_dir, sizeof(root_dir), run_dir, run_id) != 0) {
        failf(err, err_size, "run directory path is too long");
        goto cleanup;
    }
    if (path_join(manifest_path, sizeof(manifest_path), root_dir,
                  "manifest.json") != 0 ||
        path_join(journal_path, sizeof(journal_path), root_dir,
                  "journal.jsonl") != 0) {
        failf(err, err_size, "run journal path is too long");
        goto cleanup;
    }

    if (resume) {
        char merr[256];
        uint64_t req_hash;
        char req_hex[19];

        if (!file_exists(manifest_path)) {
            failf(err, err_size, "cannot resume: %s does not exist",
                  manifest_path);
            goto cleanup;
        }
        if (manifest_parse_file(manifest_path, &manifest, err, err_size) != 0) {
            goto cleanup;
        }
        if (strcmp(manifest.run_id, run_id) != 0) {
            failf(err, err_size, "manifest run_id does not match requested run id");
            goto cleanup;
        }
        req_hash = hash_bytes(request, strlen(request));
        digest_to_hex(req_hash, req_hex);
        if (strcasecmp(manifest.request_digest, req_hex) != 0 ||
            strcmp(manifest.request, request) != 0) {
            failf(err, err_size,
                  "resume request does not match persisted manifest request");
            goto cleanup;
        }
        if (strcmp(manifest.provider, provider_name) != 0) {
            failf(err, err_size, "resume provider %s does not match manifest %s",
                  provider_name, manifest.provider);
            goto cleanup;
        }
        char resume_stage_status[GF5_TEAM_STAGE_COUNT][32] = {{0}};
        char resume_stage_digest[GF5_TEAM_STAGE_COUNT][32] = {{0}};
        completed = manifest.completed_stages;
        for (stage_index = 0; stage_index < (size_t)completed; stage_index++) {
            char next_digest[32];
            char next_status[32];
            char *next_json = NULL;
            uint64_t in_hash = 0;
            char in_hex[19];
            int qp = 0;
            int qt = 0;

            merr[0] = '\0';
            if (compute_input_digest(run_id, gf5_stages[stage_index].stage_id,
                                     request, prior_digest, &in_hash,
                                     merr, sizeof(merr)) != 0) {
                failf(err, err_size, "resume digest error: %s", merr);
                goto cleanup;
            }
            digest_to_hex(in_hash, in_hex);
            if (load_stored_stage(root_dir, stage_index, run_id, request,
                                  prior_json, prior_digest, &next_json,
                                  next_digest, sizeof(next_digest),
                                  next_status, sizeof(next_status),
                                  &qp, &qt, merr, sizeof(merr)) != 0) {
                failf(err, err_size, "resume validation failed at stage %zu (%s): %s",
                      stage_index + 1, gf5_stages[stage_index].stage_id, merr);
                goto cleanup;
            }
            free(prior_json);
            prior_json = next_json;
            snprintf(prior_digest, sizeof(prior_digest), "%s", next_digest);
            snprintf(prior_status, sizeof(prior_status), "%s", next_status);
            snprintf(resume_stage_status[stage_index], sizeof(resume_stage_status[stage_index]), "%s", next_status);
            snprintf(resume_stage_digest[stage_index], sizeof(resume_stage_digest[stage_index]), "%s", next_digest);
            if (stage_index == GF5_TEAM_STAGE_COUNT - 1) {
                qa_passed = qp;
                qa_total = qt;
            }
            ob_append_fmt(&report,
                "%zu/%u %s owner=%s status=%s input_digest=%s output_digest=%s\n",
                stage_index + 1, (unsigned)GF5_TEAM_STAGE_COUNT,
                gf5_stages[stage_index].stage_id,
                gf5_stages[stage_index].owner_agent_id,
                prior_status, in_hex, prior_digest);
            if (report.oom) {
                failf(err, err_size, "out of memory building resume report");
                goto cleanup;
            }
        }
        if (completed == 0) {
            if (manifest.last_output_digest[0] != '\0') {
                failf(err, err_size, "manifest has digest without completed stages");
                goto cleanup;
            }
        } else if (strcasecmp(manifest.last_output_digest, prior_digest) != 0) {
            failf(err, err_size,
                  "manifest last_output_digest does not match validated stage chain");
            goto cleanup;
        }
        if (completed == (int)GF5_TEAM_STAGE_COUNT) {
            if (strcmp(prior_status, "pass") != 0 &&
                strcmp(prior_status, "fail") != 0 &&
                strcmp(prior_status, "needs_revision") != 0) {
                failf(err, err_size, "QA status %s is not final", prior_status);
                goto cleanup;
            }
            if (strcmp(manifest.status, prior_status) != 0) {
                failf(err, err_size,
                      "manifest final status %s does not match QA status %s",
                      manifest.status, prior_status);
                goto cleanup;
            }
        } else if (strcmp(manifest.status, "running") != 0 &&
                   strcmp(manifest.status, "failed") != 0) {
            failf(err, err_size,
                  "manifest status %s is invalid for %d completed stages",
                  manifest.status, completed);
            goto cleanup;
        }
        if (journal_validate_resume(journal_path, run_id, completed, manifest.status,
                                    resume_stage_status, resume_stage_digest,
                                    merr, sizeof(merr)) != 0) {
            failf(err, err_size, "resume journal validation failed: %s", merr);
            goto cleanup;
        }
        if (journal_simple(journal_path, "run_resumed", run_id,
                           manifest.status, completed, err, err_size) != 0) {
            goto cleanup;
        }
        resume_validated = 1;
    } else {
        if (file_exists(manifest_path) || file_exists(journal_path)) {
            failf(err, err_size,
                  "run journal already exists at %s; use --resume or a new run id",
                  root_dir);
            goto cleanup;
        }
        if (mkdir_p(root_dir, err, err_size) != 0) {
            goto cleanup;
        }
        manifest_init(&manifest, run_id, request, provider_name);
        if (!manifest.request || !manifest.request_digest[0]) {
            failf(err, err_size, "out of memory initializing manifest");
            goto cleanup;
        }
        if (write_manifest(root_dir, &manifest, err, err_size) != 0) {
            goto cleanup;
        }
        if (journal_simple(journal_path, "run_started", run_id, "running", 0,
                           err, err_size) != 0) {
            goto cleanup;
        }
        completed = 0;
    }

    ctx.provider_name = provider_name;
    ctx.run_id = run_id;
    ctx.request = request;
    ctx.url = url_s;
    ctx.model = model_s;
    ctx.max_tokens = max_tokens;
    ctx.temperature = temperature;
    ctx.retries = retries;
    ctx.verbose = verbose;
    ctx.root_dir = root_dir;
    ctx.journal_path = journal_path;
    ctx.manifest = &manifest;

    for (stage_index = (size_t)completed;
         stage_index < GF5_TEAM_STAGE_COUNT; stage_index++) {
        char next_digest[32];
        char next_status[32];
        char *next_json = NULL;
        int qp = 0;
        int qt = 0;

        if (process_stage(&ctx, stage_index, prior_json, prior_digest,
                          &next_json, next_digest, next_status,
                          sizeof(next_status), &qp, &qt, &report,
                          err, err_size) != 0) {
            char jerr[256];
            snprintf(manifest.status, sizeof(manifest.status), "failed");
            if (write_manifest(root_dir, &manifest, jerr, sizeof(jerr)) != 0) {
                /* keep original error */
            }
            if (journal_simple(journal_path, "run_failed", run_id, "failed",
                               manifest.completed_stages, jerr,
                               sizeof(jerr)) != 0) {
                /* keep original error */
            }
            goto cleanup;
        }
        free(prior_json);
        prior_json = next_json;
        snprintf(prior_digest, sizeof(prior_digest), "%s", next_digest);
        snprintf(prior_status, sizeof(prior_status), "%s", next_status);
        if (stage_index == GF5_TEAM_STAGE_COUNT - 1) {
            qa_passed = qp;
            qa_total = qt;
        }
        completed = (int)stage_index + 1;
    }

    if (strcmp(prior_status, "pass") != 0 &&
        strcmp(prior_status, "fail") != 0 &&
        strcmp(prior_status, "needs_revision") != 0) {
        failf(err, err_size, "QA did not produce a final verdict (got %s)",
              prior_status[0] ? prior_status : "none");
        goto cleanup;
    }
    if (qa_total <= 0) {
        failf(err, err_size, "QA produced no deterministic checks");
        goto cleanup;
    }
    manifest.completed_stages = (int)GF5_TEAM_STAGE_COUNT;
    snprintf(manifest.status, sizeof(manifest.status), "%s", prior_status);
    snprintf(manifest.last_output_digest,
             sizeof(manifest.last_output_digest), "%s", prior_digest);
    if (write_manifest(root_dir, &manifest, err, err_size) != 0) {
        goto cleanup;
    }
    if (journal_simple(journal_path, "run_finished", run_id, prior_status,
                       (int)GF5_TEAM_STAGE_COUNT, err, err_size) != 0) {
        goto cleanup;
    }
    ob_append_fmt(&report, "run_status=%s qa_checks=%d/%d\n",
                  prior_status, qa_passed, qa_total);
    if (report.oom) {
        failf(err, err_size, "out of memory finalizing run report");
        goto cleanup;
    }
    if (out_len) {
        *out_len = ob_emit(&report, out, out_size);
    } else {
        ob_emit(&report, out, out_size);
    }
    (void)resume_validated;
    rc = 0;

cleanup:
    if (rc != 0) {
        if (out_len) {
            *out_len = ob_emit(&report, out, out_size);
        } else {
            ob_emit(&report, out, out_size);
        }
    }
    ob_free(&report);
    free(prior_json);
    manifest_free(&manifest);
    return rc;
}
