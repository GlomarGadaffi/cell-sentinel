/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* SHA-256 (FIPS 180-4) and HMAC-SHA-256 (RFC 2104). No heap; the message schedule is kept in a 16-word
 * window to save stack. */
#include "cell_record.h"

#include <string.h>

#define SHA_BLOCK_LEN 64u
#define SHA_ROUNDS 64u
#define SHA_INPUT_MAX 65536u

typedef struct {
    uint32_t h[8];
    uint8_t block[SHA_BLOCK_LEN];
    uint32_t fill;  /* bytes waiting in block */
    uint32_t total; /* bytes taken in; at most SHA_BLOCK_LEN + SHA_INPUT_MAX */
} sha_ctx_t;

static const uint32_t sha_k[SHA_ROUNDS] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
};

/* A write the compiler may not remove: key material does not stay on the stack. */
static void wipe(void *p, size_t len)
{
    volatile uint8_t *b = (volatile uint8_t *)p;
    size_t i;
    for (i = 0u; i < len; i++) {
        b[i] = 0u;
    }
}

static uint32_t rotr(uint32_t x, uint32_t n)
{
    return (x >> n) | (x << (32u - n));
}

static void sha_compress(uint32_t h[8], const uint8_t block[SHA_BLOCK_LEN])
{
    uint32_t w[16];
    uint32_t v[8];
    uint32_t i;

    for (i = 0u; i < 16u; i++) {
        w[i] = ((uint32_t)block[4u * i] << 24) | ((uint32_t)block[4u * i + 1u] << 16)
               | ((uint32_t)block[4u * i + 2u] << 8) | (uint32_t)block[4u * i + 3u];
    }
    memcpy(v, h, sizeof v);
    for (i = 0u; i < SHA_ROUNDS; i++) {
        uint32_t t1;
        uint32_t t2;
        if (i >= 16u) {
            uint32_t x = w[(i + 1u) & 15u];
            uint32_t y = w[(i + 14u) & 15u];
            uint32_t s0 = rotr(x, 7u) ^ rotr(x, 18u) ^ (x >> 3);
            uint32_t s1 = rotr(y, 17u) ^ rotr(y, 19u) ^ (y >> 10);
            w[i & 15u] += s0 + w[(i + 9u) & 15u] + s1;
        }
        t1 = v[7] + (rotr(v[4], 6u) ^ rotr(v[4], 11u) ^ rotr(v[4], 25u)) + ((v[4] & v[5]) ^ (~v[4] & v[6]))
             + sha_k[i] + w[i & 15u];
        t2 = (rotr(v[0], 2u) ^ rotr(v[0], 13u) ^ rotr(v[0], 22u))
             + ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]));
        v[7] = v[6];
        v[6] = v[5];
        v[5] = v[4];
        v[4] = v[3] + t1;
        v[3] = v[2];
        v[2] = v[1];
        v[1] = v[0];
        v[0] = t1 + t2;
    }
    for (i = 0u; i < 8u; i++) {
        h[i] += v[i];
    }
}

static void sha_init(sha_ctx_t *c)
{
    static const uint32_t start[8] = { 0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                                       0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u };
    memcpy(c->h, start, sizeof c->h);
    memset(c->block, 0, sizeof c->block);
    c->fill = 0u;
    c->total = 0u;
}

/* len <= SHA_INPUT_MAX, checked by the public functions. data is not read when len is 0. */
static void sha_update(sha_ctx_t *c, const uint8_t *data, size_t len)
{
    size_t done = 0u;
    c->total += (uint32_t)len;
    while (done < len) { /* each pass takes at least one byte */
        size_t take = SHA_BLOCK_LEN - c->fill;
        if (take > len - done) {
            take = len - done;
        }
        memcpy(c->block + c->fill, data + done, take);
        c->fill += (uint32_t)take;
        done += take;
        if (c->fill == SHA_BLOCK_LEN) {
            sha_compress(c->h, c->block);
            c->fill = 0u;
        }
    }
}

static void sha_final(sha_ctx_t *c, uint8_t out[CS_SHA256_LEN])
{
    uint32_t bits = c->total * 8u; /* total <= 65600, so the bit count fits in 32 bits */
    uint32_t i;

    c->block[c->fill] = 0x80u;
    c->fill++;
    if (c->fill > SHA_BLOCK_LEN - 8u) {
        memset(c->block + c->fill, 0, SHA_BLOCK_LEN - c->fill);
        sha_compress(c->h, c->block);
        c->fill = 0u;
    }
    memset(c->block + c->fill, 0, SHA_BLOCK_LEN - c->fill);
    for (i = 0u; i < 4u; i++) {
        c->block[SHA_BLOCK_LEN - 1u - i] = (uint8_t)(bits >> (8u * i));
    }
    sha_compress(c->h, c->block);
    for (i = 0u; i < 8u; i++) {
        out[4u * i] = (uint8_t)(c->h[i] >> 24);
        out[4u * i + 1u] = (uint8_t)(c->h[i] >> 16);
        out[4u * i + 2u] = (uint8_t)(c->h[i] >> 8);
        out[4u * i + 3u] = (uint8_t)c->h[i];
    }
}

cs_status_t cs_sha256(const uint8_t *data, size_t len, uint8_t out[CS_SHA256_LEN])
{
    sha_ctx_t c;

    if (out == NULL) {
        return CS_ERR_ARG;
    }
    if ((data == NULL && len != 0u) || len > SHA_INPUT_MAX) {
        memset(out, 0, CS_SHA256_LEN);
        return CS_ERR_ARG;
    }
    sha_init(&c);
    sha_update(&c, data, len);
    sha_final(&c, out); /* all input is consumed by now, so out may overlay data */
    return CS_OK;
}

cs_status_t cs_hmac_sha256(const uint8_t *key, size_t key_len, const uint8_t *data, size_t len,
                           uint8_t out[CS_SHA256_LEN])
{
    sha_ctx_t c;
    uint8_t pad[SHA_BLOCK_LEN];
    uint8_t inner[CS_SHA256_LEN];
    size_t i;

    if (out == NULL) {
        return CS_ERR_ARG;
    }
    if (key == NULL || (data == NULL && len != 0u) || key_len > SHA_INPUT_MAX || len > SHA_INPUT_MAX) {
        memset(out, 0, CS_SHA256_LEN);
        return CS_ERR_ARG;
    }

    memset(pad, 0, sizeof pad);
    if (key_len > SHA_BLOCK_LEN) {
        sha_init(&c);
        sha_update(&c, key, key_len);
        sha_final(&c, pad);
    } else if (key_len > 0u) {
        memcpy(pad, key, key_len);
    }

    for (i = 0u; i < SHA_BLOCK_LEN; i++) {
        pad[i] ^= 0x36u;
    }
    sha_init(&c);
    sha_update(&c, pad, sizeof pad);
    sha_update(&c, data, len);
    sha_final(&c, inner);

    for (i = 0u; i < SHA_BLOCK_LEN; i++) {
        pad[i] ^= 0x36u ^ 0x5cu;
    }
    sha_init(&c);
    sha_update(&c, pad, sizeof pad);
    sha_update(&c, inner, sizeof inner);
    sha_final(&c, out);

    wipe(pad, sizeof pad);
    wipe(inner, sizeof inner);
    wipe(&c, sizeof c);
    return CS_OK;
}
