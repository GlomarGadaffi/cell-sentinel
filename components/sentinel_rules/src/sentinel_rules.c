/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Baseline and anomaly engine. The behaviour of every reason is in docs/ARCHITECTURE.md, "Rules".
 *
 * Every loop is bounded by the table capacity (at most CS_RULES_CELLS_LIMIT) or by a small constant. A
 * median is found by bisection over the value range, so it needs no scratch buffer. */
#include <string.h>

#include "sentinel_rules.h"

#define ENGINE_MAGIC 0x52554C45u  /* "RULE" */
#define SAVE_MAGIC 0x4C525343u    /* "CSRL" */
#define SAVE_VERSION 2u
#define SAVE_HEADER_LEN 16u       /* magic 4, version 2, cells 2, length 4, crc 4 */
#define SAVE_CRC_AT 12u
#define SAVE_STATE_LEN 237u       /* 27 bytes of engine state and RETIRED_N records of 21 */
#define SAVE_CELL_LEN 153u
#define SAVE_FIXED_LEN (SAVE_HEADER_LEN + SAVE_STATE_LEN)

#define RETIRED_N 10u             /* removed cells whose cooldown is still remembered */
#define NEAR_KHZ 100000u          /* "near its frequency" for STRONG_NEW */
#define MEAN_SAMPLES_MAX 32u      /* the learning mean becomes a moving average after this many */
#define LEVEL_STEP_DIV 32
#define LEVEL_STEP_MAX 50         /* cdB per sighting */
#define SHIFT_MIN_CELLS 3u
#define STRONG_MIN_CELLS 2u
#define XTAL_MIN_CELLS 2u
#define PRESENCE_MIN_SCANS 10u
#define PRESENCE_CAP 1000u        /* both presence counters are halved here, so old history fades */
#define BISECT_STEPS 32u          /* enough for any int32_t value */
#define CHANGE_WINDOW 8u          /* sightings over which differing broadcast values are counted */
#define LEVEL_DRIFT_MAX 300       /* cdB the learned level may move away from what was learned or accepted */
#define RESERVE_DIV 8u            /* learning leaves capacity / 8 slots for cells heard later */
#define STALE_MS (3u * 24u * 3600u * 1000u) /* a learned cell unheard this long may make room */

#define F_LEARNED 0x0001u
#define F_SEEN 0x0002u            /* seen_ms and scan_id are from this boot */
#define F_COVERED 0x0004u         /* cov_scan_id is from this boot */
#define F_BASE_ID 0x0008u
#define F_OBS_ID 0x0010u
#define F_BASE_MIB 0x0020u
#define F_OBS_MIB 0x0040u
#define F_BASE_BARRED_KNOWN 0x0080u
#define F_BASE_BARRED 0x0100u
#define F_OBS_BARRED_KNOWN 0x0200u
#define F_OBS_BARRED 0x0400u
#define F_XTAL 0x0800u            /* xtal_ppb is from the latest sighting */
#define F_BASE_REL 0x1000u
#define F_OBS_REL 0x2000u
#define F_UNUSUAL 0x4000u         /* an event at the report score was sent and the cooldown runs */

/* Sightings that differ from the baseline. For the broadcast values (ID, WIDTH, PORTS, BARRED, NR): one bit
 * for each of the last CHANGE_WINDOW sightings that carried the value, newest in bit 0, set if it differed. For
 * the measurements (LEVEL, FREQ): the length of the run of consecutive ones. */
enum { RUN_ID, RUN_WIDTH, RUN_PORTS, RUN_BARRED, RUN_NR, RUN_LEVEL, RUN_FREQ, RUN_COUNT };

typedef struct {
    uint32_t plmn[CS_PLMN_MAX]; /* mcc*10000 + mnc*10 + digits; 0: unused */
    uint32_t cell_id;
    uint16_t tac;
    uint8_t nplmn;
} ident_t;

typedef struct {
    uint64_t seen_ms;           /* engine clock of the latest sighting */
    uint64_t event_ms;          /* engine clock of the latest event */
    uint32_t freq_khz;          /* the key: where it was first heard */
    uint32_t scan_id;
    uint32_t cov_scan_id;
    uint32_t sightings;         /* distinct scans */
    uint32_t reported;          /* reason mask already reported; 0: never */
    ident_t base;               /* learned identity */
    ident_t obs;                /* latest observed identity */
    uint32_t base_nr;
    uint32_t obs_nr;
    int32_t base_rel;           /* learned frequency relative to the other cells, ppb */
    int32_t obs_rel;
    int32_t xtal_ppb;
    int16_t base_level;
    int16_t anchor_level;       /* as learned or accepted: base_level stays within LEVEL_DRIFT_MAX of it */
    int16_t last_level;
    int16_t last_off_khz;       /* latest frequency minus freq_khz */
    uint16_t pci;
    uint16_t flags;
    uint16_t misses;            /* covering scans in a row without it */
    uint16_t covered;           /* presence: covering scans before the current run of misses */
    uint16_t heard;             /* presence: of those, the ones that heard it */
    uint16_t score;             /* of the latest event */
    uint8_t rat;
    uint8_t rx_gain;
    uint8_t level_n;
    uint8_t rel_n;
    uint8_t base_nprb;
    uint8_t obs_nprb;
    uint8_t base_ports;
    uint8_t obs_ports;
    uint8_t run[RUN_COUNT];
} cell_t;

typedef struct {
    uint64_t event_ms;
    uint32_t freq_khz;
    uint32_t reported;
    uint16_t pci;
    uint16_t score;
    uint8_t rat;                /* 0: unused */
} retired_t;

typedef struct {
    uint32_t magic;
    uint16_t capacity;
    uint16_t count;
    cs_rules_config_t cfg;
    cs_rules_cell_t *slots;     /* the caller's storage, one cell_t at the start of each */
    uint64_t last_now_ms;
    uint64_t clock_ms;          /* uptime accumulated over reboots; every stored time is on this clock */
    uint64_t learned_ms;
    uint64_t env_event_ms;
    uint32_t table_full;
    uint32_t events_dropped;
    bool learning;
    bool time_valid;
    bool env_reported;
    uint8_t retired_next;
    retired_t retired[RETIRED_N];
} engine_t;

_Static_assert(sizeof(cell_t) <= sizeof(cs_rules_cell_t), "cell does not fit in cs_rules_cell_t");
_Static_assert(sizeof(engine_t) <= sizeof(cs_rules_t), "engine does not fit in cs_rules_t");
_Static_assert(SAVE_STATE_LEN == 27u + RETIRED_N * 21u, "saved state length");
_Static_assert(SAVE_CELL_LEN <= CS_RULES_CELL_BYTES, "saved cell exceeds CS_RULES_SAVE_MAX");
_Static_assert(SAVE_FIXED_LEN <= CS_RULES_ENGINE_BYTES, "saved state exceeds CS_RULES_SAVE_MAX");

typedef struct {
    uint32_t mask;
    int32_t observed[CS_RSN_COUNT];
    int32_t expected[CS_RSN_COUNT];
    uint16_t points[CS_RSN_COUNT];
} reasons_t;

/* ---- small helpers ------------------------------------------------------------------------------ */

static engine_t *engine_of(cs_rules_t *r)
{
    return (engine_t *)(void *)r->bytes;
}

static const engine_t *engine_const(const cs_rules_t *r)
{
    return (const engine_t *)(const void *)r->bytes;
}

/* Cell i of the table. The stride is the public type's, whatever the padding of cell_t. */
static cell_t *cell_of(const engine_t *e, unsigned i)
{
    return (cell_t *)(void *)e->slots[i].bytes;
}

static uint32_t bit_of(unsigned code)
{
    return (uint32_t)1u << (code - 1u);
}

static uint32_t freq_distance(uint32_t a, uint32_t b)
{
    return a > b ? a - b : b - a;
}

static int32_t magnitude(int32_t v)
{
    return v < 0 ? -v : v;
}

static void count_up32(uint32_t *v)
{
    if (*v < UINT32_MAX) {
        (*v)++;
    }
}

static void add_reason(reasons_t *rs, unsigned code, unsigned points, int32_t observed, int32_t expected)
{
    rs->mask |= bit_of(code);
    rs->points[code - 1u] = (uint16_t)points;
    rs->observed[code - 1u] = observed;
    rs->expected[code - 1u] = expected;
}

/* ---- input validation: the strict rules of cell_record.h ---------------------------------------- */

static bool plmn_valid(const cs_plmn_t *p)
{
    return (p->mnc_digits == 2u || p->mnc_digits == 3u) && p->mcc <= 999u && p->mnc <= 999u &&
           (p->mnc_digits == 3u || p->mnc < 100u);
}

