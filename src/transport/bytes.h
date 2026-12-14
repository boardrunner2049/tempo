#ifndef TEMPO_TRANSPORT_BYTES_H
#define TEMPO_TRANSPORT_BYTES_H
#include <stdint.h>
static inline void put16(uint8_t *p,uint16_t v) { p[0]=(uint8_t)(v>>8); p[1]=(uint8_t)v; }
static inline void put32(uint8_t *p,uint32_t v) { for (unsigned i=0;i<4;i++) p[i]=(uint8_t)(v>>(24-8*i)); }
static inline void put64(uint8_t *p,uint64_t v) { for (unsigned i=0;i<8;i++) p[i]=(uint8_t)(v>>(56-8*i)); }
static inline uint16_t get16(const uint8_t *p) { return (uint16_t)((uint16_t)p[0]<<8|p[1]); }
static inline uint32_t get32(const uint8_t *p) { uint32_t v=0; for (unsigned i=0;i<4;i++) v=v<<8|p[i]; return v; }
static inline uint64_t get64(const uint8_t *p) { uint64_t v=0; for (unsigned i=0;i<8;i++) v=v<<8|p[i]; return v; }
#endif
