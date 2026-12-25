/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Replay protection, serial line form and the store-and-forward ring. Expected behaviour is the comments
 * in cell_record.h; the ring is also compared with a plain array model. */
#include "cell_record.h"

#include <stdio.h>
#include <string.h>

static int failures = 0;

#define CHECK(cond) \
    do { \
        if (!(cond)) { \
            failures++; \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        } \
    } while (0)

static cs_status_t replay(cs_replay_t *s, uint32_t boot, uint32_t seq)
{
    cs_header_t h;
    memset(&h, 0, sizeof h);
    h.type = CS_REC_HEARTBEAT;
    h.node_id = 7u;
    h.boot_id = boot;
    h.seq = seq;
    return cs_replay_check(s, &h);
}

static void test_replay(void)
{
    cs_replay_t s;
    cs_replay_t before;
    cs_header_t h;

    memset(&s, 0, sizeof s);
    CHECK(replay(&s, 3u, 0u) == CS_OK); /* the first record of a node, seq 0 */
    CHECK(replay(&s, 3u, 0u) == CS_ERR_REPLAY);
    CHECK(replay(&s, 3u, 1u) == CS_OK);
    CHECK(replay(&s, 3u, 0u) == CS_ERR_REPLAY);
    CHECK(replay(&s, 3u, 500u) == CS_OK); /* gaps are allowed */
    before = s;
    CHECK(replay(&s, 2u, 1000u) == CS_ERR_REPLAY); /* older boot, larger seq */
    CHECK(replay(&s, 3u, 499u) == CS_ERR_REPLAY);
    CHECK(s.seen == before.seen && s.boot_id == before.boot_id && s.seq == before.seq);
    CHECK(replay(&s, 4u, 0u) == CS_OK); /* newer boot restarts seq */
    CHECK(replay(&s, 3u, 600u) == CS_ERR_REPLAY);
    CHECK(replay(&s, 4u, UINT32_MAX) == CS_OK);
    CHECK(replay(&s, 4u, UINT32_MAX) == CS_ERR_REPLAY);
    CHECK(replay(&s, 4u, 0u) == CS_ERR_REPLAY); /* seq does not wrap */
    CHECK(replay(&s, UINT32_MAX, 0u) == CS_OK);

    before = s;
    memset(&h, 0, sizeof h);
    h.type = CS_REC_ACK;
    h.node_id = 7u;
    CHECK(cs_replay_check(&s, &h) == CS_ERR_ARG);
    CHECK(replay(&s, 0u, 1u) == CS_ERR_ARG);
    CHECK(cs_replay_check(NULL, &h) == CS_ERR_ARG);
    CHECK(cs_replay_check(&s, NULL) == CS_ERR_ARG);
    CHECK(s.seen == before.seen && s.boot_id == before.boot_id && s.seq == before.seq);
}

static void test_line(void)
{
    uint8_t frame[CS_FRAME_MAX];
    char line[CS_LINE_MAX + 1u];
    size_t n = 999u;
    size_t i;
    static const uint8_t some[5] = { 0x00u, 0x09u, 0x0Au, 0xF0u, 0xFFu };

    _Static_assert(CS_LINE_MAX == 414u, "line size in docs/ARCHITECTURE.md");
    CHECK(cs_frame_to_line(some, sizeof some, line, sizeof line, &n) == CS_OK);
    CHECK(n == 15u);
    CHECK(strcmp(line, "CSF 00090af0ff\n") == 0);

    for (i = 0; i < sizeof frame; i++) {
        frame[i] = 0xABu;
    }
    CHECK(cs_frame_to_line(frame, CS_FRAME_MAX, line, CS_LINE_MAX, &n) == CS_OK);
    CHECK(n == CS_LINE_MAX - 1u);
    CHECK(line[n] == '\0' && line[n - 1u] == '\n' && line[n - 2u] == 'b' && line[n - 3u] == 'a');
    CHECK(strlen(line) == n);

    memset(line, 'x', sizeof line);
    CHECK(cs_frame_to_line(frame, CS_FRAME_MAX, line, CS_LINE_MAX - 1u, &n) == CS_ERR_SPACE);
    CHECK(n == 0u && line[0] == '\0' && line[CS_LINE_MAX - 1u] == 'x');
    CHECK(cs_frame_to_line(some, sizeof some, line, 16u, &n) == CS_OK);
    CHECK(cs_frame_to_line(some, sizeof some, line, 15u, &n) == CS_ERR_SPACE);
    CHECK(cs_frame_to_line(some, 0u, line, sizeof line, &n) == CS_ERR_ARG);
    CHECK(cs_frame_to_line(frame, CS_FRAME_MAX + 1u, line, sizeof line, &n) == CS_ERR_ARG);
    CHECK(cs_frame_to_line(some, sizeof some, line, 0u, &n) == CS_ERR_ARG);
    CHECK(n == 0u);
    CHECK(cs_frame_to_line(NULL, 5u, line, sizeof line, &n) == CS_ERR_ARG);
    CHECK(cs_frame_to_line(some, sizeof some, NULL, sizeof line, &n) == CS_ERR_ARG);
    CHECK(cs_frame_to_line(some, sizeof some, line, sizeof line, NULL) == CS_ERR_ARG);
}