static bool sib_fields_valid(const cs_obs_t *o)
{
    const bool has_sib = (o->flags & CS_OBS_HAS_SIB1) != 0u;
    unsigned i;
    if (o->sib_band > 63u) {
        return false;
    }
    if (has_sib) {
        if (o->nplmn < 1u || o->nplmn > CS_PLMN_MAX || o->cell_id > CS_CELL_ID_MAX) {
            return false;
        }
    } else if (o->sib_band != 0u || o->tac != 0u || o->nplmn != 0u || o->cell_id != 0u) {
        return false;
    }
    for (i = 0; i < CS_PLMN_MAX; i++) {
        const cs_plmn_t *p = &o->plmn[i];
        if (i < o->nplmn) {
            if (!plmn_valid(p)) {
                return false;
            }
        } else if (p->mcc != 0u || p->mnc != 0u || p->mnc_digits != 0u) {
            return false;
        }
    }
    return true;
}

static bool lte_valid(const cs_obs_t *o)
{
    const bool has_mib = (o->flags & CS_OBS_HAS_MIB) != 0u;
    if (o->pci > CS_PCI_MAX_LTE || o->layout > CS_LAYOUT_TDD_EXT) {
        return false;
    }
    if ((o->nr_scs_khz | o->nr_kssb | o->nr_coreset0 | o->nr_ss0 | o->nr_ssb) != 0) {
        return false;
    }
    if (!has_mib) {
        if (o->nprb != 0u || o->ports != 0u || o->xtal_ppb != 0 ||
            (o->flags & (CS_OBS_PRECISE | CS_OBS_HAS_SIB1 | CS_OBS_BARRED)) != 0u) {
            return false;
        }
    } else {
        if (o->nprb != 6u && o->nprb != 15u && o->nprb != 25u && o->nprb != 50u && o->nprb != 75u &&
            o->nprb != 100u) {
            return false;
        }
        if (o->ports != 1u && o->ports != 2u && o->ports != 4u) {
            return false;
        }
    }
    if ((o->flags & CS_OBS_BARRED) != 0u && (o->flags & CS_OBS_HAS_SIB1) == 0u) {
        return false;
    }
    return sib_fields_valid(o);
}

static bool nr_valid(const cs_obs_t *o)
{
    const bool has_mib = (o->flags & CS_OBS_HAS_MIB) != 0u;
    if (o->pci > CS_PCI_MAX_NR || o->layout != 0u || o->nprb != 0u || o->ports != 0u || o->xtal_ppb != 0) {
        return false;
    }
    if ((o->flags & (CS_OBS_HAS_SIB1 | CS_OBS_PRECISE | CS_OBS_SIB1_NO_MEM)) != 0u) {
        return false;
    }
    if (has_mib) {
        if ((o->nr_scs_khz != 15u && o->nr_scs_khz != 30u) || o->nr_kssb > 31u || o->nr_coreset0 > 15u ||
            o->nr_ss0 > 15u || o->nr_ssb > 63u) {
            return false;
        }
    } else if ((o->nr_scs_khz | o->nr_kssb | o->nr_coreset0 | o->nr_ss0 | o->nr_ssb) != 0 ||
               (o->flags & CS_OBS_BARRED) != 0u) {
        return false;
    }
    return sib_fields_valid(o); /* without HAS_SIB1 this requires every SIB1 field to be zero */
}

static bool obs_valid(const cs_obs_t *o)
{
    if (o->freq_khz < 1u || o->freq_khz > CS_FREQ_MAX_KHZ || (o->flags & ~CS_OBS_FLAGS_ALL) != 0u ||
        o->xtal_ppb > CS_XTAL_LIMIT_PPB || o->xtal_ppb < -CS_XTAL_LIMIT_PPB) {
        return false;
    }
    if (o->rat == CS_RAT_LTE) {
        return lte_valid(o);
    }
    return o->rat == CS_RAT_NR && nr_valid(o);
}

static bool coverage_valid(const cs_coverage_t *c)
{
    unsigned i;
    if ((c->rat != CS_RAT_LTE && c->rat != CS_RAT_NR) || (c->flags & ~CS_COV_FLAGS_ALL) != 0u ||
        c->nranges < 1u || c->nranges > CS_COV_RANGES_MAX) {
        return false;
    }
    if ((uint32_t)c->not_tunable + c->no_capture > c->points || c->xtal_ppb > CS_XTAL_LIMIT_PPB ||
        c->xtal_ppb < -CS_XTAL_LIMIT_PPB) {
        return false;
    }
    for (i = 0; i < CS_COV_RANGES_MAX; i++) {
        const cs_range_t *g = &c->ranges[i];
        if (i < c->nranges) {
            if (g->lo_khz < 1u || g->lo_khz > g->hi_khz || g->hi_khz > CS_FREQ_MAX_KHZ) {
                return false;
            }
        } else if (g->lo_khz != 0u || g->hi_khz != 0u) {
            return false;
        }
    }
    return true;
}

/* ---- anchors: what the other learned cells say --------------------------------------------------- */

/* Every kind but PICK_LEVEL_STORED takes only cells heard within the window. */
typedef enum {
    PICK_LEVEL_STORED, /* learned level, same rat and gain, however long ago it was heard */
    PICK_LEVEL_ALL,  /* learned level, same rat and gain */
    PICK_LEVEL_NEAR, /* the same, within NEAR_KHZ */
    PICK_SHIFT,      /* latest minus learned level, same gain */
    PICK_XTAL        /* latest crystal correction */
} pick_t;

typedef struct {
    pick_t kind;
    uint8_t rat;
    uint8_t rx_gain;
    uint32_t freq_khz;
} query_t;

static bool pick(const engine_t *e, const cell_t *c, const query_t *q, int32_t *value)
{
    if ((c->flags & F_LEARNED) == 0u ||
        (q->kind != PICK_LEVEL_STORED && ((c->flags & F_SEEN) == 0u || e->clock_ms - c->seen_ms > e->cfg.window_ms))) {
        return false;
    }
    switch (q->kind) {
    case PICK_XTAL:
        *value = c->xtal_ppb;
        return (c->flags & F_XTAL) != 0u;
    case PICK_SHIFT:
        *value = (int32_t)c->last_level - c->base_level;
        return c->rx_gain == q->rx_gain;
    case PICK_LEVEL_NEAR:
        if (freq_distance(c->freq_khz, q->freq_khz) > NEAR_KHZ) {
            return false;
        }
        break;
    case PICK_LEVEL_STORED:
    case PICK_LEVEL_ALL:
    default:
        break;
    }
    *value = c->base_level;
    return c->rat == q->rat && c->rx_gain == q->rx_gain;
}

/* How many picked values there are, and how many of them are <= limit. */
static unsigned tally(const engine_t *e, const query_t *q, int64_t limit, unsigned *below)
{
    unsigned i, n = 0;
    *below = 0;
    for (i = 0; i < e->count; i++) {
        int32_t v = 0;
        if (pick(e, cell_of(e, i), q, &v)) {
            n++;
            if (v <= limit) {
                (*below)++;
            }
        }
    }
    return n;
}

/* The k-th smallest picked value, counting from 0. */
static int32_t kth_value(const engine_t *e, const query_t *q, unsigned k)
{
    int64_t lo = INT32_MIN;
    int64_t hi = INT32_MAX;
    unsigned step;
    for (step = 0; step < BISECT_STEPS && lo < hi; step++) {
        const int64_t mid = lo + (hi - lo) / 2;
        unsigned below = 0;
        (void)tally(e, q, mid, &below);
        if (below > k) {
            hi = mid;
        } else {
            lo = mid + 1;
        }
    }
    return (int32_t)lo;
}

/* Returns the number of values; *median is written only when there are at least `need` (>= 1). An even
 * count gives the mean of the middle two, rounded toward zero. */
static unsigned median_of(const engine_t *e, const query_t *q, unsigned need, int32_t *median)
{
    unsigned below = 0;
    const unsigned n = tally(e, q, INT32_MAX, &below);
    if (n >= need) {
        const int64_t upper = kth_value(e, q, n / 2u);
        const int64_t lower = (n % 2u) != 0u ? upper : kth_value(e, q, n / 2u - 1u);
        *median = (int32_t)((lower + upper) / 2);
    }
    return n;
}

/* The level shift common to the learned cells (0 with too few), and whether it means the node's
 * surroundings changed. */
static int32_t common_shift(const engine_t *e, uint8_t rx_gain, bool *env)
{
    const query_t q = {PICK_SHIFT, 0, rx_gain, 0};
    int32_t shift = 0;
    const unsigned n = median_of(e, &q, SHIFT_MIN_CELLS, &shift);
    *env = n >= SHIFT_MIN_CELLS && magnitude(shift) > e->cfg.env_shift_cdb;
    return shift;
}

static bool frequency_reference(const engine_t *e, int32_t *ref)
{
    const query_t q = {PICK_XTAL, 0, 0, 0};
    return median_of(e, &q, XTAL_MIN_CELLS, ref) >= XTAL_MIN_CELLS;
}

/* ---- identity ------------------------------------------------------------------------------------ */

static uint32_t plmn_code(const cs_plmn_t *p)
{
    return (uint32_t)p->mcc * 10000u + (uint32_t)p->mnc * 10u + p->mnc_digits;
}

