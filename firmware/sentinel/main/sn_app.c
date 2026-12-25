/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* sentinel: a receive-only cell monitor. Scans by plan with NoModem's scanner, feeds the rule engine and reports
 * on the serial console (docs/ARCHITECTURE.md 6.4). */
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"

#include <esp_sdr/dl_decode.h>
#include <esp_sdr/esp_sdr.h>
#include <esp_sdr/esp_sdr_rx.h>

#include "board_xtal.h"
#include "lte_phy_internal.h" /* pusch_arena_init() */
#include "scan.h"
#include "sdr_os.h"

#include "sn_node.h"

#define P sdr_console_printf
#define SN_CORE 1
/* Upstream gives its scan task 16 KB (app_main.c). The margin is assumed; the heartbeat reports the high-water
 * mark. */
#define SN_TASK_STACK 20480u
#define SN_TASK_PRIO 5
#define SN_STEP_PAUSE_MS 10u
#define SN_IDLE_MS 100u
#define SN_RAM_CAPS (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)

uint64_t sn_now_ms(void)
{
    return (uint64_t)(esp_timer_get_time() / 1000);
}

bool sn_learning(const sn_node_t *n)
{
    cs_rules_status_t st;
    return n->rules_ok && cs_rules_status(&n->rules, &st) == CS_OK && st.learning;
}

void sn_apply_xtal(const sn_node_t *n)
{
    const int rc = esp_sdr_set_freq_corr_ppb(n->xtal_stored ? n->xtal_ppb : 0);
    if (rc != 0 && rc != -ERANGE) {
        P("crystal: not applied (%d)\n", rc);
    }
}

bool sn_set_xtal(sn_node_t *n, int32_t ppb)
{
    /* board_xtal_store erases a full or old NVS before it writes: only with NVS known to be good. */
    if (!sn_store_up() || board_xtal_store(ppb) != 0) {
        P("crystal: NOT stored (NVS error)\n");
        return false;
    }
    n->xtal_stored = true;
    n->xtal_ppb = ppb;
    sn_apply_xtal(n);
    return true;
}

void sn_save_rules(sn_node_t *n)
{
    size_t len = 0;
    if (!n->rules_ok) {
        return;
    }
    n->save_ms = sn_now_ms(); /* a failure is tried again after the period, not every step */
    cs_status_t st = cs_rules_save(&n->rules, n->save_buf, CS_RULES_SAVE_MAX(SN_RULES_CELLS), &len);
    if (st == CS_OK) {
        st = sn_store_rules(n->save_buf, len);
    }
    if (st != CS_OK) {
        P("baseline: NOT saved (status %d)\n", (int)st);
    }
}

static bool alloc_storage(sn_node_t *n)
{
    if (heap_caps_get_total_size(MALLOC_CAP_SPIRAM) == 0u) {
        P("no PSRAM: this node does not scan (PSRAM is required)\n");
        return false;
    }
    n->cells = heap_caps_calloc(SN_RULES_CELLS, sizeof(cs_rules_cell_t), MALLOC_CAP_SPIRAM);
    n->slots = heap_caps_calloc(SN_RING_SLOTS, sizeof(cs_ring_slot_t), MALLOC_CAP_SPIRAM);
    n->save_buf = heap_caps_calloc(1, CS_RULES_SAVE_MAX(SN_RULES_CELLS), MALLOC_CAP_SPIRAM);
    n->seen = heap_caps_calloc(1, sizeof(sf_seen_t), MALLOC_CAP_SPIRAM);
    if (n->cells == NULL || n->slots == NULL || n->save_buf == NULL || n->seen == NULL ||
        !sn_scan_alloc()) {
        P("out of PSRAM at start\n");
        return false;
    }
    return true;
}

/* A baseline that may exist but cannot be used must not be replaced by learning whatever is on air now: the node
 * then watches with an empty baseline, which is noisy, and leaves the stored copy alone until the operator
 * decides with a `learn` command (sf_baseline.h). */
static void load_baseline(sn_node_t *n)
{
    size_t len = 0;
    cs_status_t st = sn_store_load_rules(n->save_buf, CS_RULES_SAVE_MAX(SN_RULES_CELLS), &len);
    if (st == CS_ERR_EMPTY) {
        P("baseline: none stored; learning\n");
        return;
    }
    if (st == CS_OK) {
        st = cs_rules_load(&n->rules, n->save_buf, len);
    }
    sf_baseline_loaded(&n->baseline, st);
    if (st == CS_OK) {
        P("baseline: loaded\n");
        return;
    }
    P("baseline: cannot be read (status %d); watching with an empty one, not saved over the stored one\n", (int)st);
    P("baseline: `learn on` learns again; any `learn` command then saves over the stored one\n");
    st = cs_rules_set_learning(&n->rules, false);
    if (st != CS_OK) {
        P("baseline: cannot leave learning (status %d)\n", (int)st);
    }
}

