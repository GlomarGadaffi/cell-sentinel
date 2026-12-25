/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* firmware/sentinel/no_tx.cmake with text files in place of nm's output (docs/ARCHITECTURE.md 6.4 and gate
 * G1): a clean list passes, each forbidden prefix fails, and so does a list that shows nothing. */
#include <stdio.h>
#include <stdlib.h>

static int failures;
#define CHECK(c)                                                  \
    do {                                                          \
        if (!(c)) {                                               \
            failures++;                                           \
            printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c);    \
        }                                                         \
    } while (0)

#define FIXTURE "sentinel_fw_no_tx_fixture.txt"
#define BASE                                        \
    "42000000 T app_main\n"                         \
    "42000100 T esp_sdr_rx_capture_at\n"            \
    "42000200 t esp_sdr_init\n"                     \
    "42000300 T force_txon_mode\n"                  \
    "42000310 T esp_phy_init\n"                     \
    "42000320 T esp_phy_enable\n"                   \
    "42000330 T esp_phy_wifi_rx\n"                  \
    "42000340 T esp_phy_ble_rx\n"                   \
    "         U esp_now_send\n"                     \
    "3fc90000 b esp_wifi_init_flag\n"

/* Exit status of the check on this symbol list, with nm replaced by `command`. */
static int run(const char *symbols, const char *command)
{
    char line[1024];
    FILE *f = fopen(FIXTURE, "wb");
    if (f == NULL || fputs(symbols, f) < 0 || fclose(f) != 0) {
        printf("cannot write %s\n", FIXTURE);
        exit(2);
    }
    const int n = snprintf(line, sizeof(line),
                           "cmake \"-DNM=%s\" -DELF=" FIXTURE " -P \"%s/firmware/sentinel/no_tx.cmake\"", command,
                           CS_REPO_DIR);
    if (n < 0 || (size_t)n >= sizeof(line)) {
        exit(2);
    }
    (void)fflush(stdout);
    return system(line);
}

int main(void)
{
    static const char *const forbidden[] = {
        "esp_sdr_dac_play",   "esp_sdr_tx_loop_buf",  "esp_sdr_tx_set_gain.constprop.0", "esp_wifi_init",
        "esp_wifi_start",     "esp_wifi_80211_tx",    "esp_wifi_internal_tx",            "esp_bt_controller_init",
        "esp_now_send",
        /* ESP-IDF's RF-test transmit calls (esp_phy_cert_test.h, v6.1.1); librftest is linked here */
        "esp_phy_wifi_tx",    "esp_phy_wifi_tx_tone", "esp_phy_ble_tx",                  "esp_phy_bt_tx_tone",
        "esp_phy_tx_contin_en", "esp_phy_test_start_stop", "esp_phy_11ax_tx_set",
    };
    static const char types[] = "TtWw";
    char list[1024];
    CHECK(run(BASE, "cmake;-E;cat") == 0);
    CHECK(run("42000000 T app_main\r\n42000100 T esp_sdr_init\r\n", "cmake;-E;cat") == 0);
    for (size_t i = 0; i < sizeof(forbidden) / sizeof(forbidden[0]); i++) {
        const int n = snprintf(list, sizeof(list), BASE "42000400 %c %s\n", types[i % 4U], forbidden[i]);
        CHECK(n > 0 && (size_t)n < sizeof(list));
        printf("expect a failure for %s\n", forbidden[i]);
        CHECK(run(list, "cmake;-E;cat") != 0);
    }
    printf("expect failures: no app_main, empty list, nm failing\n");
    CHECK(run("42000100 T esp_sdr_init\n", "cmake;-E;cat") != 0);
    CHECK(run("", "cmake;-E;cat") != 0);
    CHECK(run(BASE, "cmake;-E;false") != 0);
    printf("%d failures\n", failures);
    return failures == 0 ? 0 : 1;
}