static void ident_from(const cs_obs_t *o, ident_t *id)
{
    unsigned i;
    memset(id, 0, sizeof *id);
    for (i = 0; i < o->nplmn && i < CS_PLMN_MAX; i++) {
        id->plmn[i] = plmn_code(&o->plmn[i]);
    }
    id->nplmn = o->nplmn;
    id->tac = o->tac;
    id->cell_id = o->cell_id;
}

static bool has_plmn(const ident_t *id, uint32_t code)
{
    unsigned i;
    for (i = 0; i < CS_PLMN_MAX; i++) {
        if (id->plmn[i] == code) {
            return true;
        }
    }
    return false;
}

static bool shares_plmn(const ident_t *a, const ident_t *b)
{
    unsigned i;
    for (i = 0; i < b->nplmn && i < CS_PLMN_MAX; i++) {
        if (has_plmn(a, b->plmn[i])) {
            return true;
        }
    }
    return false;
}

/* The first PLMN listed in `seen` that `base` does not list; 0: none. */
static uint32_t added_plmn(const ident_t *base, const ident_t *seen)
{
    unsigned i;
    for (i = 0; i < seen->nplmn && i < CS_PLMN_MAX; i++) {
        if (!has_plmn(base, seen->plmn[i])) {
            return seen->plmn[i];
        }
    }
    return 0;
}

/* Is `seen` the baseline's identity? The PLMN list is a set: order and a dropped further entry do not count,
 * an added entry or the loss of the baseline's first one does. */
static bool ident_matches(const ident_t *base, const ident_t *seen)
{
    return base->tac == seen->tac && base->cell_id == seen->cell_id && added_plmn(base, seen) == 0u &&
           has_plmn(seen, base->plmn[0]);
}

static bool learned_with_identity(const cell_t *c)
{
    return (c->flags & (F_LEARNED | F_BASE_ID)) == (F_LEARNED | F_BASE_ID);
}

typedef struct {
    uint32_t unknown; /* the first PLMN of the list that no learned cell lists; 0: none */
    bool plmn;        /* some learned cell lists one of the PLMNs */
    bool tac;         /* and one of those has this TAC */
    bool channel;     /* and one of those is within the merge width of this frequency */
} known_t;

static known_t look_up(const engine_t *e, const ident_t *id, uint32_t freq_khz)
{
    known_t k = {0, false, false, false};
    unsigned i, n;
    for (n = 0; n < id->nplmn && n < CS_PLMN_MAX; n++) {
        bool listed = false;
        for (i = 0; i < e->count; i++) {
            const cell_t *c = cell_of(e, i);
            if (learned_with_identity(c) && has_plmn(&c->base, id->plmn[n])) {
                listed = true;
                k.plmn = true;
                k.tac = k.tac || c->base.tac == id->tac;
                k.channel = k.channel || freq_distance(c->freq_khz, freq_khz) <= CS_RULES_FREQ_TOL_KHZ;
            }
        }
        if (!listed && k.unknown == 0u) {
            k.unknown = id->plmn[n];
        }
    }
    return k;
}

/* Another learned cell with the same cell identity under one of these PLMNs. */
static const cell_t *reused_by(const engine_t *e, const cell_t *self, const ident_t *id)
{
    unsigned i;
    for (i = 0; i < e->count; i++) {
        const cell_t *c = cell_of(e, i);
        if (c != self && learned_with_identity(c) && c->base.cell_id == id->cell_id && shares_plmn(&c->base, id)) {
            return c;
        }
    }
    return NULL;
}

/* NEW_PLMN, NEW_TAC and IDENTITY_REUSED for the identity c->obs. */
static void novelty_reasons(const engine_t *e, const cell_t *c, uint32_t freq_khz, bool check_reuse,
                            reasons_t *rs)
{
    const known_t k = look_up(e, &c->obs, freq_khz);
    if (k.unknown != 0u) {
        add_reason(rs, CS_RSN_NEW_PLMN, 2, (int32_t)k.unknown, 0);
    }
    if (!k.tac) {
        add_reason(rs, CS_RSN_NEW_TAC, 2, c->obs.tac, 0);
    }
    if (check_reuse) {
        const cell_t *other = reused_by(e, c, &c->obs);
        if (other != NULL) {
            add_reason(rs, CS_RSN_IDENTITY_REUSED, 3, (int32_t)freq_khz, (int32_t)other->freq_khz);
        }
    }
}

/* ---- storing what was observed ------------------------------------------------------------------- */

static uint32_t nr_code(const cs_obs_t *o)
{
    return ((uint32_t)o->nr_scs_khz << 24) | ((uint32_t)o->nr_kssb << 16) | ((uint32_t)o->nr_coreset0 << 8) |
           o->nr_ss0;
}

static bool barred_known(const cs_obs_t *o)
{
    return (o->flags & (o->rat == CS_RAT_LTE ? CS_OBS_HAS_SIB1 : CS_OBS_HAS_MIB)) != 0u;
}

/* The latest observed details. A detail that is missing leaves the stored one as it was. */
static void store_details(cell_t *c, const cs_obs_t *o)
{
    if ((o->flags & CS_OBS_HAS_SIB1) != 0u) {
        ident_from(o, &c->obs);
        c->flags |= F_OBS_ID;
    }
    if ((o->flags & CS_OBS_HAS_MIB) != 0u) {
        c->obs_nprb = o->nprb;
        c->obs_ports = o->ports;
        c->obs_nr = o->rat == CS_RAT_NR ? nr_code(o) : 0u;
        c->flags |= F_OBS_MIB;
    }
    if (barred_known(o)) {
        c->flags = (uint16_t)(c->flags | F_OBS_BARRED_KNOWN);
        c->flags = (uint16_t)((o->flags & CS_OBS_BARRED) != 0u ? c->flags | F_OBS_BARRED : c->flags & ~F_OBS_BARRED);
    }
}

/* The stored observed details become the baseline. */
static void adopt_details(cell_t *c)
{
    c->flags |= F_LEARNED;
    if ((c->flags & F_OBS_ID) != 0u) {
        c->base = c->obs;
        c->flags |= F_BASE_ID;
    }
    if ((c->flags & F_OBS_MIB) != 0u) {
        c->base_nprb = c->obs_nprb;
        c->base_ports = c->obs_ports;
        c->base_nr = c->obs_nr;
        c->flags |= F_BASE_MIB;
    }
    if ((c->flags & F_OBS_BARRED_KNOWN) != 0u) {
        c->flags |= F_BASE_BARRED_KNOWN;
        c->flags = (uint16_t)((c->flags & F_OBS_BARRED) != 0u ? c->flags | F_BASE_BARRED
                                                             : c->flags & ~F_BASE_BARRED);
    }
    memset(c->run, 0, sizeof c->run);
    c->reported = 0;
    c->score = 0;
}

/* ---- level and frequency baselines ---------------------------------------------------------------- */

static void learn_level(cell_t *c, int16_t level)
{
    if (c->level_n < MEAN_SAMPLES_MAX) {
        c->level_n++;
    }
    c->base_level = (int16_t)(c->base_level + ((int32_t)level - c->base_level) / (int32_t)c->level_n);
}

/* After learning the baseline only follows small residuals, slowly. */
static void drift_level(const engine_t *e, cell_t *c, int16_t level)
{
    const int32_t residual = (int32_t)level - c->base_level;
    int32_t step = residual / LEVEL_STEP_DIV;
    if (magnitude(residual) * 2 >= e->cfg.level_jump_cdb) {
        return;
    }
    step = step > LEVEL_STEP_MAX ? LEVEL_STEP_MAX : step;
    step = step < -LEVEL_STEP_MAX ? -LEVEL_STEP_MAX : step;
    step += (int32_t)c->base_level - c->anchor_level; /* now the distance from the anchor */
    step = step > LEVEL_DRIFT_MAX ? LEVEL_DRIFT_MAX : step;
    step = step < -LEVEL_DRIFT_MAX ? -LEVEL_DRIFT_MAX : step;
    c->base_level = (int16_t)(c->anchor_level + step);
}

static void learn_rel(cell_t *c, int32_t rel)
{
    if ((c->flags & F_BASE_REL) == 0u) {
        c->base_rel = rel;
        c->rel_n = 1;
        c->flags |= F_BASE_REL;
        return;
    }
    if (c->rel_n < MEAN_SAMPLES_MAX) {
        c->rel_n++;
    }
    c->base_rel += (rel - c->base_rel) / (int32_t)c->rel_n;
}

/* ---- the table ------------------------------------------------------------------------------------ */

static cell_t *find_cell(const engine_t *e, uint8_t rat, uint32_t freq_khz, uint16_t pci)
{
    cell_t *best = NULL;
    uint32_t best_distance = CS_RULES_FREQ_TOL_KHZ + 1u;
    unsigned i;
    for (i = 0; i < e->count; i++) {
        cell_t *c = cell_of(e, i);
        if (c->rat == rat && c->pci == pci && freq_distance(c->freq_khz, freq_khz) < best_distance) {
            best = c;
            best_distance = freq_distance(c->freq_khz, freq_khz);
        }
    }
    return best;
}

