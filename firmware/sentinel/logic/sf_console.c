/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include <string.h>

#include "sf_console.h"

#define WORDS_MAX 6u

typedef struct {
    const char *at;
    size_t len;
} word_t;

cs_status_t sf_line_reset(sf_line_t *l)
{
    if (l == NULL) {
        return CS_ERR_ARG;
    }
    memset(l, 0, sizeof(*l));
    return CS_OK;
}

bool sf_line_feed(sf_line_t *l, int c)
{
    if (l == NULL) {
        return false;
    }
    if (l->ready) {
        return true;
    }
    if (c == '\r' || c == '\n') {
        if (l->overflow) {
            (void)sf_line_reset(l);
            return false;
        }
        l->buf[l->len] = '\0';
        l->ready = l->len > 0u;
    } else if (c == 0x03) {
        (void)sf_line_reset(l);
    } else if (c == 0x08 || c == 0x7f) {
        if (l->len > 0u) {
            l->buf[--l->len] = '\0';
        }
    } else if (c >= 0x20 && c < 0x7f) {
        if (l->len < SF_LINE_MAX - 1u) {
            l->buf[l->len++] = (char)c;
        } else {
            l->overflow = true;
        }
    }
    return l->ready;
}

static bool is(word_t w, const char *s)
{
    return w.len == strlen(s) && memcmp(w.at, s, w.len) == 0;
}

/* Digits only, at most max. */
static bool number(const char *s, size_t len, uint32_t max, uint32_t *out)
{
    uint32_t v = 0;
    if (len == 0u || len > 10u) {
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        if (s[i] < '0' || s[i] > '9') {
            return false;
        }
        const uint32_t d = (uint32_t)(s[i] - '0');
        if (v > (max - d) / 10u) {
            return false;
        }
        v = 10u * v + d;
    }
    *out = v;
    return true;
}

/* MHz with up to three decimals, to kHz. */
static bool mhz(word_t w, uint32_t *khz)
{
    size_t dot = 0;
    uint32_t whole = 0;
    uint32_t frac = 0;
    while (dot < w.len && w.at[dot] != '.') {
        dot++;
    }
    if (!number(w.at, dot, CS_FREQ_MAX_KHZ / 1000u, &whole)) {
        return false;
    }
    if (dot < w.len) {
        const size_t n = w.len - dot - 1u;
        if (n < 1u || n > 3u || !number(w.at + dot + 1u, n, 999u, &frac)) {
            return false;
        }
        for (size_t i = n; i < 3u; i++) {
            frac *= 10u;
        }
    }
    *khz = whole * 1000u + frac;
    return *khz >= 1u && *khz <= CS_FREQ_MAX_KHZ;
}

