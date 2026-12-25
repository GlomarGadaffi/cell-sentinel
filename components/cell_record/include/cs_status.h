/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Types shared by every portable module. Portable C11, no ESP-IDF headers. */
#ifndef CS_STATUS_H
#define CS_STATUS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Every fallible function returns one of these and hands results back through out-parameters.
 * CS_OK is 0. Unless a function says otherwise, an error leaves the object it operates on unchanged
 * and writes zero to every out-parameter that was not NULL. */
typedef enum {
    CS_OK = 0,
    CS_ERR_ARG = 1,        /* NULL pointer, zero capacity, or a value outside the documented domain */
    CS_ERR_SPACE = 2,      /* caller's buffer or table is too small or full */
    CS_ERR_TRUNCATED = 3,  /* fewer bytes than the frame needs */
    CS_ERR_MAGIC = 4,
    CS_ERR_VERSION = 5,
    CS_ERR_TYPE = 6,       /* unknown record type */
    CS_ERR_LENGTH = 7,     /* length field or buffer length does not match the type */
    CS_ERR_AUTH = 8,       /* HMAC tag does not match */
    CS_ERR_VALUE = 9,      /* a field breaks the strict rules in cell_record.h */
    CS_ERR_REPLAY = 10,    /* (boot_id, seq) not newer than the last accepted */
    CS_ERR_EMPTY = 11,     /* nothing to return */
    CS_ERR_STATE = 12      /* call not allowed now, or saved state not usable */
} cs_status_t;

/* A closed frequency range in kHz: lo_khz <= f <= hi_khz. */
typedef struct {
    uint32_t lo_khz;
    uint32_t hi_khz;
} cs_range_t;

#endif