/* A new cell that was seen often enough to be reported. */
static bool confirmed(const engine_t *e, const cell_t *c)
{
    const uint8_t need = (c->flags & F_OBS_MIB) != 0u ? e->cfg.new_confirm : e->cfg.new_confirm_no_mib;
    return c->sightings >= need;
}

static retired_t *find_retired(engine_t *e, uint8_t rat, uint32_t freq_khz, uint16_t pci)
{
    unsigned i;
    for (i = 0; i < RETIRED_N; i++) {
        retired_t *t = &e->retired[i];
        if (t->rat == rat && t->pci == pci && freq_distance(t->freq_khz, freq_khz) <= CS_RULES_FREQ_TOL_KHZ) {
            return t;
        }
    }
    return NULL;
}

/* Keep the cooldown of a cell that leaves the table, so that one which comes and goes is not news each
 * time. */
static void retire(engine_t *e, const cell_t *c, uint16_t score)
{
    retired_t *t;
    if (c->reported == 0u) {
        return;
    }
    t = find_retired(e, c->rat, c->freq_khz, c->pci);
    if (t == NULL) {
        t = &e->retired[e->retired_next % RETIRED_N];
        e->retired_next = (uint8_t)((e->retired_next + 1u) % RETIRED_N);
    }
    t->rat = c->rat;
    t->pci = c->pci;
    t->freq_khz = c->freq_khz;
    t->reported = c->reported;
    t->event_ms = c->event_ms;
    t->score = score;
}

/* The one of the two that was heard longer ago; `best` may be NULL. */
static cell_t *older(cell_t *best, cell_t *c)
{
    return best == NULL || c->seen_ms < best->seen_ms ? c : best;
}

/* A slot for the newly heard cell `o`. Learning leaves capacity / RESERVE_DIV slots free. With no free slot, in
 * this order: a pending cell that is gone (missed by a scan, or unheard for the window); a learned cell unheard
 * for STALE_MS; the weakest pending cell, if the newcomer is stronger (or as strong, against an unconfirmed
 * one). NULL: the newcomer is refused. table_full counts the refusals and every learned or confirmed cell that
 * had to go. */
static cell_t *take_slot(engine_t *e, const cs_obs_t *o)
{
    const unsigned limit = e->learning ? (unsigned)e->capacity - e->capacity / RESERVE_DIV : e->capacity;
    cell_t *gone = NULL;
    cell_t *stale = NULL;
    cell_t *weakest = NULL;
    cell_t *victim;
    unsigned i;
    if (e->count < limit) {
        return cell_of(e, e->count++);
    }
    for (i = 0; i < e->count; i++) {
        cell_t *c = cell_of(e, i);
        if ((c->flags & F_LEARNED) != 0u) {
            if (e->clock_ms - c->seen_ms >= STALE_MS) {
                stale = older(stale, c);
            }
        } else if (c->misses != 0u || e->clock_ms - c->seen_ms >= e->cfg.window_ms) {
            gone = older(gone, c);
        } else if (weakest == NULL || c->last_level < weakest->last_level ||
                   (c->last_level == weakest->last_level && c->seen_ms < weakest->seen_ms)) {
            weakest = c;
        }
    }
    victim = gone != NULL ? gone : stale;
    if (victim == NULL && weakest != NULL &&
        (o->signal_cdb > weakest->last_level ||
         (o->signal_cdb == weakest->last_level && !confirmed(e, weakest)))) {
        victim = weakest;
    }
    if (victim != NULL) {
        if ((victim->flags & F_LEARNED) != 0u || confirmed(e, victim)) {
            count_up32(&e->table_full);
        }
        retire(e, victim, victim->score);
    }
    return victim;
}

static void start_cell(engine_t *e, cell_t *c, const cs_obs_t *o)
{
    retired_t *t = find_retired(e, o->rat, o->freq_khz, o->pci);
    memset(c, 0, sizeof *c);
    c->rat = o->rat;
    c->pci = o->pci;
    c->freq_khz = o->freq_khz;
    if (t != NULL && e->clock_ms - t->event_ms < e->cfg.cooldown_ms) {
        c->reported = t->reported;
        c->event_ms = t->event_ms;
        c->score = t->score;
        if (t->score >= e->cfg.report_score) {
            c->flags |= F_UNUSUAL;
        }
        t->rat = 0;
    }
}

static void remove_cell(engine_t *e, unsigned index)
{
    e->count--;
    if (index != e->count) {
        e->slots[index] = e->slots[e->count];
    }
    memset(&e->slots[e->count], 0, sizeof e->slots[0]);
}

/* ---- events ---------------------------------------------------------------------------------------- */

static uint32_t score_of(const reasons_t *rs)
{
    uint32_t score = 0;
    unsigned code;
    for (code = 1; code <= CS_RSN_COUNT; code++) {
        if ((rs->mask & bit_of(code)) != 0u) {
            score += rs->points[code - 1u];
        }
    }
    return score > UINT16_MAX ? UINT16_MAX : score;
}

/* An event repeats for a cell only with a new reason or after the cooldown; and one at the report score is also
 * due when none was sent for the cell in this cooldown, so that reasons logged one at a time cannot hide their
 * sum. ENV_CHANGED alone never makes a cell's event. */
static bool event_due(const engine_t *e, cell_t *c, const reasons_t *rs)
{
    const uint32_t bits = rs->mask & ~bit_of(CS_RSN_ENV_CHANGED);
    const bool expired = c->reported == 0u || e->clock_ms - c->event_ms >= e->cfg.cooldown_ms;
    const bool unusual = score_of(rs) >= e->cfg.report_score;
    if (expired) {
        c->flags = (uint16_t)(c->flags & ~F_UNUSUAL);
    }
    if (bits == 0u || (!expired && (bits & ~c->reported) == 0u && !(unusual && (c->flags & F_UNUSUAL) == 0u))) {
        return false;
    }
    c->reported = expired ? bits : c->reported | bits;
    c->event_ms = e->clock_ms;
    if (unusual) {
        c->flags |= F_UNUSUAL;
    }
    return true;
}

static void fill_event(engine_t *e, cell_t *c, uint32_t scan_id, uint32_t freq_khz, const reasons_t *rs,
                       cs_event_t *ev)
{
    const ident_t *id = NULL;
    unsigned code;
    memset(ev, 0, sizeof *ev);
    ev->scan_id = scan_id;
    ev->freq_khz = freq_khz;
    ev->pci = c->pci;
    ev->rat = c->rat;
    ev->signal_cdb = c->last_level;
    ev->reason_mask = rs->mask;
    for (code = 1; code <= CS_RSN_COUNT; code++) {
        if ((rs->mask & bit_of(code)) == 0u) {
            continue;
        }
        if (ev->nreasons < CS_EVENT_REASONS_MAX) {
            cs_reason_t *q = &ev->reasons[ev->nreasons++];
            q->code = (uint8_t)code;
            q->points = (uint8_t)(rs->points[code - 1u] > UINT8_MAX ? UINT8_MAX : rs->points[code - 1u]);
            q->observed = rs->observed[code - 1u];
            q->expected = rs->expected[code - 1u];
        }
    }
    ev->score = (uint16_t)score_of(rs);
    if (ev->score >= e->cfg.report_score) {
        ev->flags = CS_EVT_UNUSUAL;
    }
    if ((c->flags & F_OBS_ID) != 0u) {
        id = &c->obs;
    } else if ((c->flags & F_BASE_ID) != 0u) {
        id = &c->base;
    }
    if (id != NULL) {
        ev->plmn.mcc = (uint16_t)(id->plmn[0] / 10000u);
        ev->plmn.mnc = (uint16_t)((id->plmn[0] % 10000u) / 10u);
        ev->plmn.mnc_digits = (uint8_t)(id->plmn[0] % 10u);
        ev->tac = id->tac;
        ev->cell_id = id->cell_id;
    }
    c->score = ev->score;
    if ((rs->mask & bit_of(CS_RSN_ENV_CHANGED)) != 0u) {
        e->env_reported = true;
        e->env_event_ms = e->clock_ms;
    }
}

/* ---- the rules ------------------------------------------------------------------------------------- */

static void strong_new_reason(const engine_t *e, const cell_t *c, int32_t shift, reasons_t *rs)
{
    query_t q = {PICK_LEVEL_NEAR, c->rat, c->rx_gain, c->freq_khz};
    int32_t median = 0;
    unsigned n = median_of(e, &q, STRONG_MIN_CELLS, &median);
    if (n < STRONG_MIN_CELLS) {
        q.kind = PICK_LEVEL_ALL;
        n = median_of(e, &q, STRONG_MIN_CELLS, &median);
    }
    if (n < STRONG_MIN_CELLS) { /* the others are unheard, perhaps jammed: that must not remove the reference */
        q.kind = PICK_LEVEL_STORED;
        n = median_of(e, &q, STRONG_MIN_CELLS, &median);
    }
    if (n >= STRONG_MIN_CELLS && (int32_t)c->last_level - shift - median >= e->cfg.strong_new_cdb) {
        add_reason(rs, CS_RSN_STRONG_NEW, 2, c->last_level, median);
    }
}

