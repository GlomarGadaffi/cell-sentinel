/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* SHA-256 and HMAC-SHA-256 against published vectors, plus length sweeps against CPython.
 * Sources of the expected values:
 *   HMAC cases 1-7: RFC 4231 section 4, https://www.rfc-editor.org/rfc/rfc4231
 *   SHA-256 "abc", 448-bit and 640-byte messages: RFC 6234 section 8.5, https://www.rfc-editor.org/rfc/rfc6234
 *   empty message, 896-bit message, limits and sweeps: CPython 3.12 hashlib and hmac */
#include "cell_record.h"

#include <stdio.h>
#include <string.h>

static int failures = 0;

#define CHECK(cond) \
    do { \
        if (!(cond)) { \
            failures++; \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        } \
    } while (0)

#define BIG 65537u

static uint8_t pat[BIG]; /* pat[i] = (i * 7 + 3) & 0xFF */

static int nibble(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    return -1;
}

static bool hex_is(const uint8_t *got, size_t n, const char *hex)
{
    size_t i;
    if (strlen(hex) != 2u * n) {
        return false;
    }
    for (i = 0; i < n; i++) {
        if (got[i] != (uint8_t)(nibble(hex[2u * i]) * 16 + nibble(hex[2u * i + 1u]))) {
            return false;
        }
    }
    return true;
}

static bool all_zero(const uint8_t *p, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) {
        if (p[i] != 0u) {
            return false;
        }
    }
    return true;
}

static void sha_is(const char *msg, size_t len, const char *hex)
{
    uint8_t out[CS_SHA256_LEN];
    memset(out, 0xAA, sizeof out);
    CHECK(cs_sha256((const uint8_t *)msg, len, out) == CS_OK);
    CHECK(hex_is(out, sizeof out, hex));
}

