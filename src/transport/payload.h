#ifndef TEMPO_TRANSPORT_PAYLOAD_H
#define TEMPO_TRANSPORT_PAYLOAD_H
#include "tempo/exchange.h"
#include <float.h>
#include <math.h>
#include <string.h>
_Static_assert(sizeof(float)==4 && FLT_RADIX==2 && FLT_MANT_DIG==24 && FLT_MAX_EXP==128,"wire profile requires IEEE binary32");
_Static_assert(sizeof(double)==8 && DBL_MANT_DIG==53 && DBL_MAX_EXP==1024,"wire profile requires IEEE binary64");
static inline bool payload_valid(const tempo_payload_t *v)
{
    if (v->type<TEMPO_TYPE_BOOL || v->type>TEMPO_TYPE_BYTES) return false;
    if (v->type==TEMPO_TYPE_BYTES) return !v->size || v->bytes;
    return !v->size && !v->bytes && (v->type!=TEMPO_TYPE_FLOAT32 || isfinite(v->scalar.f32)) &&
        (v->type!=TEMPO_TYPE_FLOAT64 || isfinite(v->scalar.f64));
}
static inline uint64_t payload_bits(const tempo_payload_t *v)
{
    uint64_t bits=0; uint32_t small;
    switch(v->type) {
    case TEMPO_TYPE_BOOL: bits=v->scalar.b?1:0; break;
    case TEMPO_TYPE_INT64: memcpy(&bits,&v->scalar.i64,8); break;
    case TEMPO_TYPE_FLOAT32: memcpy(&small,&v->scalar.f32,4); bits=small; break;
    case TEMPO_TYPE_FLOAT64: memcpy(&bits,&v->scalar.f64,8); break;
    default: break;
    }
    return bits;
}
static inline int payload_decode(uint32_t type,uint64_t bits,uint32_t count,const uint8_t *bytes,tempo_payload_t *out)
{
    tempo_payload_t v={.type=(tempo_type_t)type,.size=count};
    switch(type) {
    case TEMPO_TYPE_BOOL: if (bits>1) return TEMPO_ERR_IO; v.scalar.b=bits!=0; break;
    case TEMPO_TYPE_INT64: memcpy(&v.scalar.i64,&bits,8); break;
    case TEMPO_TYPE_FLOAT32: {
        if (bits>UINT32_MAX) return TEMPO_ERR_IO;
        uint32_t small=(uint32_t)bits; memcpy(&v.scalar.f32,&small,4); break;
    }
    case TEMPO_TYPE_FLOAT64: memcpy(&v.scalar.f64,&bits,8); break;
    case TEMPO_TYPE_BYTES: if (bits) return TEMPO_ERR_IO; v.bytes=count?bytes:NULL; break;
    default: return TEMPO_ERR_IO;
    }
    if (!payload_valid(&v)) return TEMPO_ERR_IO;
    *out=v; return TEMPO_OK;
}
#endif