static bool in_plan(const engine_t *e, uint32_t freq_khz)
{
    unsigned i;
    for (i = 0; i < e->cfg.nplan && i < CS_RULES_PLAN_MAX; i++) {
        if (freq_khz >= e->cfg.plan[i].lo_khz && freq_khz <= e->cfg.plan[i].hi_khz) {
            return true;
        }
    }
    return false;
}

/* Reasons for a cell that is not in the baseline. */
static void new_cell_reasons(const engine_t *e, const cell_t *c, uint32_t freq_khz, int32_t shift, reasons_t *rs)
{
    if (!confirmed(e, c)) {
        return;
    }
    add_reason(rs, CS_RSN_NEW_CELL, 2, c->last_level, 0);
    if ((c->flags & F_OBS_ID) != 0u) {
        const known_t k = look_up(e, &c->obs, freq_khz);
        novelty_reasons(e, c, freq_khz, true, rs);
        if (k.plmn && !k.channel) {
            add_reason(rs, CS_RSN_NEW_CHANNEL, 1, (int32_t)freq_khz, 0);
        }
    }
    strong_new_reason(e, c, shift, rs);
    if (e->cfg.nplan > 0u && !in_plan(e, freq_khz)) {
        add_reason(rs, CS_RSN_OUTSIDE_PLAN, 2, (int32_t)freq_khz, 0);
    }
    if (e->cfg.freq_check && (c->flags & F_OBS_REL) != 0u && magnitude(c->obs_rel) > e->cfg.freq_threshold_ppb) {
        add_reason(rs, CS_RSN_FREQ_OFFSET, 2, c->obs_rel, 0);
    }
}

/* One more sighting of a learned cell carrying a broadcast value. A matching one ages the differing ones out
 * instead of wiping them, so a transmitter heard every other time, or one that changes its values, still counts. */
static void track_value(uint8_t *window, bool differs, bool new_scan)
{
    if (new_scan) {
        *window = (uint8_t)(*window << 1);
    }
    if (differs) {
        *window |= 1u;
    }
}

static unsigned differing(uint8_t window)
{
    unsigned i, n = 0;
    for (i = 0; i < CHANGE_WINDOW; i++) {
        n += ((unsigned)window >> i) & 1u;
    }
    return n;
}

/* One more measurement of a learned cell: does the run of consecutive ones over the threshold grow? */
static void track_run(uint8_t *run, bool over, bool new_scan)
{
    if (!over) {
        *run = 0;
    } else if (*run == 0u) {
        *run = 1;
    } else if (new_scan && *run < UINT8_MAX) {
        (*run)++;
    }
}

static void track_identity(const engine_t *e, cell_t *c, const cs_obs_t *o, bool new_scan)
{
    ident_t id;
    bool differs;
    ident_from(o, &id);
    if ((c->flags & F_BASE_ID) != 0u) {
        differs = !ident_matches(&c->base, &id);
    } else {
        /* First SIB1 of a learned cell: worth reporting are a PLMN or TAC no learned cell has, and a cell
         * identity another learned cell has. */
        const known_t k = look_up(e, &id, o->freq_khz);
        differs = k.unknown != 0u || !k.tac || reused_by(e, c, &id) != NULL;
        if (!differs) {
            c->base = id;
            c->flags |= F_BASE_ID;
        }
    }
    track_value(&c->run[RUN_ID], differs, new_scan);
}

/* Compare an observation with the baseline of a learned cell. Called before the observation is stored. */
static void track_changes(const engine_t *e, cell_t *c, const cs_obs_t *o, bool new_scan)
{
    if ((o->flags & CS_OBS_HAS_SIB1) != 0u) {
        track_identity(e, c, o, new_scan);
    }
    if ((o->flags & CS_OBS_HAS_MIB) != 0u) {
        if ((c->flags & F_BASE_MIB) == 0u) { /* the first MIB is stored, not compared */
            c->base_nprb = o->nprb;
            c->base_ports = o->ports;
            c->base_nr = o->rat == CS_RAT_NR ? nr_code(o) : 0u;
            c->flags |= F_BASE_MIB;
        }
        if (o->rat == CS_RAT_LTE) {
            track_value(&c->run[RUN_WIDTH], o->nprb != c->base_nprb, new_scan);
            track_value(&c->run[RUN_PORTS], o->ports != c->base_ports, new_scan);
        } else {
            track_value(&c->run[RUN_NR], nr_code(o) != c->base_nr, new_scan);
        }
    }
    if (barred_known(o)) {
        const bool barred = (o->flags & CS_OBS_BARRED) != 0u;
        if ((c->flags & F_BASE_BARRED_KNOWN) == 0u) {
            c->flags |= F_BASE_BARRED_KNOWN;
            c->flags = (uint16_t)(barred ? c->flags | F_BASE_BARRED : c->flags & ~F_BASE_BARRED);
        }
        track_value(&c->run[RUN_BARRED], barred != ((c->flags & F_BASE_BARRED) != 0u), new_scan);
    }
}

static void identity_reasons(const engine_t *e, const cell_t *c, uint32_t freq_khz, reasons_t *rs)
{
    bool other_cell = true;
    if ((c->flags & F_BASE_ID) != 0u) {
        const uint32_t added = added_plmn(&c->base, &c->obs);
        const bool gone = !has_plmn(&c->obs, c->base.plmn[0]);
        other_cell = c->obs.cell_id != c->base.cell_id || added != 0u || gone;
        if (c->obs.cell_id != c->base.cell_id) {
            add_reason(rs, CS_RSN_IDENTITY_CHANGED, 4, (int32_t)c->obs.cell_id, (int32_t)c->base.cell_id);
        }
        if (added != 0u || gone) {
            add_reason(rs, CS_RSN_PLMN_CHANGED, 4, (int32_t)(added != 0u ? added : c->obs.plmn[0]),
                       (int32_t)c->base.plmn[0]);
        }
        if (!gone && c->obs.tac != c->base.tac) {
            add_reason(rs, CS_RSN_TAC_CHANGED, 4, c->obs.tac, c->base.tac);
        }
    }
    novelty_reasons(e, c, freq_khz, other_cell, rs);
}

/* Reasons for a learned cell: every change that has been confirmed. A broadcast value is reported while the
 * latest one stored differs, so the event carries the latest differing value. */
static void change_reasons(const engine_t *e, const cell_t *c, uint32_t freq_khz, reasons_t *rs)
{
    const uint8_t need = e->cfg.change_confirm;
    const bool barred = (c->flags & F_OBS_BARRED) != 0u;
    const bool base_barred = (c->flags & F_BASE_BARRED) != 0u;
    if (differing(c->run[RUN_ID]) >= need &&
        !((c->flags & F_BASE_ID) != 0u && ident_matches(&c->base, &c->obs))) {
        identity_reasons(e, c, freq_khz, rs);
    }
    if (c->run[RUN_LEVEL] >= need) {
        add_reason(rs, CS_RSN_LEVEL_JUMP, 2, c->last_level, c->base_level);
    }
    if (differing(c->run[RUN_WIDTH]) >= need && c->obs_nprb != c->base_nprb) {
        add_reason(rs, CS_RSN_WIDTH_CHANGED, 2, c->obs_nprb, c->base_nprb);
    }
    if (differing(c->run[RUN_PORTS]) >= need && c->obs_ports != c->base_ports) {
        add_reason(rs, CS_RSN_PORTS_CHANGED, 2, c->obs_ports, c->base_ports);
    }
    if (differing(c->run[RUN_BARRED]) >= need && barred != base_barred) {
        add_reason(rs, CS_RSN_BARRED_CHANGED, 1, barred ? 1 : 0, base_barred ? 1 : 0);
    }
    if (differing(c->run[RUN_NR]) >= need && c->obs_nr != c->base_nr) {
        add_reason(rs, CS_RSN_NR_MIB_CHANGED, 1, (int32_t)c->obs_nr, (int32_t)c->base_nr);
    }
    if (c->run[RUN_FREQ] >= need) {
        add_reason(rs, CS_RSN_FREQ_OFFSET, 2, c->obs_rel, c->base_rel);
    }
}

/* ---- public functions ------------------------------------------------------------------------------ */

cs_status_t cs_rules_default_config(cs_rules_config_t *cfg)
{
    if (cfg == NULL) {
        return CS_ERR_ARG;
    }
    memset(cfg, 0, sizeof *cfg);
    cfg->learn_duration_ms = 14u * 24u * 3600u * 1000u;
    cfg->report_score = 4;
    cfg->level_jump_cdb = 1200;
    cfg->strong_new_cdb = 1000;
    cfg->env_shift_cdb = 600;
    cfg->new_confirm = 2;
    cfg->new_confirm_no_mib = 3;
    cfg->change_confirm = 2;
    cfg->absent_misses = 5;
    cfg->absent_presence_pct = 90;
    cfg->short_lived_misses = 3;
    cfg->freq_check = false;
    cfg->freq_threshold_ppb = 1000;
    cfg->window_ms = 600000u;
    cfg->cooldown_ms = 86400000u;
    cfg->nplan = 0;
    return CS_OK;
}