static void test_sha_published(void)
{
    static char block640[640];
    size_t i;
    const char *m448 = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    const char *m896 = "abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmnoijklmnopjklmnopqklmno"
                       "pqrlmnopqrsmnopqrstnopqrstu";
    for (i = 0; i < sizeof block640; i++) {
        block640[i] = (char)('0' + (i % 8u));
    }
    sha_is("", 0u, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    sha_is("abc", 3u, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    sha_is(m448, strlen(m448), "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    sha_is(m896, strlen(m896), "cf5b16a778af8380036ce59e7b0492370b249b11e8f07a51afac45037afee9d1");
    sha_is(block640, sizeof block640, "594847328451bdfa85056225462cc1d867d877fb388df0ce35f25ab5562bfbb5");
}

static void hmac_is(const uint8_t *key, size_t key_len, const void *data, size_t len, size_t cmp,
                    const char *hex)
{
    uint8_t out[CS_SHA256_LEN];
    memset(out, 0xAA, sizeof out);
    CHECK(cs_hmac_sha256(key, key_len, (const uint8_t *)data, len, out) == CS_OK);
    CHECK(hex_is(out, cmp, hex));
}

static void test_rfc4231(void)
{
    uint8_t k[131];
    uint8_t d[50];
    size_t i;
    const char *d6 = "Test Using Larger Than Block-Size Key - Hash Key First";
    const char *d7 = "This is a test using a larger than block-size key and a larger than block-size data."
                     " The key needs to be hashed before being used by the HMAC algorithm.";

    memset(k, 0x0b, 20u);
    hmac_is(k, 20u, "Hi There", 8u, 32u, "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7");
    hmac_is((const uint8_t *)"Jefe", 4u, "what do ya want for nothing?", 28u, 32u,
            "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
    memset(k, 0xaa, 20u);
    memset(d, 0xdd, sizeof d);
    hmac_is(k, 20u, d, sizeof d, 32u, "773ea91e36800e46854db8ebd09181a72959098b3ef8c122d9635514ced565fe");
    for (i = 0; i < 25u; i++) {
        k[i] = (uint8_t)(i + 1u);
    }
    memset(d, 0xcd, sizeof d);
    hmac_is(k, 25u, d, sizeof d, 32u, "82558a389a443c0ea4cc819899f2083a85f0faa3e578f8077a2e3ff46729665b");
    memset(k, 0x0c, 20u);
    hmac_is(k, 20u, "Test With Truncation", 20u, 16u, "a3b6167473100ee06e0c796c2955552b");
    memset(k, 0xaa, sizeof k);
    hmac_is(k, sizeof k, d6, strlen(d6), 32u, "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54");
    hmac_is(k, sizeof k, d7, strlen(d7), 32u, "9b09ffa71b942fcb27635fbcd5b0e944bfdc63644f0713938a7f51535c3a35e2");
}

/* Every length across several block and padding boundaries; the 32 results are hashed together. */
static void test_sweeps(void)
{
    static uint8_t all[201u * CS_SHA256_LEN];
    size_t n;

    for (n = 0; n <= 200u; n++) {
        CHECK(cs_sha256(pat, n, all + n * CS_SHA256_LEN) == CS_OK);
    }
    sha_is((const char *)all, 201u * CS_SHA256_LEN,
           "3275febb4612d86d586eb9f11cd21e648a9fc7d95e0f6b8d362786e28c9c5b79");

    for (n = 0; n <= 140u; n++) {
        CHECK(cs_hmac_sha256(pat, n, pat, 100u, all + n * CS_SHA256_LEN) == CS_OK);
    }
    sha_is((const char *)all, 141u * CS_SHA256_LEN,
           "f9cb04df3f4930acbbcb3f5097bb474ff95ba5a1015af406981c5f6f9ba9b328");

    for (n = 0; n <= 200u; n++) {
        CHECK(cs_hmac_sha256(pat, 32u, pat, n, all + n * CS_SHA256_LEN) == CS_OK);
    }
    sha_is((const char *)all, 201u * CS_SHA256_LEN,
           "7a872271eb180fc7a14bca126e83e1a99bd7a98add89bf421ed7c4c12b78573f");
}

static void test_limits_and_args(void)
{
    uint8_t out[CS_SHA256_LEN];
    uint8_t buf[64];

    sha_is((const char *)pat, 65536u, "510b126e1d4ced49107fe4ab03ee54cb1c8e4caf6064e1dd29c48d4a3e74c38b");
    hmac_is(pat, 65536u, pat, 65536u, 32u, "aae8ddde45cae7473ca5325dcb0093061070afaed9bc80afc46666a7c523926d");

    memset(out, 0xAA, sizeof out);
    CHECK(cs_sha256(pat, 65537u, out) == CS_ERR_ARG);
    CHECK(all_zero(out, sizeof out));
    memset(out, 0xAA, sizeof out);
    CHECK(cs_sha256(NULL, 1u, out) == CS_ERR_ARG);
    CHECK(all_zero(out, sizeof out));
    CHECK(cs_sha256(pat, 1u, NULL) == CS_ERR_ARG);
    CHECK(cs_sha256(NULL, 0u, out) == CS_OK);
    CHECK(hex_is(out, sizeof out, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));

    memset(out, 0xAA, sizeof out);
    CHECK(cs_hmac_sha256(pat, 65537u, pat, 1u, out) == CS_ERR_ARG);
    CHECK(all_zero(out, sizeof out));
    memset(out, 0xAA, sizeof out);
    CHECK(cs_hmac_sha256(pat, 1u, pat, 65537u, out) == CS_ERR_ARG);
    CHECK(all_zero(out, sizeof out));
    memset(out, 0xAA, sizeof out);
    CHECK(cs_hmac_sha256(NULL, 1u, pat, 1u, out) == CS_ERR_ARG);
    CHECK(all_zero(out, sizeof out));
    memset(out, 0xAA, sizeof out);
    CHECK(cs_hmac_sha256(pat, 1u, NULL, 1u, out) == CS_ERR_ARG);
    CHECK(all_zero(out, sizeof out));
    CHECK(cs_hmac_sha256(pat, 1u, pat, 1u, NULL) == CS_ERR_ARG);
    CHECK(cs_hmac_sha256(pat, 1u, NULL, 0u, out) == CS_OK);

    /* The output may overlay the input. */
    memcpy(buf, "abc", 3u);
    CHECK(cs_sha256(buf, 3u, buf) == CS_OK);
    CHECK(hex_is(buf, 32u, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
}

int main(void)
{
    size_t i;
    for (i = 0; i < BIG; i++) {
        pat[i] = (uint8_t)(i * 7u + 3u);
    }
    test_sha_published();
    test_rfc4231();
    test_sweeps();
    test_limits_and_args();
    printf("cell_record_hmac_test: %d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
