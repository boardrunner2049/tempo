#ifndef TEMPO_WIRE_RECORDS_H
#define TEMPO_WIRE_RECORDS_H
#include "tempo/wire.h"
#include "tempo/adapter.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Version-1 conservative payload schemas. The envelope must have the matching
 * category, no preexisting payload, and the record's nonzero request ID for
 * requests/grants/reached. Bound epoch/coverage must match its envelope.
 * Pack copies every payload byte into an owned frame; *out is NULL on failure.
 * Unpack validates the exact payload length, enum values and representation.
 * Outputs are zeroed on error. Unpacked event bytes borrow the frame lifetime.
 * These operations preserve timestamps/identity; they do not authorize grants,
 * deduplicate frames, or validate a participant against a compiled plan.
 * Provisional time grants and ordinary EVENT records are rejected. TW_EVENT
 * permits provisional event records for the profile-3 commitment protocol.
 * Batch schemas and other control categories are separate protocol services. */
TEMPO_API int tempo_wire_pack_request(const tempo_wire_message_t *,const tempo_time_request_t *,uint32_t limit,tempo_wire_frame_t **);
TEMPO_API int tempo_wire_unpack_request(const tempo_wire_frame_t *,tempo_time_request_t *);
TEMPO_API int tempo_wire_pack_grant(const tempo_wire_message_t *,const tempo_time_grant_t *,uint32_t limit,tempo_wire_frame_t **);
TEMPO_API int tempo_wire_unpack_grant(const tempo_wire_frame_t *,tempo_time_grant_t *);
TEMPO_API int tempo_wire_pack_reached(const tempo_wire_message_t *,const tempo_step_result_t *,uint32_t limit,tempo_wire_frame_t **);
TEMPO_API int tempo_wire_unpack_reached(const tempo_wire_frame_t *,tempo_step_result_t *);
TEMPO_API int tempo_wire_pack_bound(const tempo_wire_message_t *,const tempo_bound_t *,uint32_t limit,tempo_wire_frame_t **);
TEMPO_API int tempo_wire_unpack_bound(const tempo_wire_frame_t *,tempo_bound_t *);
TEMPO_API int tempo_wire_pack_capabilities(const tempo_wire_message_t *,const tempo_capabilities_v2_t *,uint32_t limit,tempo_wire_frame_t **);
TEMPO_API int tempo_wire_unpack_capabilities(const tempo_wire_frame_t *,tempo_capabilities_v2_t *);
/* Event schema includes the original model source/destination IDs and ports,
 * tags, semantic key, cause and transmission identity. Envelope routing IDs
 * may address a worker/broker and need not equal model IDs. Epoch must agree;
 * envelope stream sequence and model effect sequence remain separate fields.
 * Unknown flags/types, nonfinite floats, illegal tags and oversized bytes are
 * errors. Endianness conversion uses IEEE binary32/binary64 bits, not strings. */
TEMPO_API int tempo_wire_pack_event(const tempo_wire_message_t *,const tempo_message_t *,uint32_t limit,tempo_wire_frame_t **);
TEMPO_API int tempo_wire_unpack_event(const tempo_wire_frame_t *,tempo_message_t *);
#ifdef __cplusplus
}
#endif
#endif