static bool config_valid(const cs_rules_config_t *cfg)
{
    unsigned i;
    if (cfg->new_confirm == 0u || cfg->new_confirm_no_mib == 0u || cfg->change_confirm == 0u ||
        cfg->change_confirm > CHANGE_WINDOW ||
        cfg->absent_misses == 0u || cfg->short_lived_misses == 0u || cfg->absent_presence_pct > 100u ||
        cfg->nplan > CS_RULES_PLAN_MAX) {
        return false;
    }
    for (i = 0; i < cfg->nplan; i++) {
        if (cfg->plan[i].lo_khz > cfg->plan[i].hi_khz) {
            return false;
        }
    }
    return true;
}

cs_status_t cs_rules_init(cs_rules_t *r, const cs_rules_config_t *cfg, cs_rules_cell_t *cells, uint16_t capacity)
{
    engine_t *e;
    if (r == NULL || cfg == NULL || cells == NULL || capacity == 0u || capacity > CS_RULES_CELLS_LIMIT) {
        return CS_ERR_ARG;
    }
    if (!config_valid(cfg)) {
        return CS_ERR_VALUE;
    }
    memset(r, 0, sizeof *r);
    memset(cells, 0, (size_t)capacity * sizeof *cells);
    e = engine_of(r);
    e->magic = ENGINE_MAGIC;
    e->cfg = *cfg;
    e->slots = cells;
    e->capacity = capacity;
    e->learning = true;
    return CS_OK;
}

static cs_status_t check_engine(const cs_rules_t *r)
{
    if (r == NULL) {
        return CS_ERR_ARG;
    }
    return engine_const(r)->magic == ENGINE_MAGIC ? CS_OK : CS_ERR_STATE;
}

cs_status_t cs_rules_set_learning(cs_rules_t *r, bool learning)
{
    const cs_status_t st = check_engine(r);
    engine_t *e;
    if (st != CS_OK) {
        return st;
    }
    e = engine_of(r);
    e->learning = learning;
    if (learning) {
        e->learned_ms = 0;
    }
    return CS_OK;
}

static void advance_time(engine_t *e, uint64_t now_ms)
{
    const uint64_t elapsed = e->time_valid && now_ms >= e->last_now_ms ? now_ms - e->last_now_ms : 0u;
    e->last_now_ms = now_ms;
    e->time_valid = true;
    e->clock_ms += elapsed;
    if (e->learning) {
        e->learned_ms += elapsed;
        if (e->cfg.learn_duration_ms != 0u && e->learned_ms >= e->cfg.learn_duration_ms) {
            e->learning = false;
        }
    }
}

/* Everything one observation does to its cell, up to the decision about an event. */
static void take_observation(engine_t *e, cell_t *c, const cs_obs_t *o)
{
    const bool new_scan = (c->flags & F_SEEN) == 0u || c->scan_id != o->scan_id;
    const bool learned = (c->flags & F_LEARNED) != 0u;
    bool have_rel = false;
    int32_t rel = 0;
    int32_t ref = 0;

    if (c->misses != 0u) { /* the run of misses is over: it now counts against presence */
        const uint32_t covered = (uint32_t)c->covered + c->misses;
        c->covered = (uint16_t)(covered > UINT16_MAX ? UINT16_MAX : covered);
        c->misses = 0;
    }
    if (new_scan) {
        count_up32(&c->sightings);
    }
    c->flags |= F_SEEN;
    c->scan_id = o->scan_id;
    c->seen_ms = e->clock_ms;
    c->last_off_khz = (int16_t)((int32_t)o->freq_khz - (int32_t)c->freq_khz);

    if (c->level_n != 0u && c->rx_gain != o->rx_gain) { /* levels of different gains do not compare */
        c->level_n = 0;
        c->run[RUN_LEVEL] = 0;
    }
    c->rx_gain = o->rx_gain;
    c->last_level = o->signal_cdb;
    if (c->level_n == 0u) {
        c->base_level = o->signal_cdb;
        c->anchor_level = o->signal_cdb;
        c->level_n = 1;
    } else if (e->learning) {
        learn_level(c, o->signal_cdb);
        c->anchor_level = c->base_level;
    }

    if (learned && !e->learning) {
        track_changes(e, c, o, new_scan);
    }
    store_details(c, o);
    if (e->learning) {
        adopt_details(c);
    }

    c->flags = (uint16_t)(c->flags & ~F_XTAL);
    if ((o->flags & CS_OBS_PRECISE) != 0u) {
        c->xtal_ppb = o->xtal_ppb;
        c->flags |= F_XTAL;
        if (frequency_reference(e, &ref)) {
            rel = ref - o->xtal_ppb;
            have_rel = true;
            c->obs_rel = rel;
            c->flags |= F_OBS_REL;
        }
    }
    if (have_rel && e->learning) {
        learn_rel(c, rel);
    }

    if (learned && !e->learning) {
        int32_t shift;
        bool env = false;
        shift = common_shift(e, c->rx_gain, &env);
        track_run(&c->run[RUN_LEVEL], (int32_t)c->last_level - c->base_level - shift >= e->cfg.level_jump_cdb,
                  new_scan);
        drift_level(e, c, o->signal_cdb);
        if (have_rel && (c->flags & F_BASE_REL) != 0u) {
            const int32_t moved = magnitude(rel - c->base_rel);
            track_run(&c->run[RUN_FREQ], e->cfg.freq_check && moved > e->cfg.freq_threshold_ppb, new_scan);
            if ((int64_t)moved * 2 < e->cfg.freq_threshold_ppb) {
                c->base_rel += (rel - c->base_rel) / LEVEL_STEP_DIV;
            }
        }
    }
}

cs_status_t cs_rules_observe(cs_rules_t *r, const cs_obs_t *obs, uint64_t now_ms, cs_event_t *ev,
                             bool *have_event)
{
    engine_t *e;
    cell_t *c;
    reasons_t rs;
    cs_status_t st;
    int32_t shift;
    bool env = false;

    if (ev != NULL) {
        memset(ev, 0, sizeof *ev);
    }
    if (have_event != NULL) {
        *have_event = false;
    }
    if (obs == NULL || ev == NULL || have_event == NULL) {
        return CS_ERR_ARG;
    }
    st = check_engine(r);
    if (st != CS_OK) {
        return st;
    }
    if (!obs_valid(obs)) {
        return CS_ERR_VALUE;
    }
    e = engine_of(r);
    advance_time(e, now_ms);

    c = find_cell(e, obs->rat, obs->freq_khz, obs->pci);
    if (c == NULL) {
        c = take_slot(e, obs);
        if (c == NULL) {
            count_up32(&e->table_full);
            return CS_ERR_SPACE;
        }
        start_cell(e, c, obs);
    }
    take_observation(e, c, obs);
    if (e->learning) {
        return CS_OK;
    }

    memset(&rs, 0, sizeof rs);
    shift = common_shift(e, c->rx_gain, &env);
    if ((c->flags & F_LEARNED) != 0u) {
        change_reasons(e, c, obs->freq_khz, &rs);
    } else {
        new_cell_reasons(e, c, obs->freq_khz, shift, &rs);
    }
    if (env) {
        add_reason(&rs, CS_RSN_ENV_CHANGED, 0, shift, 0);
    }
    if (event_due(e, c, &rs)) {
        fill_event(e, c, obs->scan_id, obs->freq_khz, &rs, ev);
        *have_event = true;
    } else if (env && (c->flags & F_LEARNED) != 0u &&
               (!e->env_reported || e->clock_ms - e->env_event_ms >= e->cfg.cooldown_ms)) {
        /* the change of surroundings is logged once, not once per cell */
        const uint16_t score = c->score;
        memset(&rs, 0, sizeof rs);
        add_reason(&rs, CS_RSN_ENV_CHANGED, 0, shift, 0);
        fill_event(e, c, obs->scan_id, obs->freq_khz, &rs, ev);
        c->score = score;
        *have_event = true;
    }
    return CS_OK;
}

typedef struct {
    cs_event_t *evs;
    uint16_t max;
    uint16_t n;
} out_t;

/* Add ENV_CHANGED if it holds, then write the event if there is room. */
static void emit_from_coverage(engine_t *e, cell_t *c, uint32_t scan_id, reasons_t *rs, out_t *out)
{
    bool env = false;
    const int32_t shift = common_shift(e, c->rx_gain, &env);
    cs_event_t lost;
    if (env) {
        add_reason(rs, CS_RSN_ENV_CHANGED, 0, shift, 0);
    }
    if (out->n < out->max) {
        fill_event(e, c, scan_id, c->freq_khz, rs, &out->evs[out->n]);
        out->n++;
    } else {
        fill_event(e, c, scan_id, c->freq_khz, rs, &lost);
        count_up32(&e->events_dropped);
    }
}

static bool covers(const cs_coverage_t *cov, const cell_t *c)
{
    unsigned i;
    if (c->rat != cov->rat || ((c->flags & F_COVERED) != 0u && c->cov_scan_id == cov->scan_id)) {
        return false;
    }
    for (i = 0; i < cov->nranges && i < CS_COV_RANGES_MAX; i++) {
        if (c->freq_khz >= cov->ranges[i].lo_khz && c->freq_khz <= cov->ranges[i].hi_khz) {
            return true;
        }
    }
    return false;
}

