#pragma once

#include <stdbool.h>
#include <stddef.h>

#if defined(__wasm__)
#include "kovar/runtime/rt_wasm.h"
#else
#include <stdlib.h>
#endif

#if defined(KOVAR_WASM_MINIMAL)
#define kovar_rt_audit_allow_alloc() true
#define kovar_rt_audit_resize(old_size, new_size) ((void)(old_size), (void)(new_size))
#define kovar_rt_audit_change_handles(delta) ((void)(delta))
#define kovar_rt_audit_malloc(size) malloc(size)
#define kovar_rt_audit_calloc(size) calloc(1, (size))
#define kovar_rt_audit_realloc(ptr, old_size, new_size) ((void)(old_size), realloc((ptr), (new_size)))
#define kovar_rt_audit_free(ptr, size) ((void)(size), free(ptr))
#else
bool kovar_rt_audit_allow_alloc(void);
void kovar_rt_audit_resize(size_t old_size, size_t new_size);
void kovar_rt_audit_change_handles(int delta);

static inline void* kovar_rt_audit_malloc(size_t size) {
    if (!kovar_rt_audit_allow_alloc()) return NULL;
    void* ptr = malloc(size);
    if (ptr) kovar_rt_audit_resize(0, size);
    return ptr;
}

static inline void* kovar_rt_audit_calloc(size_t size) {
    if (!kovar_rt_audit_allow_alloc()) return NULL;
    void* ptr = calloc(1, size);
    if (ptr) kovar_rt_audit_resize(0, size);
    return ptr;
}

/* Audited growth always requests a positive size. */
static inline void* kovar_rt_audit_realloc(void* ptr, size_t old_size, size_t new_size) {
    if (!kovar_rt_audit_allow_alloc()) return NULL;
    void* data = realloc(ptr, new_size);
    if (data) kovar_rt_audit_resize(old_size, new_size);
    return data;
}

static inline void kovar_rt_audit_free(void* ptr, size_t size) {
    if (!ptr) return;
    free(ptr);
    kovar_rt_audit_resize(size, 0);
}
#endif