static int hex_digit(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

static bool hex_key(word_t w, uint8_t key[CS_KEY_LEN])
{
    if (w.len != 2u * CS_KEY_LEN) {
        return false;
    }
    for (size_t i = 0; i < w.len; i++) {
        if (hex_digit(w.at[i]) < 0) {
            return false;
        }
    }
    for (size_t i = 0; i < CS_KEY_LEN; i++) {
        key[i] = (uint8_t)((hex_digit(w.at[2u * i]) << 4) | hex_digit(w.at[2u * i + 1u]));
    }
    return true;
}

static bool parse_learn(const word_t *w, size_t n, sf_cmd_t *out)
{
    if (n == 1u) {
        out->kind = SF_CMD_LEARN_SHOW;
        return true;
    }
    if (n == 2u && (is(w[1], "on") || is(w[1], "off"))) {
        out->kind = is(w[1], "on") ? SF_CMD_LEARN_ON : SF_CMD_LEARN_OFF;
        return true;
    }
    if (n != 5u || !(is(w[1], "accept") || is(w[1], "forget")) || !(is(w[2], "lte") || is(w[2], "nr"))) {
        return false;
    }
    uint32_t pci = 0;
    out->rat = is(w[2], "nr") ? CS_RAT_NR : CS_RAT_LTE;
    if (!mhz(w[3], &out->freq_khz) ||
        !number(w[4].at, w[4].len, out->rat == CS_RAT_NR ? CS_PCI_MAX_NR : CS_PCI_MAX_LTE, &pci)) {
        return false;
    }
    out->pci = (uint16_t)pci;
    out->kind = is(w[1], "accept") ? SF_CMD_ACCEPT : SF_CMD_FORGET;
    return true;
}

static bool parse_plan(const word_t *w, size_t n, sf_cmd_t *out)
{
    if (n == 1u || (n == 2u && is(w[1], "show"))) {
        out->kind = SF_CMD_PLAN_SHOW;
        return true;
    }
    if (n == 2u && is(w[1], "reset")) {
        out->kind = SF_CMD_PLAN_RESET;
        return true;
    }
    if (n == 4u && is(w[1], "add") && mhz(w[2], &out->lo_khz) && mhz(w[3], &out->hi_khz)) {
        out->kind = SF_CMD_PLAN_ADD;
        return true;
    }
    return false;
}

static bool parse_xtal(const word_t *w, size_t n, sf_cmd_t *out)
{
    if (n == 1u) {
        out->kind = SF_CMD_XTAL_SHOW;
        return true;
    }
    if (n == 2u && is(w[1], "clear")) {
        out->kind = SF_CMD_XTAL_CLEAR;
        return true;
    }
    if (n == 3u && is(w[1], "set")) {
        const bool minus = w[2].at[0] == '-';
        const size_t skip = minus ? 1u : 0u;
        uint32_t v = 0;
        if (!number(w[2].at + skip, w[2].len - skip, (uint32_t)SF_XTAL_SET_MAX_PPB, &v)) {
            return false;
        }
        out->ppb = minus ? -(int32_t)v : (int32_t)v;
        out->kind = SF_CMD_XTAL_SET;
        return true;
    }
    return false;
}

static bool parse_words(const word_t *w, size_t n, sf_cmd_t *out)
{
    static const struct {
        const char *name;
        sf_cmd_kind_t kind;
    } plain[] = {{"help", SF_CMD_HELP}, {"selftest", SF_CMD_SELFTEST}, {"status", SF_CMD_STATUS}};

    for (size_t i = 0; i < sizeof(plain) / sizeof(plain[0]); i++) {
        if (is(w[0], plain[i].name)) {
            out->kind = plain[i].kind;
            return n == 1u;
        }
    }
    if (is(w[0], "learn")) {
        return parse_learn(w, n, out);
    }
    if (is(w[0], "plan")) {
        return parse_plan(w, n, out);
    }
    if (is(w[0], "xtal")) {
        return parse_xtal(w, n, out);
    }
    if (is(w[0], "node") && n == 2u) {
        out->kind = SF_CMD_NODE;
        return number(w[1].at, w[1].len, UINT32_MAX, &out->node_id) && out->node_id != 0u;
    }
    if (is(w[0], "key") && n == 2u) {
        out->kind = SF_CMD_KEY;
        return hex_key(w[1], out->key);
    }
    return false;
}

cs_status_t sf_cmd_parse(const char *line, sf_cmd_t *out)
{
    word_t w[WORDS_MAX];
    size_t n = 0;

    if (out != NULL) {
        memset(out, 0, sizeof(*out));
    }
    if (line == NULL || out == NULL) {
        return CS_ERR_ARG;
    }
    size_t i = 0;
    while (i < SF_LINE_MAX && line[i] != '\0') {
        if (line[i] == ' ' || line[i] == '\t') {
            i++;
            continue;
        }
        if (n == WORDS_MAX) {
            return CS_ERR_VALUE;
        }
        w[n].at = line + i;
        const size_t start = i;
        while (i < SF_LINE_MAX && line[i] != '\0' && line[i] != ' ' && line[i] != '\t') {
            i++;
        }
        w[n].len = i - start;
        n++;
    }
    if (n == 0u) {
        return CS_ERR_EMPTY;
    }
    if (i >= SF_LINE_MAX || !parse_words(w, n, out)) {
        memset(out, 0, sizeof(*out));
        return CS_ERR_VALUE;
    }
    return CS_OK;
}