#define MIN_FRAME (CS_HEADER_LEN + CS_TAG_LEN) /* 44 */

/* A stand-in frame: the ring only reads boot_id (offset 8) and seq (offset 12) of the header. The rest is
 * filled from a tag so that the copy can be checked. */
static void fake_frame(uint8_t *f, size_t len, uint32_t boot, uint32_t seq)
{
    size_t i;
    for (i = 0; i < len; i++) {
        f[i] = (uint8_t)(boot * 31u + seq * 7u + i);
    }
    for (i = 0; i < 4u; i++) {
        f[8u + i] = (uint8_t)(boot >> (8u * i));
        f[12u + i] = (uint8_t)(seq >> (8u * i));
    }
}

static cs_status_t push(cs_ring_t *r, uint32_t boot, uint32_t seq, size_t len)
{
    uint8_t f[CS_FRAME_MAX];
    fake_frame(f, len, boot, seq);
    return cs_ring_push(r, f, len);
}

static bool holds(const cs_ring_t *r, uint16_t index, uint32_t boot, uint32_t seq, size_t len)
{
    uint8_t f[CS_FRAME_MAX];
    const uint8_t *got = NULL;
    size_t got_len = 0u;
    fake_frame(f, len, boot, seq);
    return cs_ring_peek(r, index, &got, &got_len) == CS_OK && got_len == len && memcmp(got, f, len) == 0;
}

static uint16_t count_of(const cs_ring_t *r)
{
    uint16_t count = 999u;
    uint32_t dropped = 0u;
    CHECK(cs_ring_stats(r, &count, &dropped) == CS_OK);
    return count;
}

static uint32_t dropped_of(const cs_ring_t *r)
{
    uint16_t count = 0u;
    uint32_t dropped = 999u;
    CHECK(cs_ring_stats(r, &count, &dropped) == CS_OK);
    return dropped;
}

