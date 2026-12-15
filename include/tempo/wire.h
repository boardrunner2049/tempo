#ifndef TEMPO_WIRE_H
#define TEMPO_WIRE_H
#include "tempo/policy.h"
#ifdef __cplusplus
extern "C" {
#endif
#define TEMPO_WIRE_VERSION 2u
#define TEMPO_WIRE_HEADER_SIZE 64u
#define TEMPO_WIRE_MAX_PAYLOAD 16777216u
/* Wire v2 adds coordinator-driven event Time Warp messages 0x100..0x107.
 * Other extension codes and older wire versions are rejected explicitly. */
typedef enum tempo_wire_type {
    TEMPO_WIRE_REGISTER=1, TEMPO_WIRE_CAPABILITIES=2,
    TEMPO_WIRE_INITIALIZE=3, TEMPO_WIRE_READY=4,
    TEMPO_WIRE_TIME_REQUEST=5, TEMPO_WIRE_BOUND_UPDATE=6,
    TEMPO_WIRE_TIME_GRANT=7, TEMPO_WIRE_INPUT_BATCH=8,
    TEMPO_WIRE_OUTPUT_BATCH=9, TEMPO_WIRE_EVENT=10,
    TEMPO_WIRE_REACHED=11, TEMPO_WIRE_FAILURE=12,
    TEMPO_WIRE_FINISHED=13, TEMPO_WIRE_SHUTDOWN=14,
    TEMPO_WIRE_TW_SAVE=256, TEMPO_WIRE_TW_RESTORE=257,
    TEMPO_WIRE_TW_RELEASE=258, TEMPO_WIRE_TW_PREPARE=259,
    TEMPO_WIRE_TW_COMMIT=260, TEMPO_WIRE_TW_STATE=261,
    TEMPO_WIRE_TW_ACK=262, TEMPO_WIRE_TW_EVENT=263
} tempo_wire_type_t;
/* Host descriptor, never serialized as a raw structure. Payload is borrowed
 * for encode; it is copied. Epoch and origin sequence must be nonzero.
 * Source/destination are stable routing IDs; origin/sequence identify the
 * original producer stream and survive broker forwarding. Request ID zero
 * means not associated with a request. Coverage refers to the origin stream.
 * This framing layer validates the envelope, not run state or payload schema. */
typedef struct tempo_wire_message {
    uint32_t abi_version, struct_size;
    tempo_wire_type_t type;
    uint32_t source, destination, origin;
    uint64_t epoch, sequence, request_id, covered_sequence;
    uint32_t payload_size;
    const uint8_t *payload;
} tempo_wire_message_t;
typedef struct tempo_wire_frame tempo_wire_frame_t;
typedef struct tempo_wire_decoder tempo_wire_decoder_t;
typedef struct tempo_wire_peer tempo_wire_peer_t;
/* limit is in [0,MAX_PAYLOAD]. Every output handle is NULL on failure.
 * Frame owns its immutable serialized bytes and decoded payload view. */
TEMPO_API int tempo_wire_encode(const tempo_wire_message_t *,uint32_t limit,tempo_wire_frame_t **);
TEMPO_API const tempo_wire_message_t *tempo_wire_message(const tempo_wire_frame_t *);
TEMPO_API const uint8_t *tempo_wire_bytes(const tempo_wire_frame_t *,size_t *size);
TEMPO_API void tempo_wire_frame_free(tempo_wire_frame_t *);
TEMPO_API tempo_wire_decoder_t *tempo_wire_decoder_new(uint32_t limit);
TEMPO_API void tempo_wire_decoder_free(tempo_wire_decoder_t *);
/* Consume at most one frame. PROGRESSED yields one owned frame; WAITING means
 * an incomplete frame. *consumed permits concatenated frames without loss.
 * Invalid headers poison this decoder; reset by destroying it. Empty input is
 * permitted. EOF is COMPLETE only between frames, otherwise ERR_IO. */
TEMPO_API int tempo_wire_feed(tempo_wire_decoder_t *,const uint8_t *,size_t,
                               size_t *consumed,tempo_wire_frame_t **);
TEMPO_API int tempo_wire_eof(tempo_wire_decoder_t *);
TEMPO_API const char *tempo_wire_decoder_error(const tempo_wire_decoder_t *);
/* Native reliable-stream endpoint. On success takes ownership of fd and sets
 * O_NONBLOCK. On failure caller retains fd. Name is copied (1..127 bytes).
 * No threads, callbacks, clock advancement, reconnect or Python execution.
 * max_queued_bytes bounds serialized pending writes, including frame headers.
 * All functions are single-owner, not concurrently callable. */
typedef struct tempo_wire_peer_config {
    uint32_t abi_version, struct_size;
    int fd;
    uint32_t max_payload;
    uint64_t max_queued_bytes;
    const char *name;
} tempo_wire_peer_config_t;
TEMPO_API int tempo_wire_peer_new(const tempo_wire_peer_config_t *,tempo_wire_peer_t **);
TEMPO_API void tempo_wire_peer_free(tempo_wire_peer_t *);
/* Send takes frame ownership only on OK. Queue overflow is recoverable by
 * flushing and retrying; it never discards a simulation frame. */
TEMPO_API int tempo_wire_send(tempo_wire_peer_t *,tempo_wire_frame_t *);
/* Bounded nonblocking IO; budget must be positive. Flush returns COMPLETE
 * when empty, WAITING on EAGAIN, PROGRESSED after a partial successful flush.
 * Receive yields PROGRESSED with one owned frame, WAITING without a frame, or
 * COMPLETE on clean read EOF. Errors are sticky and name endpoint/operation.
 * A clean read EOF does not discard pending writes (TCP half-close). */
TEMPO_API int tempo_wire_flush(tempo_wire_peer_t *,size_t budget);
TEMPO_API int tempo_wire_receive(tempo_wire_peer_t *,size_t budget,tempo_wire_frame_t **);
TEMPO_API uint64_t tempo_wire_queued_bytes(const tempo_wire_peer_t *);
TEMPO_API const char *tempo_wire_peer_error(const tempo_wire_peer_t *);
#ifdef __cplusplus
}
#endif
#endif
