/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include <stddef.h>

#include "sf_baseline.h"

void sf_baseline_loaded(sf_baseline_t *b, cs_status_t load_status)
{
    if (b != NULL) {
        b->unreadable = load_status != CS_OK && load_status != CS_ERR_EMPTY;
    }
}

void sf_baseline_decided(sf_baseline_t *b)
{
    if (b != NULL) {
        b->unreadable = false;
    }
}

bool sf_baseline_may_autosave(const sf_baseline_t *b)
{
    return b != NULL && !b->unreadable;
}
