/*
 * GammaFold 5 — deterministic structural JSON fuzz / conformance harness.
 *
 * Exercises the strict parser and canonical writer with a malformed corpus,
 * boundary tests, and deterministic xorshift64 mutation/random fuzzing.
 * Every accepted document must survive canonical serialization and reparse
 * to the byte-identical canonical form.
 */
#include "gf5_json.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks;
static int failures;

static void check(int cond, const char *name) {
    checks++;
    if (!cond) {
        failures++;
        fprintf(stderr, "fuzz_json FAIL: %s\n", name);
    }
}

static int parse_ok(const char *text, size_t len) {
    gf5_json_t *root = NULL;
    char err[256];

    if (gf5_json_parse(text, len, &root, err, sizeof(err)) != 0) {
        return 0;
    }
    gf5_json_free(root);
    return 1;
}

static int parse_reject(const char *text, size_t len) {
    gf5_json_t *root = NULL;
    char err[256];

    err[0] = '\0';
    if (gf5_json_parse(text, len, &root, err, sizeof(err)) == 0) {
        gf5_json_free(root);
        return 0;
    }
    return root == NULL && err[0] != '\0';
}

static char *canonicalize(const char *text, size_t len, size_t *out_len) {
    gf5_json_t *root = NULL;
    char err[256];
    char *buf;
    size_t need;

    if (gf5_json_parse(text, len, &root, err, sizeof(err)) != 0) {
        return NULL;
    }
    need = gf5_json_write_canonical(root, NULL, 0);
    buf = (char *)malloc(need + 1);
    if (!buf) {
        gf5_json_free(root);
        return NULL;
    }
    if (gf5_json_write_canonical(root, buf, need + 1) != need) {
        free(buf);
        gf5_json_free(root);
        return NULL;
    }
    gf5_json_free(root);
    if (out_len) {
        *out_len = need;
    }
    return buf;
}

static void expect_canonical(const char *input, size_t input_len,
                             const char *expected, const char *name) {
    size_t got_len = 0;
    char *got = canonicalize(input, input_len, &got_len);

    if (!got) {
        check(0, name);
        return;
    }
    check(strlen(expected) == got_len && memcmp(got, expected, got_len) == 0,
          name);
    if (strlen(expected) != got_len || memcmp(got, expected, got_len) != 0) {
        fprintf(stderr, "  input:    %.*s\n  expected: %s\n  got:      %.*s\n",
                (int)input_len, input, expected, (int)got_len, got);
    }
    free(got);
}

static void expect_canon_str(const char *input, const char *expected,
                             const char *name) {
    expect_canonical(input, strlen(input), expected, name);
}

static void roundtrip_stable(const char *data, size_t len,
                             unsigned long long seed, int *accepted) {
    size_t c1_len = 0;
    char *c1 = canonicalize(data, len, &c1_len);

    if (!c1) {
        *accepted = 0;
        return;
    }
    *accepted = 1;
    {
        size_t c2_len = 0;
        char *c2 = canonicalize(c1, c1_len, &c2_len);
        check(c2 != NULL, "canonical output reparses");
        if (c2) {
            check(c1_len == c2_len && memcmp(c1, c2, c1_len) == 0,
                  "canonical output is a fixed point");
            free(c2);
        }
    }
    (void)seed;
    free(c1);
}

static uint64_t rng_next(uint64_t *state) {
    uint64_t x = *state;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    *state = x;
    return x;
}

