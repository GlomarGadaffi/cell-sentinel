/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* The parts of `selftest` that do not need the radio. Portable C11: no heap, caller storage. */
#ifndef SF_SELFTEST_H
#define SF_SELFTEST_H

#include "sentinel_rules.h"

#define SF_SELFTEST_CELLS 4u

/* RFC 4231 test case 2. CS_ERR_AUTH: the MAC differs. */
cs_status_t sf_selftest_hmac(void);
/* A fixed sequence on a scratch engine: one learned cell, then one new cell seen twice, which section 8 says
 * gives NEW_CELL alone with score 2 on the second sighting. CS_ERR_STATE: the engine did something else.
 * capacity >= SF_SELFTEST_CELLS. */
cs_status_t sf_selftest_rules(cs_rules_t *r, cs_rules_cell_t *cells, uint16_t capacity);

#endif
