/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Little-endian field access shared by the cell_record sources. Private to this module. */
#ifndef CR_WIRE_H
#define CR_WIRE_H

#include <stdint.h>

static inline void cr_put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)(v >> 8);
}

static inline void cr_put32(uint8_t *p, uint32_t v)
{
    cr_put16(p, (uint16_t)(v & 0xFFFFu));
    cr_put16(p + 2, (uint16_t)(v >> 16));
}

static inline void cr_put64(uint8_t *p, uint64_t v)
{
    cr_put32(p, (uint32_t)(v & 0xFFFFFFFFu));
    cr_put32(p + 4, (uint32_t)(v >> 32));
}

static inline uint16_t cr_get16(const uint8_t *p)
{
    return (uint16_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8));
}

static inline uint32_t cr_get32(const uint8_t *p)
{
    return (uint32_t)cr_get16(p) | ((uint32_t)cr_get16(p + 2) << 16);
}

static inline uint64_t cr_get64(const uint8_t *p)
{
    return (uint64_t)cr_get32(p) | ((uint64_t)cr_get32(p + 4) << 32);
}

/* Two's complement wire values, converted without implementation-defined casts. */
static inline int16_t cr_get_s16(const uint8_t *p)
{
    uint16_t u = cr_get16(p);
    return (int16_t)(u <= 0x7FFFu ? (int32_t)u : (int32_t)u - 0x10000);
}

static inline int32_t cr_get_s32(const uint8_t *p)
{
    uint32_t u = cr_get32(p);
    return u <= 0x7FFFFFFFu ? (int32_t)u : -(int32_t)(0xFFFFFFFFu - u) - 1;
}

#endif