static void check_absent(engine_t *e, cell_t *c, uint32_t scan_id, out_t *out)
{
    reasons_t rs;
    if (c->misses < e->cfg.absent_misses || c->covered < PRESENCE_MIN_SCANS ||
        (uint32_t)c->heard * 100u < (uint32_t)e->cfg.absent_presence_pct * c->covered) {
        return;
    }
    memset(&rs, 0, sizeof rs);
    add_reason(&rs, CS_RSN_ABSENT, 1, c->misses, (int32_t)((uint32_t)c->heard * 100u / c->covered));
    if (event_due(e, c, &rs)) {
        emit_from_coverage(e, c, scan_id, &rs, out);
    }
}

/* A cell that is not in the baseline has been missed often enough to leave the table. */
static void end_short_lived(engine_t *e, cell_t *c, uint32_t scan_id, out_t *out)
{
    const uint16_t previous = c->score;
    if (c->reported != 0u && confirmed(e, c)) {
        reasons_t rs;
        memset(&rs, 0, sizeof rs);
        add_reason(&rs, CS_RSN_SHORT_LIVED, (unsigned)previous + 1u,
                   (int32_t)(c->sightings > INT32_MAX ? INT32_MAX : c->sightings), 0);
        if (event_due(e, c, &rs)) {
            emit_from_coverage(e, c, scan_id, &rs, out);
        }
    }
    retire(e, c, previous);
}

cs_status_t cs_rules_cover(cs_rules_t *r, const cs_coverage_t *cov, uint64_t now_ms, cs_event_t *evs,
                           uint16_t max, uint16_t *n)
{
    engine_t *e;
    cs_status_t st;
    out_t out;
    unsigned i = 0, step, limit;

    if (n != NULL) {
        *n = 0;
    }
    if (cov == NULL || n == NULL || (evs == NULL && max != 0u)) {
        return CS_ERR_ARG;
    }
    st = check_engine(r);
    if (st != CS_OK) {
        return st;
    }
    if (!coverage_valid(cov)) {
        return CS_ERR_VALUE;
    }
    e = engine_of(r);
    advance_time(e, now_ms);
    if (cov->no_capture != 0u || cov->not_tunable != 0u ||
        (cov->flags & (CS_COV_STOPPED_EARLY | CS_COV_TABLE_FULL)) != 0u) {
        return CS_OK; /* a scan that could not look everywhere says nothing about absence */
    }
    out.evs = evs;
    out.max = max;
    out.n = 0;
    limit = e->count; /* each step handles one cell, either advancing or removing it */
    for (step = 0; step < limit && i < e->count; step++) {
        cell_t *c = cell_of(e, i);
        if (!covers(cov, c)) {
            i++;
            continue;
        }
        c->flags |= F_COVERED;
        c->cov_scan_id = cov->scan_id;
        if ((c->flags & F_SEEN) != 0u && c->scan_id == cov->scan_id) {
            if (c->covered >= PRESENCE_CAP) {
                c->covered /= 2u;
                c->heard /= 2u;
            }
            c->covered++;
            c->heard++;
            i++;
            continue;
        }
        if (c->misses < UINT16_MAX) {
            c->misses++;
        }
        if (e->learning) {
            i++;
        } else if ((c->flags & F_LEARNED) != 0u) {
            check_absent(e, c, cov->scan_id, &out);
            i++;
        } else if (c->misses >= e->cfg.short_lived_misses &&
                   (confirmed(e, c) || e->clock_ms - c->seen_ms >= e->cfg.window_ms)) {
            /* An unconfirmed cell is kept for the window as well, or one that transmits now and then would be
             * forgotten each time before it was confirmed. */
            end_short_lived(e, c, cov->scan_id, &out);
            remove_cell(e, i);
        } else {
            i++;
        }
    }
    *n = out.n;
    return CS_OK;
}

static cs_status_t find_for_operator(cs_rules_t *r, uint8_t rat, uint32_t freq_khz, uint16_t pci, cell_t **out)
{
    const cs_status_t st = check_engine(r);
    if (st != CS_OK) {
        return st;
    }
    if (rat != CS_RAT_LTE && rat != CS_RAT_NR) {
        return CS_ERR_ARG;
    }
    *out = find_cell(engine_of(r), rat, freq_khz, pci);
    return *out != NULL ? CS_OK : CS_ERR_EMPTY;
}

cs_status_t cs_rules_accept(cs_rules_t *r, uint8_t rat, uint32_t freq_khz, uint16_t pci)
{
    cell_t *c = NULL;
    const cs_status_t st = find_for_operator(r, rat, freq_khz, pci, &c);
    if (st != CS_OK) {
        return st;
    }
    adopt_details(c);
    c->base_level = c->last_level;
    c->anchor_level = c->last_level;
    c->level_n = 1;
    if ((c->flags & F_OBS_REL) != 0u) {
        c->base_rel = c->obs_rel;
        c->rel_n = 1;
        c->flags |= F_BASE_REL;
    }
    c->freq_khz = (uint32_t)((int32_t)c->freq_khz + c->last_off_khz);
    c->last_off_khz = 0;
    return CS_OK;
}

cs_status_t cs_rules_forget(cs_rules_t *r, uint8_t rat, uint32_t freq_khz, uint16_t pci)
{
    cell_t *c = NULL;
    engine_t *e;
    retired_t *t;
    const cs_status_t st = find_for_operator(r, rat, freq_khz, pci, &c);
    if (st != CS_OK) {
        return st;
    }
    e = engine_of(r);
    t = find_retired(e, rat, c->freq_khz, pci);
    if (t != NULL) {
        t->rat = 0;
    }
    remove_cell(e, (unsigned)((const cs_rules_cell_t *)(const void *)c - e->slots));
    return CS_OK;
}

cs_status_t cs_rules_status(const cs_rules_t *r, cs_rules_status_t *out)
{
    const engine_t *e;
    cs_status_t st;
    unsigned i;
    if (out == NULL) {
        return CS_ERR_ARG;
    }
    memset(out, 0, sizeof *out);
    st = check_engine(r);
    if (st != CS_OK) {
        return st;
    }
    e = engine_const(r);
    out->learning = e->learning;
    out->learned_ms = e->learned_ms;
    out->capacity = e->capacity;
    out->cells = e->count;
    for (i = 0; i < e->count; i++) {
        if ((cell_of(e, i)->flags & F_LEARNED) != 0u) {
            out->learned++;
        }
    }
    out->table_full = e->table_full;
    out->events_dropped = e->events_dropped;
    return CS_OK;
}

cs_status_t cs_rules_cell_at(const cs_rules_t *r, uint16_t index, cs_rules_cell_info_t *out)
{
    const engine_t *e;
    const cell_t *c;
    const ident_t *id;
    cs_status_t st;
    bool learned;
    if (out == NULL) {
        return CS_ERR_ARG;
    }
    memset(out, 0, sizeof *out);
    st = check_engine(r);
    if (st != CS_OK) {
        return st;
    }
    e = engine_const(r);
    if (index >= e->count) {
        return CS_ERR_EMPTY;
    }
    c = cell_of(e, index);
    learned = (c->flags & F_LEARNED) != 0u;
    out->freq_khz = c->freq_khz;
    out->pci = c->pci;
    out->rat = c->rat;
    out->learned = learned;
    out->has_identity = (c->flags & (learned ? F_BASE_ID : F_OBS_ID)) != 0u;
    if (out->has_identity) {
        id = learned ? &c->base : &c->obs;
        out->plmn.mcc = (uint16_t)(id->plmn[0] / 10000u);
        out->plmn.mnc = (uint16_t)((id->plmn[0] % 10000u) / 10u);
        out->plmn.mnc_digits = (uint8_t)(id->plmn[0] % 10u);
        out->tac = id->tac;
        out->cell_id = id->cell_id;
    }
    out->nprb = learned ? c->base_nprb : c->obs_nprb;
    out->ports = learned ? c->base_ports : c->obs_ports;
    out->level_cdb = learned ? c->base_level : c->last_level;
    out->sightings = c->sightings;
    out->misses_in_row = c->misses;
    return CS_OK;
}

/* ---- persistence ----------------------------------------------------------------------------------- */

/* One cursor for both directions, so that the two layouts cannot differ. Little-endian. */
typedef struct {
    uint8_t *w;       /* writing when not NULL */
    const uint8_t *in;
    size_t pos;
    size_t len;       /* bytes beyond this are neither read nor written */
} cursor_t;

static void io_u8(cursor_t *k, uint8_t *v)
{
    if (k->pos < k->len) {
        if (k->w != NULL) {
            k->w[k->pos] = *v;
        } else {
            *v = k->in[k->pos];
        }
    }
    k->pos++;
}

static void io_bytes(cursor_t *k, uint64_t *v, unsigned n)
{
    uint64_t result = 0;
    unsigned i;
    for (i = 0; i < n && i < 8u; i++) {
        uint8_t b = (uint8_t)(*v >> (8u * i));
        io_u8(k, &b);
        result |= (uint64_t)b << (8u * i);
    }
    *v = result;
}