static bool init_rules(sn_node_t *n)
{
    static cs_rules_config_t cfg;
    uint8_t nplan = 0;
    cs_status_t st = cs_rules_default_config(&cfg);
    if (st == CS_OK) {
        st = cs_plan_expected(&n->plan, cfg.plan, CS_RULES_PLAN_MAX, &nplan);
    }
    if (st == CS_OK) {
        cfg.nplan = nplan;
        st = cs_rules_init(&n->rules, &cfg, n->cells, SN_RULES_CELLS);
    }
    if (st != CS_OK) {
        P("rules: start failed (status %d)\n", (int)st);
        return false;
    }
    return true;
}

/* Internal RAM left after a start-up step. The heap is several separate blocks, so the largest one matters as much as
 * the total: a buffer that does not fit stops the scanner. */
static void report_ram(const char *step, int rc)
{
    P("ram: %s (%d): free %u, largest %u\n", step, rc, (unsigned)heap_caps_get_free_size(SN_RAM_CAPS),
      (unsigned)heap_caps_get_largest_free_block(SN_RAM_CAPS));
}

/* The 10 MHz SIB1 reader takes its decoder's block (9 KB) from the heap at its first call and keeps it. Make that call
 * now, while there is a block of that size: later there is none, and the reader fails without a word. One sample and
 * no loaded cell: it allocates and returns. */
static void reserve_sib1_decoder(void)
{
    static const uint32_t no_samples[1];
    uint8_t none[1];
    const size_t before = heap_caps_get_free_size(SN_RAM_CAPS);
    (void)esp_sdr_si_from_capture(no_samples, 1, 0, 5, none, 0);
    const bool taken = heap_caps_get_free_size(SN_RAM_CAPS) < before;
    report_ram("SIB1 decoder", taken ? 0 : -1);
    if (!taken) {
        P("ram: no room for the SIB1 decoder; identities of 10 MHz cells will not be read\n");
    }
}

static void start_node(sn_node_t *n)
{
    /* The large blocks first, before the radio's start-up splits the internal heap: the decoders' 27 KB work arena
     * (app_main.c:185-191), then the scanner's 24 + 24 + 16 KB. Upstream takes the latter after the radio; they
     * need no radio, and this image has less RAM to spare. */
    report_ram("start", 0);
    int rc = pusch_arena_init();
    report_ram("decoder arena", rc);
    if (rc == 0) {
        rc = scan_init(NULL);
        report_ram("scan buffers", rc);
        reserve_sib1_decoder();
    }
    const bool psram = alloc_storage(n);

    n->ring_ok = psram && cs_ring_init(&n->ring, n->slots, SN_RING_SLOTS) == CS_OK;
    if (sn_store_init() != CS_OK) {
        P("NVS: not usable; nothing is stored and no frames are sealed (erase the flash to start over)\n");
    } else {
        if (sn_store_load_identity(n) != CS_OK) {
            P("NVS: identity unreadable\n");
        }
        if (sn_store_next_boot_id(&n->boot_id) != CS_OK) {
            n->boot_id = 0;
            P("NVS: boot count not stored; no frames are sealed\n");
        }
        n->xtal_stored = board_xtal_load(&n->xtal_ppb) == 0;
    }
    if (rc == 0) {
        rc = esp_sdr_set_freq_corr_ppb(n->xtal_stored ? n->xtal_ppb : 0);
    }
    if (rc == 0) {
        rc = esp_sdr_init();
    }
    if (rc == 0) {
        rc = esp_sdr_rx_set_lpf(0);
    }
    if (rc == 0) {
        rc = esp_sdr_rx_set_gain(SN_RX_GAIN);
    }
    report_ram("radio", rc);
    n->radio_ok = rc == 0;
    if (!n->radio_ok) {
        P("radio: start failed (%d); no scanning\n", rc);
    }
    if (cs_plan_init(&n->plan, CS_PLAN_US) != CS_OK || cs_xtal_reset(&n->xtal_samples) != CS_OK) {
        P("plan: start failed\n");
        n->radio_ok = false;
    }
    if (psram && sf_seen_reset(n->seen) == CS_OK && init_rules(n)) {
        n->rules_ok = true;
        load_baseline(n);
    }
    n->was_learning = sn_learning(n);
    n->save_ms = sn_now_ms();
}

