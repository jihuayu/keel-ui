#pragma once

typedef struct {
    char* data;
    size_t len;
    size_t cap;
    void* arena;
} kovar_c_strbuf_t;

#if defined(KOVAR_WASM_MINIMAL)
#define KOVAR_STRBUF_INTERNAL static
#else
#define KOVAR_STRBUF_INTERNAL
#endif

KOVAR_STRBUF_INTERNAL int64_t kovar_strbuf_push_byte(int64_t h, int64_t ch);
KOVAR_STRBUF_INTERNAL int64_t kovar_strbuf_push_str(int64_t h, const char* s);
KOVAR_STRBUF_INTERNAL int64_t kovar_strbuf_push_i64(int64_t h, int64_t v);