static void test_ring_args(void)
{
    static cs_ring_slot_t slots[2];
    cs_ring_t r;
    cs_ring_t zero;
    cs_ack_t ack = { 1u, 0u };
    uint8_t f[CS_FRAME_MAX + 1u];
    const uint8_t *p = f;
    size_t len = 9u;
    uint16_t count = 9u;
    uint32_t dropped = 9u;

    memset(&r, 0, sizeof r);
    memset(&zero, 0, sizeof zero);
    CHECK(cs_ring_init(NULL, slots, 2u) == CS_ERR_ARG);
    CHECK(cs_ring_init(&r, NULL, 2u) == CS_ERR_ARG);
    CHECK(cs_ring_init(&r, slots, 0u) == CS_ERR_ARG);
    CHECK(memcmp(&r, &zero, sizeof r) == 0);

    /* A zeroed, never initialised ring is refused, not dereferenced. */
    memset(f, 0, sizeof f);
    CHECK(cs_ring_push(&r, f, MIN_FRAME) == CS_ERR_STATE);
    CHECK(cs_ring_peek(&r, 0u, &p, &len) == CS_ERR_STATE);
    CHECK(p == NULL && len == 0u);
    CHECK(cs_ring_pop(&r) == CS_ERR_STATE);
    CHECK(cs_ring_release(&r, &ack) == CS_ERR_STATE);
    CHECK(cs_ring_stats(&r, &count, &dropped) == CS_ERR_STATE);
    CHECK(count == 0u && dropped == 0u);

    CHECK(cs_ring_init(&r, slots, 2u) == CS_OK);
    CHECK(cs_ring_push(NULL, f, MIN_FRAME) == CS_ERR_ARG);
    CHECK(cs_ring_push(&r, NULL, MIN_FRAME) == CS_ERR_ARG);
    CHECK(cs_ring_push(&r, f, MIN_FRAME - 1u) == CS_ERR_ARG);
    CHECK(cs_ring_push(&r, f, CS_FRAME_MAX + 1u) == CS_ERR_ARG);
    CHECK(cs_ring_push(&r, f, 0u) == CS_ERR_ARG);
    CHECK(count_of(&r) == 0u);
    p = f;
    len = 9u;
    CHECK(cs_ring_peek(&r, 0u, &p, &len) == CS_ERR_EMPTY);
    CHECK(p == NULL && len == 0u);
    CHECK(cs_ring_pop(&r) == CS_ERR_EMPTY);
    CHECK(cs_ring_release(&r, &ack) == CS_OK);
    CHECK(cs_ring_peek(NULL, 0u, &p, &len) == CS_ERR_ARG);
    CHECK(cs_ring_peek(&r, 0u, NULL, &len) == CS_ERR_ARG);
    CHECK(cs_ring_peek(&r, 0u, &p, NULL) == CS_ERR_ARG);
    CHECK(cs_ring_pop(NULL) == CS_ERR_ARG);
    CHECK(cs_ring_release(NULL, &ack) == CS_ERR_ARG);
    CHECK(cs_ring_release(&r, NULL) == CS_ERR_ARG);
    ack.boot_id = 0u;
    CHECK(cs_ring_release(&r, &ack) == CS_ERR_ARG);
    CHECK(cs_ring_stats(NULL, &count, &dropped) == CS_ERR_ARG);
    CHECK(cs_ring_stats(&r, NULL, &dropped) == CS_ERR_ARG);
    CHECK(cs_ring_stats(&r, &count, NULL) == CS_ERR_ARG);
}

static void test_ring_overflow_and_release(void)
{
    static cs_ring_slot_t slots[4];
    cs_ring_t r;
    cs_ack_t ack;
    uint32_t i;

    CHECK(cs_ring_init(&r, slots, 4u) == CS_OK);
    CHECK(push(&r, 1u, 0u, MIN_FRAME) == CS_OK);
    CHECK(push(&r, 1u, 1u, CS_FRAME_MAX) == CS_OK);
    CHECK(count_of(&r) == 2u && dropped_of(&r) == 0u);
    CHECK(holds(&r, 0u, 1u, 0u, MIN_FRAME));
    CHECK(holds(&r, 1u, 1u, 1u, CS_FRAME_MAX));
    for (i = 2u; i < 7u; i++) {
        CHECK(push(&r, 1u, i, MIN_FRAME + i) == CS_OK);
    }
    CHECK(count_of(&r) == 4u && dropped_of(&r) == 3u); /* 7 pushed, 4 kept: seq 3..6 */
    for (i = 0u; i < 4u; i++) {
        CHECK(holds(&r, (uint16_t)i, 1u, 3u + i, MIN_FRAME + 3u + i));
    }
    CHECK(cs_ring_pop(&r) == CS_OK); /* 4, 5, 6 remain across the wrap */
    CHECK(count_of(&r) == 3u && dropped_of(&r) == 3u);
    CHECK(holds(&r, 0u, 1u, 4u, MIN_FRAME + 4u));

    ack.boot_id = 1u;
    ack.seq = 3u;
    CHECK(cs_ring_release(&r, &ack) == CS_OK);
    CHECK(count_of(&r) == 3u);
    ack.seq = 5u;
    CHECK(cs_ring_release(&r, &ack) == CS_OK);
    CHECK(count_of(&r) == 1u && dropped_of(&r) == 3u); /* released frames are not "dropped" */
    CHECK(holds(&r, 0u, 1u, 6u, MIN_FRAME + 6u));

    CHECK(push(&r, 2u, 0u, MIN_FRAME) == CS_OK);
    CHECK(push(&r, 2u, 1u, MIN_FRAME) == CS_OK);
    ack.seq = 100u; /* boot 1: everything of boot 1, nothing of boot 2 */
    CHECK(cs_ring_release(&r, &ack) == CS_OK);
    CHECK(count_of(&r) == 2u);
    CHECK(holds(&r, 0u, 2u, 0u, MIN_FRAME));
    ack.boot_id = 3u; /* a later boot releases every earlier frame, whatever its seq */
    ack.seq = 0u;
    CHECK(cs_ring_release(&r, &ack) == CS_OK);
    CHECK(count_of(&r) == 0u);

    /* "every frame" not newer goes, wherever it sits; the others keep their order. */
    CHECK(push(&r, 1u, 9u, MIN_FRAME) == CS_OK);
    CHECK(push(&r, 1u, 2u, MIN_FRAME + 1u) == CS_OK);
    CHECK(push(&r, 1u, 8u, MIN_FRAME + 2u) == CS_OK);
    CHECK(push(&r, 1u, 3u, MIN_FRAME + 3u) == CS_OK);
    ack.boot_id = 1u;
    ack.seq = 5u;
    CHECK(cs_ring_release(&r, &ack) == CS_OK);
    CHECK(count_of(&r) == 2u);
    CHECK(holds(&r, 0u, 1u, 9u, MIN_FRAME));
    CHECK(holds(&r, 1u, 1u, 8u, MIN_FRAME + 2u));

    r.dropped = UINT32_MAX - 1u; /* private field, set to reach the saturation the header promises */
    for (i = 0u; i < 8u; i++) {
        CHECK(push(&r, 1u, 10u + i, MIN_FRAME) == CS_OK);
    }
    CHECK(dropped_of(&r) == UINT32_MAX);
}

