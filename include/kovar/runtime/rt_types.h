#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "kovar/runtime/rt_mem.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
    KOVAR_STR_TAG_SSO = 0x00,
    KOVAR_STR_TAG_STATIC = 0x40,
    KOVAR_STR_TAG_ISLAND = 0x80,
    KOVAR_STR_TAG_MASK = 0xc0,
    KOVAR_STR_INLINE_CAP = 23,
};

typedef struct {
    union {
        struct {
            uint8_t buf[KOVAR_STR_INLINE_CAP];
            uint8_t meta;
        } sso;
        struct {
#if UINTPTR_MAX == UINT32_MAX
#ifdef __cplusplus
            alignas(8)
#else
            _Alignas(8)
#endif
#endif
            const uint8_t* ptr;
#if UINTPTR_MAX == UINT32_MAX
            uint32_t ptr_high;
#endif
            kovar_chunk_mgr_t* owner_island;
#if UINTPTR_MAX == UINT32_MAX
            uint32_t owner_high;
#endif
            uint32_t len;
            uint8_t pad[3];
            uint8_t meta;
        } view;
    } u;
} kovar_str_t;

typedef kovar_str_t kovar_german_bytes_t;

bool kovar_utf8_validate(const uint8_t* data, size_t len);
kovar_str_t kovar_str_from_utf8(const uint8_t* data, size_t len, bool* ok);
/* lit must name valid UTF-8 with static lifetime. */
kovar_str_t kovar_str_from_static(const char* lit, size_t len);
/* NULL selects the process arena. Exhaustion traps. */
kovar_str_t kovar_str_evacuate(kovar_str_t s, kovar_chunk_mgr_t* dst_island);
/* ABI compatibility. Island values and slices borrow their storage. */
kovar_str_t kovar_str_retain(kovar_str_t s);
void kovar_str_release(kovar_str_t s);
size_t kovar_str_len(kovar_str_t s);
const uint8_t* kovar_str_data(const kovar_str_t* s);
kovar_str_t kovar_str_slice(kovar_str_t s, size_t start, size_t end, bool* ok);
bool kovar_str_eq(kovar_str_t a, kovar_str_t b);
bool kovar_str_is_sso(kovar_str_t s);
bool kovar_str_is_static(kovar_str_t s);
bool kovar_str_is_island(kovar_str_t s);

/* Compiler entry points use explicit addresses on every target. */
void kovar_str_value_concat(kovar_str_t* out, const kovar_str_t* a, const kovar_str_t* b);
void kovar_str_value_copy(kovar_str_t* out, const uint8_t* data, size_t len, uint32_t require_backing);
void kovar_str_value_evacuate(kovar_str_t* out, const kovar_str_t* s);
void kovar_str_value_slice_bytes(kovar_str_t* out, const kovar_str_t* s, int64_t start, int64_t end);
bool kovar_str_value_eq(const kovar_str_t* a, const kovar_str_t* b);
/* Borrow a C result for the lifetime promised by its FFI function. A null
 * owner distinguishes this view from storage allocated in a Kovar island. */
void kovar_str_value_borrow_cstr(kovar_str_t* out, const char* s);
/* The scratch buffer must outlive the foreign call. */
const char* kovar_str_value_cstr(const kovar_str_t* s, char scratch[24]);
/* Address-taking FFI can hold the pointer beyond a single call. */
const char* kovar_str_value_address(const kovar_str_t* s);

/* Arbitrary bytes. An invalid span or allocation failure traps. */
kovar_german_bytes_t kovar_gbytes_from(const uint8_t* data, size_t len);
kovar_german_bytes_t kovar_gbytes_evacuate(kovar_german_bytes_t b, kovar_chunk_mgr_t* dst_island);
size_t kovar_gbytes_len(kovar_german_bytes_t b);
const uint8_t* kovar_gbytes_data(const kovar_german_bytes_t* b);

/* A cold error owns a packet independent of all memory scopes. Context and
 * fields return immutable views of the same packet. Free the packet exactly
 * once through any view after the last use of every view and borrowed string.
 * Access and edits to a packet must be serialized by its owner. */
typedef int64_t kovar_cold_err_t;
kovar_cold_err_t kovar_cold_err_new(const char* code, const char* msg);
kovar_cold_err_t kovar_cold_err_from_report(const char* code, const char* msg, const char* context);
kovar_cold_err_t kovar_cold_err_context(kovar_cold_err_t h, const char* code, const char* msg);
kovar_cold_err_t kovar_cold_err_with_field(kovar_cold_err_t h, const char* key, const char* val, bool opaque);
const char* kovar_cold_err_code(kovar_cold_err_t h);
const char* kovar_cold_err_message(kovar_cold_err_t h);
const char* kovar_cold_err_root_code(kovar_cold_err_t h);
const char* kovar_cold_err_root_message(kovar_cold_err_t h);
int64_t kovar_cold_err_depth(kovar_cold_err_t h);
bool kovar_cold_err_has_code(kovar_cold_err_t h, const char* code);
const char* kovar_cold_err_format_chain(kovar_cold_err_t h);
void kovar_cold_err_free(kovar_cold_err_t h);
int64_t kovar_cold_err_live_count(void);

/* A scoped buffer and its string storage belong to the arena active at
 * creation. Outside a scope, release the buffer with kovar_buf_free.
 * The string view is NUL-terminated and may change when the buffer is edited. */
int64_t kovar_buf_new(void);
void kovar_buf_push_byte(int64_t h, int64_t ch);
void kovar_buf_push_str(int64_t h, const char* s);
/* Borrow text through end bytes, without requiring a terminator. */
void kovar_buf_push_text_slice(int64_t h, const char* text, int64_t start, int64_t end);
/* The address is valid until the next buffer write or free. */
int64_t kovar_buf_data_address(int64_t h);
/* Reserve aligned caller storage immediately before the buffer handle.
 * Free with the same prefix size. */
