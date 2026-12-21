/*
 * GammaFold 5 — strict structural JSON parser and canonical writer.
 *
 * No external library. The parser is recursive-descent with hard limits on
 * nesting depth, node count and input size. It rejects duplicate object keys,
 * invalid UTF-8/escapes, unpaired surrogates, malformed numbers and trailing
 * garbage. Canonical output is deterministic: object keys sorted by byte
 * order, no insignificant whitespace, stable string escaping.
 */
#ifndef GAMMAFOLD5_GF5_JSON_H
#define GAMMAFOLD5_GF5_JSON_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define GF5_JSON_MAX_DEPTH 32u
#define GF5_JSON_MAX_NODES 100000u

typedef enum {
    GF5_JSON_NULL = 0,
    GF5_JSON_BOOL,
    GF5_JSON_NUMBER,
    GF5_JSON_STRING,
    GF5_JSON_ARRAY,
    GF5_JSON_OBJECT
} gf5_json_type_t;

typedef struct gf5_json gf5_json_t;

gf5_json_type_t gf5_json_type(const gf5_json_t *value);
int gf5_json_is_null(const gf5_json_t *value);
int gf5_json_is_bool(const gf5_json_t *value);
int gf5_json_is_number(const gf5_json_t *value);
int gf5_json_is_string(const gf5_json_t *value);
int gf5_json_is_array(const gf5_json_t *value);
int gf5_json_is_object(const gf5_json_t *value);

/* Parse a complete JSON document. Returns 0 on success and stores a new DOM
 * in *out. Returns -1 on error, leaves *out NULL and fills err. */
int gf5_json_parse(const char *text, size_t len, gf5_json_t **out,
                   char *err, size_t err_size);

void gf5_json_free(gf5_json_t *value);

/* Object lookup by NUL-terminated key. Returns NULL when absent or if value
 * is not an object. Key must not contain embedded NULs. */
const gf5_json_t *gf5_json_object_get(const gf5_json_t *object, const char *key);

size_t gf5_json_object_count(const gf5_json_t *object);
const char *gf5_json_object_key_at(const gf5_json_t *object, size_t index,
                                   size_t *key_len);
const gf5_json_t *gf5_json_object_value_at(const gf5_json_t *object, size_t index);

size_t gf5_json_array_count(const gf5_json_t *array);
const gf5_json_t *gf5_json_array_get(const gf5_json_t *array, size_t index);

/* String accessors. Returns NULL for non-strings. *len receives byte length. */
const char *gf5_json_string(const gf5_json_t *value, size_t *len);
/* Returns 0 when the string contains no embedded NUL. */
int gf5_json_string_cstr(const gf5_json_t *value, const char **out);

int gf5_json_bool(const gf5_json_t *value, int *out);
int gf5_json_int64(const gf5_json_t *value, long long *out);
const char *gf5_json_number_raw(const gf5_json_t *value, size_t *len);

/* Canonical serialization. Returns required bytes (excluding NUL). If out is
 * non-NULL and out_size > 0, writes a NUL-terminated prefix. */
size_t gf5_json_write_canonical(const gf5_json_t *value, char *out,
                                size_t out_size);

/* Escape a byte range as a JSON string including surrounding quotes. */
size_t gf5_json_write_string(const char *bytes, size_t len, char *out,
                             size_t out_size);

#ifdef __cplusplus
}
#endif

#endif /* GAMMAFOLD5_GF5_JSON_H */
