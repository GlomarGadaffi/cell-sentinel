/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* NVS namespace "sentinel": node id, key, boot count and the rule engine's saved state. The crystal value is
 * board_xtal's. Flash writes stall the CPU: call only between scans. NVS allocates from the heap itself (an
 * exception to "no heap after init"). */
#include <string.h>

#include "nvs.h"
#include "nvs_flash.h"

#include "sn_node.h"

static const char space[] = "sentinel";
static const char key_node[] = "node";
static const char key_key[] = "key";
static const char key_boot[] = "boot";
static const char key_rules[] = "rules";

static bool s_up;

cs_status_t sn_store_init(void)
{
    s_up = nvs_flash_init() == ESP_OK;
    return s_up ? CS_OK : CS_ERR_STATE;
}

bool sn_store_up(void)
{
    return s_up;
}

static cs_status_t open_space(nvs_open_mode_t mode, nvs_handle_t *h)
{
    if (!s_up) {
        return CS_ERR_STATE;
    }
    const esp_err_t err = nvs_open(space, mode, h);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return CS_ERR_EMPTY; /* read-only and never written */
    }
    return err == ESP_OK ? CS_OK : CS_ERR_STATE;
}

cs_status_t sn_store_load_identity(sn_node_t *n)
{
    nvs_handle_t h;
    size_t len = CS_KEY_LEN;
    const cs_status_t st = open_space(NVS_READONLY, &h);
    if (st != CS_OK) {
        return st == CS_ERR_EMPTY ? CS_OK : st;
    }
    cs_status_t result = CS_OK;
    esp_err_t err = nvs_get_u32(h, key_node, &n->node_id);
    if (err != ESP_OK) {
        n->node_id = 0;
        if (err != ESP_ERR_NVS_NOT_FOUND) {
            result = CS_ERR_STATE;
        }
    }
    err = nvs_get_blob(h, key_key, n->key, &len);
    n->have_key = err == ESP_OK && len == CS_KEY_LEN;
    if (!n->have_key) {
        memset(n->key, 0, sizeof(n->key));
        if (err != ESP_ERR_NVS_NOT_FOUND) {
            result = CS_ERR_STATE;
        }
    }
    nvs_close(h);
    return result;
}

cs_status_t sn_store_next_boot_id(uint32_t *boot_id)
{
    nvs_handle_t h;
    uint32_t v = 0;
    const cs_status_t st = open_space(NVS_READWRITE, &h);
    *boot_id = 0;
    if (st != CS_OK) {
        return st;
    }
    esp_err_t err = nvs_get_u32(h, key_boot, &v);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        v = 0;
        err = ESP_OK;
    }
    if (err == ESP_OK && v != UINT32_MAX) {
        v++;
        err = nvs_set_u32(h, key_boot, v);
        if (err == ESP_OK) {
            err = nvs_commit(h);
        }
    } else {
        err = ESP_FAIL;
    }
    nvs_close(h);
    if (err != ESP_OK) {
        return CS_ERR_STATE;
    }
    *boot_id = v;
    return CS_OK;
}

static cs_status_t finish_write(nvs_handle_t h, esp_err_t err)
{
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err == ESP_OK ? CS_OK : CS_ERR_STATE;
}

cs_status_t sn_store_node_id(uint32_t node_id)
{
    nvs_handle_t h;
    const cs_status_t st = open_space(NVS_READWRITE, &h);
    return st != CS_OK ? st : finish_write(h, nvs_set_u32(h, key_node, node_id));
}

cs_status_t sn_store_key(const uint8_t key[CS_KEY_LEN])
{
    nvs_handle_t h;
    const cs_status_t st = open_space(NVS_READWRITE, &h);
    return st != CS_OK ? st : finish_write(h, nvs_set_blob(h, key_key, key, CS_KEY_LEN));
}

cs_status_t sn_store_rules(const uint8_t *buf, size_t len)
{
    nvs_handle_t h;
    const cs_status_t st = open_space(NVS_READWRITE, &h);
    return st != CS_OK ? st : finish_write(h, nvs_set_blob(h, key_rules, buf, len));
}

cs_status_t sn_store_load_rules(uint8_t *buf, size_t cap, size_t *len)
{
    nvs_handle_t h;
    size_t size = cap;
    *len = 0;
    const cs_status_t st = open_space(NVS_READONLY, &h);
    if (st != CS_OK) {
        return st;
    }
    const esp_err_t err = nvs_get_blob(h, key_rules, buf, &size);
    nvs_close(h);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return CS_ERR_EMPTY;
    }
    if (err != ESP_OK) {
        return CS_ERR_STATE;
    }
    *len = size;
    return CS_OK;
}