static void io_u16(cursor_t *k, uint16_t *v)
{
    uint64_t x = *v;
    io_bytes(k, &x, 2);
    *v = (uint16_t)x;
}

static void io_u32(cursor_t *k, uint32_t *v)
{
    uint64_t x = *v;
    io_bytes(k, &x, 4);
    *v = (uint32_t)x;
}

static void io_i16(cursor_t *k, int16_t *v)
{
    uint16_t x = (uint16_t)*v;
    io_u16(k, &x);
    *v = (int16_t)x;
}

static void io_i32(cursor_t *k, int32_t *v)
{
    uint32_t x = (uint32_t)*v;
    io_u32(k, &x);
    *v = (int32_t)x;
}

static void io_bool(cursor_t *k, bool *v)
{
    uint8_t x = *v ? 1u : 0u;
    io_u8(k, &x);
    *v = x != 0u;
}

static void io_ident(cursor_t *k, ident_t *id)
{
    unsigned i;
    for (i = 0; i < CS_PLMN_MAX; i++) {
        io_u32(k, &id->plmn[i]);
    }
    io_u32(k, &id->cell_id);
    io_u16(k, &id->tac);
    io_u8(k, &id->nplmn);
}

static void io_cell(cursor_t *k, cell_t *c)
{
    unsigned i;
    io_bytes(k, &c->seen_ms, 8);
    io_bytes(k, &c->event_ms, 8);
    io_u32(k, &c->freq_khz);
    io_u32(k, &c->scan_id);
    io_u32(k, &c->cov_scan_id);
    io_u32(k, &c->sightings);
    io_u32(k, &c->reported);
    io_ident(k, &c->base);
    io_ident(k, &c->obs);
    io_u32(k, &c->base_nr);
    io_u32(k, &c->obs_nr);
    io_i32(k, &c->base_rel);
    io_i32(k, &c->obs_rel);
    io_i32(k, &c->xtal_ppb);
    io_i16(k, &c->base_level);
    io_i16(k, &c->anchor_level);
    io_i16(k, &c->last_level);
    io_i16(k, &c->last_off_khz);
    io_u16(k, &c->pci);
    io_u16(k, &c->flags);
    io_u16(k, &c->misses);
    io_u16(k, &c->covered);
    io_u16(k, &c->heard);
    io_u16(k, &c->score);
    io_u8(k, &c->rat);
    io_u8(k, &c->rx_gain);
    io_u8(k, &c->level_n);
    io_u8(k, &c->rel_n);
    io_u8(k, &c->base_nprb);
    io_u8(k, &c->obs_nprb);
    io_u8(k, &c->base_ports);
    io_u8(k, &c->obs_ports);
    for (i = 0; i < RUN_COUNT; i++) {
        io_u8(k, &c->run[i]);
    }
}

typedef struct {
    uint64_t clock_ms;
    uint64_t learned_ms;
    uint64_t env_event_ms;
    bool learning;
    bool env_reported;
    uint8_t retired_next;
    retired_t retired[RETIRED_N];
} state_t;

static void io_state(cursor_t *k, state_t *s)
{
    unsigned i;
    io_bytes(k, &s->clock_ms, 8);
    io_bytes(k, &s->learned_ms, 8);
    io_bytes(k, &s->env_event_ms, 8);
    io_bool(k, &s->learning);
    io_bool(k, &s->env_reported);
    io_u8(k, &s->retired_next);
    for (i = 0; i < RETIRED_N; i++) {
        retired_t *t = &s->retired[i];
        io_bytes(k, &t->event_ms, 8);
        io_u32(k, &t->freq_khz);
        io_u32(k, &t->reported);
        io_u16(k, &t->pci);
        io_u16(k, &t->score);
        io_u8(k, &t->rat);
    }
}

/* CRC-32 (IEEE 802.3, reflected) of the saved image without its own CRC field. */
static uint32_t image_crc(const uint8_t *buf, size_t len)
{
    uint32_t crc = 0xFFFFFFFFu;
    size_t i;
    unsigned bit;
    for (i = 0; i < len; i++) {
        if (i >= SAVE_CRC_AT && i < SAVE_HEADER_LEN) {
            continue;
        }
        crc ^= buf[i];
        for (bit = 0; bit < 8u; bit++) {
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
    }
    return ~crc;
}

cs_status_t cs_rules_save(const cs_rules_t *r, uint8_t *buf, size_t cap, size_t *len)
{
    const engine_t *e;
    cs_status_t st;
    cursor_t k;
    state_t s;
    uint32_t magic = SAVE_MAGIC, total, crc = 0;
    uint16_t version = SAVE_VERSION, count;
    unsigned i;

    if (len != NULL) {
        *len = 0;
    }
    if (buf == NULL || len == NULL) {
        return CS_ERR_ARG;
    }
    st = check_engine(r);
    if (st != CS_OK) {
        return st;
    }
    e = engine_const(r);
    count = e->count;
    total = SAVE_FIXED_LEN + (uint32_t)count * SAVE_CELL_LEN;
    if (cap < total) {
        return CS_ERR_SPACE;
    }
    k.w = buf;
    k.in = NULL;
    k.pos = 0;
    k.len = total;
    io_u32(&k, &magic);
    io_u16(&k, &version);
    io_u16(&k, &count);
    io_u32(&k, &total);
    io_u32(&k, &crc);
    memset(&s, 0, sizeof s);
    s.clock_ms = e->clock_ms;
    s.learned_ms = e->learned_ms;
    s.env_event_ms = e->env_event_ms;
    s.learning = e->learning;
    s.env_reported = e->env_reported;
    s.retired_next = e->retired_next;
    memcpy(s.retired, e->retired, sizeof s.retired);
    io_state(&k, &s);
    for (i = 0; i < count; i++) {
        cell_t c = *cell_of(e, i);
        io_cell(&k, &c);
    }
    if (k.pos != total) {
        return CS_ERR_STATE; /* the layout constants disagree with the code */
    }
    crc = image_crc(buf, total);
    k.pos = SAVE_CRC_AT;
    io_u32(&k, &crc);
    *len = total;
    return CS_OK;
}

static bool saved_cell_valid(const cell_t *c)
{
    return (c->rat == CS_RAT_LTE || c->rat == CS_RAT_NR) && c->freq_khz >= 1u && c->freq_khz <= CS_FREQ_MAX_KHZ &&
           c->level_n <= MEAN_SAMPLES_MAX && c->rel_n <= MEAN_SAMPLES_MAX && c->base.nplmn <= CS_PLMN_MAX &&
           c->obs.nplmn <= CS_PLMN_MAX;
}

cs_status_t cs_rules_load(cs_rules_t *r, const uint8_t *buf, size_t len)
{
    engine_t *e;
    cs_status_t st;
    cursor_t k;
    state_t s;
    cell_t c;
    uint32_t magic = 0, total = 0, crc = 0;
    uint16_t version = 0, count = 0;
    size_t cells_at;
    unsigned i;

    if (buf == NULL) {
        return CS_ERR_ARG;
    }
    st = check_engine(r);
    if (st != CS_OK) {
        return st;
    }
    if (len < SAVE_FIXED_LEN) {
        return CS_ERR_STATE;
    }
    e = engine_of(r);
    k.w = NULL;
    k.in = buf;
    k.pos = 0;
    k.len = len;
    io_u32(&k, &magic);
    io_u16(&k, &version);
    io_u16(&k, &count);
    io_u32(&k, &total);
    io_u32(&k, &crc);
    if (magic != SAVE_MAGIC || version != SAVE_VERSION || total != len || crc != image_crc(buf, len) ||
        len != SAVE_FIXED_LEN + (size_t)count * SAVE_CELL_LEN) {
        return CS_ERR_STATE;
    }
    if (count > e->capacity) {
        return CS_ERR_SPACE;
    }
    memset(&s, 0, sizeof s);
    io_state(&k, &s);
    cells_at = k.pos;
    for (i = 0; i < count; i++) { /* check everything before the engine is touched */
        memset(&c, 0, sizeof c);
        io_cell(&k, &c);
        if (!saved_cell_valid(&c)) {
            return CS_ERR_STATE;
        }
    }

    memset(e->slots, 0, (size_t)e->capacity * sizeof e->slots[0]);
    k.pos = cells_at;
    for (i = 0; i < count; i++) {
        cell_t *slot = cell_of(e, i);
        io_cell(&k, slot);
        /* times and scan ids of the last boot say nothing about this one */
        slot->flags = (uint16_t)(slot->flags & ~(F_SEEN | F_COVERED));
    }
    e->count = count;
    e->clock_ms = s.clock_ms;
    e->learned_ms = s.learned_ms;
    e->env_event_ms = s.env_event_ms;
    e->learning = s.learning;
    e->env_reported = s.env_reported;
    e->retired_next = s.retired_next;
    memcpy(e->retired, s.retired, sizeof e->retired);
    e->time_valid = false;
    return CS_OK;
}
