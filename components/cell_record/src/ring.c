/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* The store-and-forward ring: sealed frames in caller-provided slots, oldest at head. */
#include "cell_record.h"

#include <string.h>

#include "cr_wire.h"

#define FRAME_BOOT_OFF 8u
#define FRAME_SEQ_OFF 12u

_Static_assert(CS_FRAME_MAX <= UINT8_MAX, "a slot stores the frame length in one byte");

static bool ring_ready(const cs_ring_t *ring)
{
    return ring->slots != NULL && ring->capacity > 0u && ring->head < ring->capacity
           && ring->count <= ring->capacity;
}

/* The slot of the frame `index` places after the oldest; index < capacity. */
static cs_ring_slot_t *slot_at(const cs_ring_t *ring, uint32_t index)
{
    return &ring->slots[((uint32_t)ring->head + index) % ring->capacity];
}

static void drop_oldest(cs_ring_t *ring)
{
    slot_at(ring, 0u)->len = 0u;
    ring->head = (uint16_t)(((uint32_t)ring->head + 1u) % ring->capacity);
    ring->count--;
}

static bool newer_than(const cs_ring_slot_t *slot, const cs_ack_t *ack)
{
    uint32_t boot = cr_get32(slot->data + FRAME_BOOT_OFF);
    uint32_t seq = cr_get32(slot->data + FRAME_SEQ_OFF);
    return boot > ack->boot_id || (boot == ack->boot_id && seq > ack->seq);
}

cs_status_t cs_ring_init(cs_ring_t *ring, cs_ring_slot_t *slots, uint16_t capacity)
{
    uint32_t i;

    if (ring == NULL || slots == NULL || capacity == 0u) {
        return CS_ERR_ARG;
    }
    for (i = 0u; i < capacity; i++) {
        slots[i].len = 0u;
    }
    ring->slots = slots;
    ring->capacity = capacity;
    ring->head = 0u;
    ring->count = 0u;
    ring->dropped = 0u;
    return CS_OK;
}

cs_status_t cs_ring_push(cs_ring_t *ring, const uint8_t *frame, size_t len)
{
    cs_ring_slot_t *slot;

    if (ring == NULL || frame == NULL || len < CS_HEADER_LEN + CS_TAG_LEN || len > CS_FRAME_MAX) {
        return CS_ERR_ARG;
    }
    if (!ring_ready(ring)) {
        return CS_ERR_STATE;
    }
    if (ring->count == ring->capacity) {
        drop_oldest(ring);
        if (ring->dropped < UINT32_MAX) {
            ring->dropped++;
        }
    }
    slot = slot_at(ring, ring->count);
    memmove(slot->data, frame, len); /* frame may be a pointer obtained from cs_ring_peek */
    slot->len = (uint8_t)len;
    ring->count++;
    return CS_OK;
}

cs_status_t cs_ring_peek(const cs_ring_t *ring, uint16_t index, const uint8_t **frame, size_t *len)
{
    const cs_ring_slot_t *slot;

    if (frame != NULL) {
        *frame = NULL;
    }
    if (len != NULL) {
        *len = 0u;
    }
    if (ring == NULL || frame == NULL || len == NULL) {
        return CS_ERR_ARG;
    }
    if (!ring_ready(ring)) {
        return CS_ERR_STATE;
    }
    if (index >= ring->count) {
        return CS_ERR_EMPTY;
    }
    slot = slot_at(ring, index);
    *frame = slot->data;
    *len = slot->len;
    return CS_OK;
}

cs_status_t cs_ring_pop(cs_ring_t *ring)
{
    if (ring == NULL) {
        return CS_ERR_ARG;
    }
    if (!ring_ready(ring)) {
        return CS_ERR_STATE;
    }
    if (ring->count == 0u) {
        return CS_ERR_EMPTY;
    }
    drop_oldest(ring);
    return CS_OK;
}

cs_status_t cs_ring_release(cs_ring_t *ring, const cs_ack_t *ack)
{
    uint32_t total;
    uint32_t kept = 0u;
    uint32_t i;

    if (ring == NULL || ack == NULL || ack->boot_id == 0u) {
        return CS_ERR_ARG;
    }
    if (!ring_ready(ring)) {
        return CS_ERR_STATE;
    }
    /* Frames are normally pushed in order, so the acknowledged ones are at the front: drop those without
     * moving anything. */
    total = ring->count;
    for (i = 0u; i < total && !newer_than(slot_at(ring, 0u), ack); i++) {
        drop_oldest(ring);
    }
    /* Close the gaps left by any acknowledged frame further back. */
    total = ring->count;
    for (i = 0u; i < total; i++) {
        const cs_ring_slot_t *from = slot_at(ring, i);
        if (newer_than(from, ack)) {
            if (kept != i) {
                *slot_at(ring, kept) = *from;
            }
            kept++;
        }
    }
    for (i = kept; i < total; i++) {
        slot_at(ring, i)->len = 0u;
    }
    ring->count = (uint16_t)kept;
    return CS_OK;
}

cs_status_t cs_ring_stats(const cs_ring_t *ring, uint16_t *count, uint32_t *dropped)
{
    if (count != NULL) {
        *count = 0u;
    }
    if (dropped != NULL) {
        *dropped = 0u;
    }
    if (ring == NULL || count == NULL || dropped == NULL) {
        return CS_ERR_ARG;
    }
    if (!ring_ready(ring)) {
        return CS_ERR_STATE;
    }
    *count = ring->count;
    *dropped = ring->dropped;
    return CS_OK;
}