static void heartbeat(sn_node_t *n)
{
    static cs_heartbeat_t hb;
    cs_rules_status_t st;
    uint16_t count = 0;
    uint32_t dropped = 0;

    memset(&hb, 0, sizeof(hb));
    hb.reset_reason = (uint8_t)esp_reset_reason();
    hb.xtal_ppb = esp_sdr_get_freq_corr_ppb();
    hb.free_heap = (uint32_t)heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    hb.min_free_stack = (uint32_t)uxTaskGetStackHighWaterMark(NULL); /* bytes; this task only */
    if (n->ring_ok && cs_ring_stats(&n->ring, &count, &dropped) == CS_OK) {
        hb.ring_dropped = dropped;
    }
    hb.scans = n->scans;
    hb.capture_failures = sn_capture_failures();
    if (n->rules_ok && cs_rules_status(&n->rules, &st) == CS_OK) {
        hb.rules_cells = st.cells;
        hb.rules_cells_max = st.capacity;
        hb.events_dropped = st.events_dropped;
        hb.flags |= st.learning ? CS_HB_LEARNING : 0u;
        hb.flags |= st.table_full != 0u ? CS_HB_TABLE_FULL : 0u;
        if (st.table_full != n->table_full_said) {
            n->table_full_said = st.table_full;
            P("rules: table full %lu times; a cell may go unreported\n", (unsigned long)st.table_full);
        }
    }
    hb.flags |= n->xtal_stored ? CS_HB_XTAL_STORED : 0u;
    hb.flags |= heap_caps_get_total_size(MALLOC_CAP_SPIRAM) != 0u ? CS_HB_PSRAM : 0u;
    _Static_assert(sizeof(SN_FW_BUILD) - 1u <= CS_HB_FW_LEN, "the build name does not fit");
    memcpy(hb.fw_build, SN_FW_BUILD, sizeof(SN_FW_BUILD) - 1u);
    sn_out_heartbeat(n, &hb);
}

static void node_task(void *arg)
{
    static cs_plan_step_t step;
    uint64_t beat_ms = 0;
    bool beaten = false;

    (void)arg;
    /* PSRAM: the internal RAM is needed for the scanner. Without PSRAM the node still answers commands. */
    sn_node_t *const n = heap_caps_calloc_prefer(1, sizeof(*n), 2, MALLOC_CAP_SPIRAM, SN_RAM_CAPS);
    if (n == NULL) {
        P("cell-sentinel: no memory for the node\n");
        vTaskDelete(NULL);
        return;
    }
    sn_scan_attach(xTaskGetCurrentTaskHandle());
    P("cell-sentinel %s reset=%d (receive only). `help` lists the commands\n", SN_FW_BUILD, (int)esp_reset_reason());
    start_node(n);
    P("node %lu, boot %lu, key %s\n", (unsigned long)n->node_id, (unsigned long)n->boot_id,
      n->have_key ? "set" : "not set");

    for (;;) { /* the node's life: one command and one plan step a turn */
        sf_line_t *line = sn_console_line();
        sn_console_poll();
        if (line->ready) {
            sn_cmd_run(n, line->buf);
            (void)sf_line_reset(line); /* wipes a typed key */
        }
        if (n->radio_ok && n->rules_ok && cs_plan_next(&n->plan, sn_now_ms(), &step) == CS_OK) {
            sn_scan_step(n, &step);
        } else {
            vTaskDelay(pdMS_TO_TICKS(SN_IDLE_MS));
        }
        /* flash is written here, between scans */
        const bool learning = sn_learning(n);
        if (sf_baseline_may_autosave(&n->baseline) &&
            ((n->was_learning && !learning) || sn_now_ms() - n->save_ms >= SN_SAVE_PERIOD_MS)) {
            sn_save_rules(n);
        }
        n->was_learning = learning;
        if (sf_due(sn_now_ms(), beat_ms, beaten, SF_HEARTBEAT_PERIOD_MS)) {
            beat_ms = sn_now_ms();
            beaten = true;
            heartbeat(n);
        }
        sn_out_drain(n);
        vTaskDelay(pdMS_TO_TICKS(SN_STEP_PAUSE_MS));
    }
}

void app_main(void)
{
    sdr_os_init();
    (void)esp_log_set_vprintf(sdr_console_vprintf);
    /* From the heap, as upstream: it lands in the 21 KB block that no scan buffer can use. A static stack came out of
     * the one block that has to hold two of them, and the scanner did not start (seen in QEMU). */
    if (xTaskCreatePinnedToCore(node_task, "sentinel", SN_TASK_STACK, NULL, SN_TASK_PRIO, NULL, SN_CORE) != pdPASS) {
        P("cell-sentinel: no memory for the task\n");
    }
}