int64_t kovar_buf_new_with_prefix(int64_t bytes);
void kovar_buf_free_with_prefix(int64_t h, int64_t bytes);
void kovar_buf_reset(int64_t h);
/* Consume validated UTF-8 bytes and store the String value in buffer storage.
 * The returned address is valid until the next write or free. */
int64_t kovar_buf_take_text_value(int64_t h);
/* Borrow a kovar_str_t at value_address for the duration of this append. */
void kovar_buf_push_json_quoted(int64_t h, int64_t value_address, bool key);
/* Scan UTF-8 JSON content through the first quote or backslash.
 * Return -1 at EOF or -2 for invalid content. */
int64_t kovar_json_scan_string_run(int64_t address, int64_t size, int64_t pos);
void kovar_buf_push_span(int64_t h, const uint8_t* s, size_t n);
size_t kovar_buf_byte_len(int64_t h);
void kovar_buf_push_i64(int64_t h, int64_t v);
/* Status-returning bootstrap variants return -1 on an injected failure. */
int64_t kovar_buf_push_byte_r(int64_t h, int64_t ch);
int64_t kovar_buf_push_str_r(int64_t h, const char* s);
int64_t kovar_buf_push_i64_r(int64_t h, int64_t v);
const char* kovar_buf_as_str(int64_t h);
/* Copy the buffer's current contents into an arena-aware NUL-terminated
 * string. Outside a scoped arena the caller owns the returned bytes. */
const char* kovar_buf_take_str(int64_t h);
void kovar_buf_free(int64_t h);
int64_t kovar_buf_clear(int64_t h);

/* O(1) bounds-checked byte load without an implicit strlen. */
int64_t kovar_str_byte_at_known(const char* s, int64_t len, int64_t idx);

// Managed Vec[i64] with structural version and callback pin
typedef struct {
    int64_t* data;
    size_t len;
    size_t cap;
    uint32_t version;
    uint32_t iter_pin;
} kovar_vec_i64_t;

void kovar_vec_i64_init(kovar_vec_i64_t* v);
void kovar_vec_i64_free(kovar_vec_i64_t* v);
bool kovar_vec_i64_try_reserve(kovar_vec_i64_t* v, size_t extra);
bool kovar_vec_i64_push(kovar_vec_i64_t* v, int64_t val);
void kovar_vec_i64_iter_begin(kovar_vec_i64_t* v);
void kovar_vec_i64_iter_end(kovar_vec_i64_t* v);
void kovar_vec_i64_check_version(const kovar_vec_i64_t* v, uint32_t expected);

/* Typed-buffer clients snapshot a version for read iteration and pin storage
 * around callbacks with a mutable element view. Raw writes through the legacy
 * data pointer are the client's responsibility. */
uint32_t kovar_typed_buf_version(int64_t handle);
void kovar_typed_buf_check_version(int64_t handle, uint32_t expected);
void kovar_typed_buf_iter_begin(int64_t handle);
void kovar_typed_buf_iter_end(int64_t handle);

// Open-addressing Map[i64, i64] with per-domain RNG hash seed (anti-HashDoS & deterministic replay)
typedef struct {
    int64_t* keys;
    int64_t* vals;
    uint8_t* states;  // 0 = empty, 1 = occupied, 2 = tombstone
    size_t cap;
    size_t len;
    uint64_t seed;
    uint32_t version;
    uint32_t iter_pin;
} kovar_map_i64_t;

void kovar_map_i64_init(kovar_map_i64_t* m, uint64_t rng_seed);
void kovar_map_i64_free(kovar_map_i64_t* m);
bool kovar_map_i64_put(kovar_map_i64_t* m, int64_t key, int64_t val);
bool kovar_map_i64_get(const kovar_map_i64_t* m, int64_t key, int64_t* out);
bool kovar_map_i64_remove(kovar_map_i64_t* m, int64_t key);
void kovar_map_i64_iter_begin(kovar_map_i64_t* m);
void kovar_map_i64_iter_end(kovar_map_i64_t* m);
void kovar_map_i64_check_version(const kovar_map_i64_t* m, uint32_t expected);

/* Runtime helpers for container-backed storage. */
bool kovar_collection_check_unpinned(uint32_t pin);
void kovar_collection_begin_pin(uint32_t* pin);
void kovar_collection_end_pin(uint32_t* pin);
void kovar_collection_check_version(uint32_t version, uint32_t expected);

// Open-addressing Set[i64]
typedef struct {
    kovar_map_i64_t inner;
} kovar_set_i64_t;

void kovar_set_i64_init(kovar_set_i64_t* s, uint64_t rng_seed);
void kovar_set_i64_free(kovar_set_i64_t* s);
bool kovar_set_i64_insert(kovar_set_i64_t* s, int64_t key);
bool kovar_set_i64_contains(const kovar_set_i64_t* s, int64_t key);

// Zero-heap stack FixedVec[i64, 64] for @no_alloc paths
#define KOVAR_FIXED_VEC_MAX 64
typedef struct {
    int64_t data[KOVAR_FIXED_VEC_MAX];
    size_t len;
    size_t cap;
} kovar_fixed_vec_i64_t;

void kovar_fixed_vec_i64_init(kovar_fixed_vec_i64_t* v, size_t cap);
bool kovar_fixed_vec_i64_try_push(kovar_fixed_vec_i64_t* v, int64_t val);
bool kovar_fixed_vec_i64_pop(kovar_fixed_vec_i64_t* v, int64_t* out);

#ifdef __cplusplus
}
#endif
