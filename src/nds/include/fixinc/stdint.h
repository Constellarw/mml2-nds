#ifndef MML2_FIX_STDINT_H
#define MML2_FIX_STDINT_H
#include_next <stdint.h>
#undef uint32_t
#define uint32_t unsigned int
#undef int32_t
#define int32_t int
#endif