/* A frame may be pushed again from the slot it was peeked from, also when that slot is being replaced. */
static void test_ring_self_push(void)
{
    static cs_ring_slot_t slot[1];
    cs_ring_t r;
    const uint8_t *p = NULL;
    size_t len = 0u;

    CHECK(cs_ring_init(&r, slot, 1u) == CS_OK);
    CHECK(push(&r, 1u, 1u, MIN_FRAME) == CS_OK);
    CHECK(cs_ring_peek(&r, 0u, &p, &len) == CS_OK);
    CHECK(cs_ring_push(&r, p, len) == CS_OK);
    CHECK(holds(&r, 0u, 1u, 1u, MIN_FRAME));
    CHECK(count_of(&r) == 1u && dropped_of(&r) == 1u);
}

/* Random pushes, pops and releases against an array that shifts down. */
static void test_ring_model(void)
{
    enum { CAP = 7 };
    static cs_ring_slot_t slots[CAP];
    uint32_t model[CAP];
    uint32_t n = 0u;
    uint32_t model_dropped = 0u;
    uint32_t next_seq = 0u;
    uint32_t state = 0x9E3779B9u;
    uint32_t it;
    cs_ring_t r;

    CHECK(cs_ring_init(&r, slots, CAP) == CS_OK);
    for (it = 0u; it < 20000u; it++) {
        uint32_t op;
        uint32_t i;
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        op = state % 8u;
        if (op < 5u) {
            if (n == CAP) {
                memmove(model, model + 1, (CAP - 1u) * sizeof model[0]);
                n--;
                model_dropped++;
            }
            model[n++] = next_seq;
            CHECK(push(&r, 5u, next_seq, MIN_FRAME + next_seq % 161u) == CS_OK);
            next_seq++;
        } else if (op < 7u) {
            CHECK(cs_ring_pop(&r) == (n == 0u ? CS_ERR_EMPTY : CS_OK));
            if (n > 0u) {
                memmove(model, model + 1, (n - 1u) * sizeof model[0]);
                n--;
            }
        } else {
            cs_ack_t ack;
            uint32_t kept = 0u;
            uint32_t back = (state >> 8) % 10u;
            ack.boot_id = 5u;
            ack.seq = next_seq > back ? next_seq - back : 0u;
            for (i = 0u; i < n; i++) {
                if (model[i] > ack.seq) {
                    model[kept++] = model[i];
                }
            }
            n = kept;
            CHECK(cs_ring_release(&r, &ack) == CS_OK);
        }
        CHECK(count_of(&r) == n);
        CHECK(dropped_of(&r) == model_dropped);
        for (i = 0u; i < n; i++) {
            CHECK(holds(&r, (uint16_t)i, 5u, model[i], MIN_FRAME + model[i] % 161u));
        }
        if (failures > 20) {
            return;
        }
    }
    CHECK(model_dropped > 100u);
}

int main(void)
{
    test_replay();
    test_line();
    test_ring_args();
    test_ring_overflow_and_release();
    test_ring_self_push();
    test_ring_model();
    printf("cell_record_store_test: %d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
