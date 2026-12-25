/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Whether the node may save its rule table over the stored one without being told to. A stored baseline that
 * could not be read is kept as it is until the operator decides: the table in memory is then empty or partial,
 * and saving it would destroy the baseline for good. Portable C11, caller storage, not thread-safe. */
#ifndef SF_BASELINE_H
#define SF_BASELINE_H

#include "cell_record.h"

typedef struct {
    bool unreadable;       /* all zero: nothing to protect */
} sf_baseline_t;

/* The result of loading at start. CS_OK and CS_ERR_EMPTY (none stored) leave nothing to protect. */
void sf_baseline_loaded(sf_baseline_t *b, cs_status_t load_status);
/* The operator ran `learn on`, `off`, `accept` or `forget`: the table in memory is now the wanted one. */
void sf_baseline_decided(sf_baseline_t *b);
/* False for NULL. */
bool sf_baseline_may_autosave(const sf_baseline_t *b);

#endif