int main(void) {
    static const struct {
        const char *input;
        const char *expected;
    } canon_cases[] = {
        { "null", "null" },
        { "  true \n", "true" },
        { "false", "false" },
        { "0", "0" },
        { "-0", "-0" },
        { "123.450e+2", "123.450e+2" },
        { "1E-3", "1E-3" },
        { "\"a\\u0041\\n\"", "\"aA\\n\"" },
        { "\"a\\/b\"", "\"a/b\"" },
        { "\"a\\u0000b\"", "\"a\\u0000b\"" },
        { "\"\\u00e9\\u20ac\"", "\"\xC3\xA9\xE2\x82\xAC\"" },
        { "\"\\ud83d\\ude00\"", "\"\xF0\x9F\x98\x80\"" },
        { "{\"b\":1,\"a\":[2,3,{\"z\":null,\"y\":false}]}",
          "{\"a\":[2,3,{\"y\":false,\"z\":null}],\"b\":1}" },
        { "[ ]", "[]" },
        { "{ }", "{}" },
        { "{\"nested\":{\"b\":\"x\",\"a\":\"y\"}}",
          "{\"nested\":{\"a\":\"y\",\"b\":\"x\"}}" }
    };
    static const char *const rejects[] = {
        "", " ", "\t\r\n", "{", "[", "}", "]",
        "{\"a\":1,}", "[1,]", "[,1]", "{\"a\":}", "{:1}",
        "{\"a\":01}", "{\"a\":-01}", "{\"a\":+1}", "{\"a\":.5}",
        "{\"a\":1.}", "{\"a\":1e}", "{\"a\":1e+}", "{\"a\":1e-}",
        "{\"a\":--1}", "{\"a\":1.2.3}", "{\"a\":0x10}",
        "\"abc", "\"\\x\"", "\"\\u12\"", "\"\\u12g4\"", "\"\\\"",
        "\"\\ud800\"", "\"\\udc00\"", "\"\\ud800\\ud800\"",
        "\"\\ud800x\"", "\"a\nb\"", "\"a\tb\"", "\"a\x01b\"",
        "{\"a\":1,\"a\":2}", "{\"a\":1,\"\\u0061\":2}",
        "{\"\\u0061\":1,\"a\":2}", "{} {}", "[1][2]", "true false",
        "truex", "tru", "nul", "falsee", "NaN", "Infinity", "-Infinity",
        "[1 2]", "{\"a\" 1}", "{\"a\":1 \"b\":2}", "{'a':1}",
        "[1,2,]", "{\"a\":1,,\"b\":2}", "// comment", "/* c */ null",
        "01", "+1", ".5", "1.", "1e", "0x1", "1_000"
    };
    static const char *const seeds[] = {
        "{\"a\":1,\"b\":[true,false,null],\"c\":\"hello\\nworld\"}",
        "[0,-12,3.5e2,\"\\ud83d\\ude00\",{\"z\":\"\\u0000\",\"y\":{}}]",
        "\"simple ascii string with \\\"quotes\\\" and \\\\ slashes\"",
        "{\"nested\":{\"deep\":[[[[{\"k\":[1,2,3,4,5]}]]]]},\"x\":false}",
        "[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]"
    };
    static const unsigned char bad_utf8[][8] = {
        { '"', 0xC0, 0xAF, '"', 0 },
        { '"', 0xC1, 0xBF, '"', 0 },
        { '"', 0xE0, 0x80, 0xAF, '"', 0 },
        { '"', 0xED, 0xA0, 0x80, '"', 0 },
        { '"', 0xF0, 0x80, 0x80, 0xAF, '"', 0 },
        { '"', 0xF4, 0x90, 0x80, 0x80, '"', 0 },
        { '"', 0xF5, 0x80, 0x80, 0x80, '"', 0 },
        { '"', 0x80, '"', 0 },
        { '"', 0xE2, 0x82, '"', 0 },
        { '"', 0xC3, '"', 0 }
    };
    size_t i;
    uint64_t rng = 0x9e3779b97f4a7c15ULL;
    int accepted;
    long accepted_mutations = 0;
    long accepted_random = 0;
    char deep_ok[100];
    char deep_bad[100];
    size_t pos = 0;
    size_t seed_count = sizeof(seeds) / sizeof(seeds[0]);

    for (i = 0; i < sizeof(canon_cases) / sizeof(canon_cases[0]); i++) {
        expect_canon_str(canon_cases[i].input, canon_cases[i].expected,
                         "canonical vector");
    }
    for (i = 0; i < sizeof(rejects) / sizeof(rejects[0]); i++) {
        check(parse_reject(rejects[i], strlen(rejects[i])), "reject malformed");
    }
    for (i = 0; i < sizeof(bad_utf8) / sizeof(bad_utf8[0]); i++) {
        check(parse_reject((const char *)bad_utf8[i],
                           strlen((const char *)bad_utf8[i])),
              "reject invalid UTF-8");
    }
    {
        char with_nul[] = { '"', 'a', '\0', 'b', '"' };
        check(parse_reject(with_nul, sizeof(with_nul)),
              "reject raw NUL in string");
        check(parse_reject("null\0garbage", 12),
              "reject trailing NUL/data outside string");
    }
    {
        gf5_json_t *ptr = NULL;
        check(gf5_json_parse(NULL, 0, NULL, NULL, 0) != 0,
              "reject NULL output pointer");
        check(gf5_json_parse("null", 4, &ptr, NULL, 0) == 0,
              "parse with NULL err buffer");
        gf5_json_free(ptr);
    }

    /* Depth boundary: 32 nested arrays accepted, 33 rejected. */
    for (i = 0; i < 32; i++) deep_ok[pos++] = '[';
    for (i = 0; i < 32; i++) deep_ok[pos++] = ']';
    deep_ok[pos] = '\0';
    check(parse_ok(deep_ok, strlen(deep_ok)), "depth 32 accepted");
    pos = 0;
    for (i = 0; i < 33; i++) deep_bad[pos++] = '[';
    for (i = 0; i < 33; i++) deep_bad[pos++] = ']';
    deep_bad[pos] = '\0';
    check(parse_reject(deep_bad, strlen(deep_bad)), "depth 33 rejected");

    /* Node limit: 100001 array elements must be rejected. */
    {
        size_t count = 100001;
        size_t cap = count * 2 + 4;
        char *big = (char *)malloc(cap);
        size_t p = 0;
        if (big) {
            big[p++] = '[';
            for (i = 0; i < count; i++) {
                if (i) big[p++] = ',';
                big[p++] = '0';
            }
            big[p++] = ']';
            check(parse_reject(big, p), "node limit rejected");
            free(big);
        } else {
            check(0, "allocate node limit input");
        }
    }

    /* Deterministic mutation fuzzing of valid seeds. */
    for (i = 0; i < seed_count; i++) {
        int iter;
        size_t base_len = strlen(seeds[i]);

        for (iter = 0; iter < 3000; iter++) {
            char buf[512];
            size_t len = base_len;
            int ops;
            int op_count;
            uint64_t r = rng_next(&rng);

            if (len > sizeof(buf)) len = sizeof(buf);
            memcpy(buf, seeds[i], len);
            op_count = 1 + (int)(r % 5);
            for (ops = 0; ops < op_count; ops++) {
                uint64_t v = rng_next(&rng);
                unsigned kind = (unsigned)(v % 5);
                size_t at = len ? (size_t)((v >> 8) % (len + 1)) : 0;

                if (kind == 0 && len > 0) {
                    if (at == len) at = len - 1;
                    buf[at] = (char)(rng_next(&rng) & 0xFF);
                } else if (kind == 1 && len > 0) {
                    len = at;
                } else if (kind == 2 && len < sizeof(buf) - 1) {
                    static const char mut_chars[] =
                        "{}[],:\"\\0123456789abcdefnulltrue-+e. ";
                    memmove(buf + at + 1, buf + at, len - at);
                    buf[at] = mut_chars[rng_next(&rng) %
                                        (sizeof(mut_chars) - 1)];
                    len++;
                } else if (kind == 3 && len > 0) {
                    if (at == len) at = len - 1;
                    memmove(buf + at, buf + at + 1, len - at - 1);
                    len--;
                } else if (kind == 4 && len > 0 && len < sizeof(buf) - 1) {
                    size_t take = 1 + (size_t)(rng_next(&rng) % (len < 8 ? len : 8));
                    if (at > len - take) at = len - take;
                    memmove(buf + at + take, buf + at, len - at);
                    memcpy(buf + at, buf + at + take, take);
                    len += take;
                }
            }
            roundtrip_stable(buf, len, r % 100000, &accepted);
            if (accepted) accepted_mutations++;
        }
    }

    /* Deterministic fully random inputs over JSON-ish + raw byte alphabet. */
    for (i = 0; i < 4000; i++) {
        char buf[96];
        size_t len = 1 + (size_t)(rng_next(&rng) % (sizeof(buf) - 1));
        size_t j;
        static const char alphabet[] =
            "{}[],:\"\\0123456789abcdefnultrse.-+E \t\n\x01\x7f\x80\xff";

        for (j = 0; j < len; j++) {
            buf[j] = alphabet[rng_next(&rng) % (sizeof(alphabet) - 1)];
        }
        roundtrip_stable(buf, len, i, &accepted);
        if (accepted) accepted_random++;
    }

    check(accepted_mutations > 0, "mutation corpus produced valid documents");
    check(accepted_random >= 0, "random corpus completed");

    if (failures) {
        fprintf(stderr, "fuzz_json: %d/%d checks FAILED\n", failures, checks);
        return 1;
    }
    printf("fuzz_json: %d checks passed (mutations accepted=%ld random accepted=%ld)\n",
           checks, accepted_mutations, accepted_random);
    return 0;
}
