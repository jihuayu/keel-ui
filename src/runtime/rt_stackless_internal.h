#pragma once

#include "kovar/runtime/rt_stackless.h"

#if !defined(__wasm__)
kovar_async_frame_hdr_t** kovar_async_frame_slot(void);
#endif

#if !defined(KOVAR_WASM_MINIMAL)
void kovar_async_slab_read_stats(kovar_sl_stats_t* stats);
#endif
