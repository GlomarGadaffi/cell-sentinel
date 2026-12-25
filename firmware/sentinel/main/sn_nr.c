/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* NoModem's nr_scan() only prints its results. This file is its translation unit, so that its static table can
 * be read; upstream stays unchanged. Do not also list nr_scan.c in the sources. */
#include "nr_scan.c"

#undef P

#include "sn_node.h"

void sn_nr_run(int band, bool xtal_known)
{
    nr_scan(band, 0, xtal_known);
}

int sn_nr_count(void)
{
    return g_n;
}

bool sn_nr_cell(int index, sf_nr_cell_t *out)
{
    if (out == NULL || index < 0 || index >= g_n || index >= SCAN_CELLS_MAX) {
        return false;
    }
    const struct nr_found *f = &g_found[index];
    *out = (sf_nr_cell_t){
        .khz = f->khz,
        .pci = f->c.pci,
        .ssb = f->c.ssb,
        .kssb = f->c.kssb,
        .scs = f->c.scs,
        .coreset0 = f->c.coreset0,
        .ss0 = f->c.ss0,
        .signal_db = f->c.signal_db,
        .snr_db = f->c.snr_db,
        .cfo_hz = f->c.cfo_hz,
        .mib = f->c.mib,
        .barred = f->c.barred,
    };
    return true;
}

/* The SSB frequencies nr_scan(band) visits. */
uint32_t sn_nr_points(int band)
{
    uint32_t points = 0;
    for (size_t i = 0; i < sizeof(bands) / sizeof(bands[0]); i++) {
        if (bands[i].band == band && bands[i].step != 0u && bands[i].last >= bands[i].first) {
            points += (uint32_t)(bands[i].last - bands[i].first) / bands[i].step + 1u;
        }
    }
    return points;
}
