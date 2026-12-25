/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Console line assembly and command parsing (docs/ARCHITECTURE.md 6.4). Portable C11: no heap, caller storage.
 * A line can hold the node key: callers wipe the line and the command after use. */
#ifndef SF_CONSOLE_H
#define SF_CONSOLE_H

#include "cell_record.h"

#define SF_LINE_MAX 96u        /* "key " + 64 hex digits is 68 */
#define SF_XTAL_SET_MAX_PPB 50000

typedef struct {
    char buf[SF_LINE_MAX];
    uint8_t len;
    bool overflow;             /* this line was too long; it is dropped at its end */
    bool ready;                /* buf holds a whole line; reset before feeding more */
} sf_line_t;

cs_status_t sf_line_reset(sf_line_t *l); /* also wipes */
/* One received byte. True when a line is ready in l->buf. Bytes fed while ready are ignored. */
bool sf_line_feed(sf_line_t *l, int c);

typedef enum {
    SF_CMD_HELP = 1,
    SF_CMD_SELFTEST,
    SF_CMD_STATUS,
    SF_CMD_LEARN_SHOW,
    SF_CMD_LEARN_ON,
    SF_CMD_LEARN_OFF,
    SF_CMD_ACCEPT,
    SF_CMD_FORGET,
    SF_CMD_PLAN_SHOW,
    SF_CMD_PLAN_ADD,
    SF_CMD_PLAN_RESET,
    SF_CMD_NODE,
    SF_CMD_KEY,
    SF_CMD_XTAL_SHOW,
    SF_CMD_XTAL_SET,
    SF_CMD_XTAL_CLEAR
} sf_cmd_kind_t;

typedef struct {
    sf_cmd_kind_t kind;
    uint8_t rat;               /* accept, forget */
    uint16_t pci;
    uint32_t freq_khz;
    uint32_t lo_khz;           /* plan add */
    uint32_t hi_khz;
    uint32_t node_id;
    int32_t ppb;
    uint8_t key[CS_KEY_LEN];
} sf_cmd_t;

/* CS_ERR_EMPTY: blank line. CS_ERR_VALUE: unknown command or bad argument. */
cs_status_t sf_cmd_parse(const char *line, sf_cmd_t *out);

#endif
