/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Replay protection and the serial line form of a frame. */
#include "cell_record.h"

#include <string.h>

#define LINE_PREFIX "CSF "
#define LINE_PREFIX_LEN 4u

cs_status_t cs_replay_check(cs_replay_t *state, const cs_header_t *hdr)
{
    if (state == NULL || hdr == NULL || hdr->type == (uint8_t)CS_REC_ACK || hdr->boot_id == 0u) {
        return CS_ERR_ARG;
    }
    if (state->seen
        && (hdr->boot_id < state->boot_id || (hdr->boot_id == state->boot_id && hdr->seq <= state->seq))) {
        return CS_ERR_REPLAY;
    }
    state->seen = true;
    state->boot_id = hdr->boot_id;
    state->seq = hdr->seq;
    return CS_OK;
}

static cs_status_t line_fail(cs_status_t status, char *line, size_t cap)
{
    if (line != NULL && cap > 0u) {
        line[0] = '\0';
    }
    return status;
}

cs_status_t cs_frame_to_line(const uint8_t *frame, size_t frame_len, char *line, size_t cap, size_t *line_len)
{
    static const char digits[] = "0123456789abcdef";
    size_t need;
    size_t at = LINE_PREFIX_LEN;
    size_t i;

    if (line_len != NULL) {
        *line_len = 0u;
    }
    if (frame == NULL || line == NULL || line_len == NULL || cap == 0u || frame_len == 0u
        || frame_len > CS_FRAME_MAX) {
        return line_fail(CS_ERR_ARG, line, cap);
    }
    need = LINE_PREFIX_LEN + 2u * frame_len + 2u; /* newline and NUL */
    if (cap < need) {
        return line_fail(CS_ERR_SPACE, line, cap);
    }
    memcpy(line, LINE_PREFIX, LINE_PREFIX_LEN);
    for (i = 0u; i < frame_len; i++) {
        line[at++] = digits[frame[i] >> 4];
        line[at++] = digits[frame[i] & 0x0Fu];
    }
    line[at++] = '\n';
    line[at] = '\0';
    *line_len = at;
    return CS_OK;
}
