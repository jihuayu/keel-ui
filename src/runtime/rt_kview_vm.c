#include "kovar/runtime/rt_kview_vm.h"

#include "kovar/runtime/rt_types.h"

#include <float.h>
#include <math.h>
#include <string.h>

enum {
    MODE_NATIVE = 1, MODE_PACKAGE = 2,
    HEADER_SIZE = 32, DIRECTORY_ENTRY_SIZE = 16,
    IMPORT_SIZE = 24, PROGRAM_ENTRY_SIZE = 12,
    MAX_WIRE_MINOR = 1,
    FEATURE_SANDBOX_PKG = 1u << 1,
};

static uint16_t u16(const uint8_t* p) {
    return (uint16_t)(p[0] | (uint16_t)p[1] << 8);
}

static uint32_t u32(const uint8_t* p) {
    return (uint32_t)u16(p) | (uint32_t)u16(p + 2) << 16;
}

static KovarKviewStatus prepare(KovarKviewModule* out, const uint8_t* bytes, size_t length,
                               uint8_t mode, KovarKviewVerify verify, void* context) {
    const bool sandbox = mode == MODE_PACKAGE;
    if (length < HEADER_SIZE || u32(bytes) != UINT32_C(0x3157564b) ||
        u16(bytes + 4) != 1 || u16(bytes + 6) > MAX_WIRE_MINOR || u32(bytes + 16) != length ||
        (!sandbox && ((u32(bytes + 8) & FEATURE_SANDBOX_PKG) != 0 ||
                      u32(bytes + 12) != (UINT32_C(0x10000) | sizeof(void*)))))
        return KOVAR_KVIEW_MODULE_REJECTED;
    if (!verify(context, bytes, length, sandbox)) return KOVAR_KVIEW_MODULE_REJECTED;

    KovarKviewModule module = {0};
    const uint16_t count = u16(bytes + 28);
    if (count > (length - HEADER_SIZE) / DIRECTORY_ENTRY_SIZE)
        return KOVAR_KVIEW_MODULE_REJECTED;
    for (uint16_t i = 0; i < count; ++i) {
        const uint8_t* entry = bytes + HEADER_SIZE + i * DIRECTORY_ENTRY_SIZE;
        const uint32_t offset = u32(entry + 4);
        const uint32_t size = u32(entry + 8);
        if (offset > length || size > length - offset) return KOVAR_KVIEW_MODULE_REJECTED;
        const KovarKviewSection section = {bytes + offset, size, u32(entry + 12)};
        switch (u32(entry)) {
            case 0x50525453: module.strings = section; break;   /* STRP */
            case 0x4c595453: module.styles = section; break;    /* STYL */
            case 0x504d4946: module.fields = section; break;    /* FIMP */
            case 0x504d4943: module.callbacks = section; break; /* CIMP */
            case 0x444c4843: module.children = section; break;  /* CHLD */
            case 0x474f5250: module.programs = section; break;  /* PROG */
            default: break; /* Optional sections validated by the host verifier. */
        }
    }
    if (!module.strings.bytes || !module.styles.bytes || !module.fields.bytes ||
        !module.callbacks.bytes || !module.children.bytes || !module.programs.count)
        return KOVAR_KVIEW_MODULE_REJECTED;

    module.mode = mode;
    *out = module;
    return KOVAR_KVIEW_OK;
}

KovarKviewStatus kovar_kview_prepare_native(KovarKviewModule* out, const uint8_t* bytes,
                                        size_t length, KovarKviewVerify verify, void* context) {
    if (!out) return KOVAR_KVIEW_INVALID_ARGUMENT;
    *out = (KovarKviewModule){0};
    if (!bytes || !verify) return KOVAR_KVIEW_INVALID_ARGUMENT;
    return prepare(out, bytes, length, MODE_NATIVE, verify, context);
}

KovarKviewStatus kovar_kview_prepare_package(KovarKviewModule* out, const uint8_t* bytes,
                                         size_t length, const KovarViewTrustedRoot* roots,
                                         size_t root_count, KovarKviewVerify verify, void* context,
                                         KovarViewPackageStatus* package_status) {
    if (!out) return KOVAR_KVIEW_INVALID_ARGUMENT;
    *out = (KovarKviewModule){0};
    if (!verify) return KOVAR_KVIEW_INVALID_ARGUMENT;
    KovarViewPackage package;
    const KovarViewPackageStatus status = kovar_kviewpkg_verify(bytes, length, roots, root_count,
                                                             &package);
    if (package_status) *package_status = status;
    if (status != KOVAR_VPKG_OK) return KOVAR_KVIEW_PACKAGE_REJECTED;
    return prepare(out, package.payload, package.payload_len, MODE_PACKAGE, verify, context);
}

enum {
    OPEN_NODE = 0x01, CLOSE_NODE, SET_LITERAL_PROPERTY, SET_PLATFORM_PROPERTY,
    WRITE_PROPERTY, BIND_EVENT, WHEN, EACH, INVOKE_CHILD,
    PUSH_LITERAL = 0x10, READ_FIELD, READ_SIGNAL, DISPATCH_THUNK,
    ADD, SUBTRACT, MULTIPLY, DIVIDE, EQUAL, LESS, NOT, AND, OR, TO_STRING, CONCAT,
};

enum { TEXT_PROPERTY = 9, STACK_LIMIT = 1024 };
_Static_assert(sizeof(kovar_str_t) == 24 && offsetof(kovar_str_t, u.sso.meta) == 23 &&
               offsetof(kovar_str_t, u.view.len) == 16, "KVW1 German String ABI");
_Static_assert(sizeof(float) == 4 && sizeof(double) == 8 &&
               FLT_RADIX == 2 && FLT_MANT_DIG == 24 && DBL_MANT_DIG == 53, "KVW1 float ABI");

typedef struct {
    const uint8_t* start;
    const uint8_t* end;
} Program;

typedef struct Activation {
    struct Activation* parent;
    KovarKviewBinding binding;
    Program program;
    const uint8_t* pc;
    const KovarKviewScope* scope;
    const KovarKviewScope** keys;
    size_t key_mask;
    uint32_t ordinal;
    uint32_t count;
    uint32_t slot;
} Activation;

typedef struct {
    const KovarKviewHost* host;
    KovarViewBudget* budget;
    uint64_t generation;
    uint8_t* arena;
    size_t capacity, front, back;
    KovarKviewOp* ops;
    size_t op_count;
    KovarKviewStats stats;
    KovarKviewValue* values;
    size_t value_count, value_capacity;
    size_t* nodes;
    size_t node_depth, node_capacity;
    Activation* active;
    Activation* free_activation;
    size_t call_depth;
} Vm;

static uint64_t u64(const uint8_t* p) {
    return (uint64_t)u32(p) | (uint64_t)u32(p + 4) << 32;
}

static KovarKviewStatus charge(Vm* vm, uint64_t steps) {
    if (vm->budget) {
        const KovarViewBudgetStatus status = kovar_view_budget_charge_steps(vm->budget, steps);
        if (status != KOVAR_VBUDGET_OK) return (KovarKviewStatus)status;
    }
    vm->stats.steps_executed += steps;
    return KOVAR_KVIEW_OK;
}

static KovarKviewStatus enter_depth(Vm* vm) {
    return vm->budget ? (KovarKviewStatus)kovar_view_budget_enter_depth(vm->budget) : KOVAR_KVIEW_OK;
}

static void leave_depth(Vm* vm) {
    if (vm->budget) (void)kovar_view_budget_leave_depth(vm->budget);
}

/* Grow ops upward and strings, identity paths and scratch downward. */
static void* arena_alloc(Vm* vm, size_t size, size_t align) {
    if (size > vm->back - vm->front) return NULL;
    const size_t start = vm->back - size;
    const size_t padding = (uintptr_t)(vm->arena + start) % align;
    if (padding > start - vm->front) return NULL;
    vm->back = start - padding;
    return vm->arena + vm->back;
}

static KovarKviewStatus emit(Vm* vm, KovarKviewOp op) {
    if (sizeof(op) > vm->back - vm->front) return KOVAR_KVIEW_ARENA_FULL;
    vm->ops[vm->op_count++] = op;
    vm->front += sizeof(op);
    return KOVAR_KVIEW_OK;
}

static void* grow_stack(Vm* vm, const void* old, size_t* capacity, size_t width, size_t align) {
    const size_t next = *capacity * 2;
    void* storage = arena_alloc(vm, next * width, align);
    if (!storage) return NULL;
    memcpy(storage, old, *capacity * width);
    *capacity = next;
    return storage;
}

static KovarKviewStatus copy_text(Vm* vm, KovarKviewText* text) {
    if (text->length == SIZE_MAX) return KOVAR_KVIEW_ARENA_FULL;
    const KovarKviewStatus status = charge(vm, text->length / 64);
    if (status != KOVAR_KVIEW_OK) return status;
    char* copy = arena_alloc(vm, text->length + 1, 1);
    if (!copy) return KOVAR_KVIEW_ARENA_FULL;
    if (text->length) memcpy(copy, text->data, text->length);
    copy[text->length] = '\0';
    text->data = copy;
    return KOVAR_KVIEW_OK;
}

static unsigned codec_width(KovarKviewCodec codec) {
    switch (codec) {
        case KOVAR_KVIEW_BOOL: return 1;
        case KOVAR_KVIEW_I32: case KOVAR_KVIEW_U32: case KOVAR_KVIEW_F32:
        case KOVAR_KVIEW_ENUM_TAG: return 4;
        case KOVAR_KVIEW_I64: case KOVAR_KVIEW_U64: case KOVAR_KVIEW_F64:
        case KOVAR_KVIEW_SIGNAL_HANDLE: return 8;
        case KOVAR_KVIEW_STRING: return sizeof(kovar_str_t);
        default: return 0;
    }
}

static bool valid_value(KovarKviewValue value, KovarKviewCodec codec) {
    if (value.codec != codec) return false;
    const unsigned width = codec_width(codec);
    if (codec == KOVAR_KVIEW_STRING) return value.text.data || !value.text.length;
    if (codec == KOVAR_KVIEW_BOOL) return value.bits <= 1;
    if (width == 4) return value.bits <= UINT32_MAX;
    return width == 8;
}

static KovarKviewStatus push(Vm* vm, KovarKviewValue value) {
    if (vm->value_count == STACK_LIMIT) return KOVAR_KVIEW_BINDING_ERROR;
    if (vm->value_count == vm->value_capacity) {
        void* storage = grow_stack(vm, vm->values, &vm->value_capacity, sizeof(*vm->values),
                                   _Alignof(KovarKviewValue));
        if (!storage) return KOVAR_KVIEW_ARENA_FULL;
        vm->values = storage;
    }
    vm->values[vm->value_count++] = value;
    return KOVAR_KVIEW_OK;
}

static KovarKviewLocation location(const Vm* vm) {
    return vm->ops[vm->nodes[vm->node_depth - 1]].location;
}

/* STRP and STYL are variable-size sequences in v1.0. */
static KovarKviewStatus pool_record(Vm* vm, KovarKviewSection pool, uint64_t index,
                                   size_t width, const uint8_t** out) {
    if (index >= pool.count) return KOVAR_KVIEW_MODULE_REJECTED;
    const KovarKviewStatus status = charge(vm, index);
    if (status != KOVAR_KVIEW_OK) return status;
    const uint8_t* p = pool.bytes;
    for (uint64_t i = 0; i < index; ++i) p += 4 + (size_t)u32(p) * width;
    *out = p;
    return KOVAR_KVIEW_OK;
}

static KovarKviewStatus literal(Vm* vm, const uint8_t* p, KovarKviewValue* out) {
    *out = (KovarKviewValue){.codec = (KovarKviewCodec)u16(p), .bits = u64(p + 4)};
    if (out->codec != KOVAR_KVIEW_STRING) return KOVAR_KVIEW_OK;
    const uint8_t* string;
    const KovarKviewStatus status = pool_record(vm, vm->active->binding.module->strings,
                                              out->bits, 1, &string);
    if (status != KOVAR_KVIEW_OK) return status;
    out->bits = 0;
    out->text = (KovarKviewText){(const char*)string + 4, u32(string)};
    return KOVAR_KVIEW_OK;
}

static bool read_native(const KovarKviewBinding* binding, uint64_t owner_type_id,
                        uint32_t offset, uint32_t width, KovarKviewValue* out) {
    if (!binding->owner || binding->owner_type_id != owner_type_id ||
        width != codec_width(out->codec) || offset > binding->owner_size ||
        width > binding->owner_size - offset) return false;
    const uint8_t* p = (const uint8_t*)binding->owner + offset;
    switch (width) {
        case 1:
            out->bits = *p;
            break;
        case 4: {
            uint32_t bits;
            memcpy(&bits, p, sizeof(bits));
            out->bits = bits;
            break;
        }
        case 8:
            memcpy(&out->bits, p, sizeof(out->bits));
            break;
        case sizeof(kovar_str_t): {
            const uint8_t meta = p[offsetof(kovar_str_t, u.sso.meta)];
            const unsigned tag = meta & KOVAR_STR_TAG_MASK;
            if (tag == KOVAR_STR_TAG_SSO) {
                if (meta > KOVAR_STR_INLINE_CAP) return false;
                out->text = (KovarKviewText){(const char*)p, meta};
            } else {
                if (tag != KOVAR_STR_TAG_STATIC && tag != KOVAR_STR_TAG_ISLAND) return false;
                const uint8_t* data;
                uint32_t length;
                memcpy(&data, p + offsetof(kovar_str_t, u.view.ptr), sizeof(data));
                memcpy(&length, p + offsetof(kovar_str_t, u.view.len), sizeof(length));
                out->text = (KovarKviewText){(const char*)data, length};
            }
            break;
        }
        default: return false;
    }
    return true;
}

static KovarKviewStatus field_read(Vm* vm, uint32_t index, bool signal) {
    const KovarKviewBinding* binding = &vm->active->binding;
    const uint8_t* field = binding->module->fields.bytes + (size_t)index * IMPORT_SIZE;
    const uint64_t owner_type_id = u64(field);
    const uint32_t field_id = u32(field + 8);
    const KovarKviewCodec codec = (KovarKviewCodec)u16(field + 12);
    KovarKviewValue value = {.codec = codec};

    bool read;
    if (binding->module->mode == MODE_PACKAGE) {
        read = vm->host->read_slot &&
               vm->host->read_slot(vm->host->context, location(vm), owner_type_id, field_id,
                                   codec, &value);
    } else {
        read = read_native(binding, owner_type_id, u32(field + 16), u32(field + 20), &value);
    }
    if (!read || !valid_value(value, codec)) return KOVAR_KVIEW_BINDING_ERROR;
    if (signal) {
        const uint64_t handle = value.bits;
        value = (KovarKviewValue){0};
        if (!vm->host->read_signal ||
            !vm->host->read_signal(vm->host->context, location(vm), owner_type_id, field_id,
                                   handle, &value) ||
            value.codec == KOVAR_KVIEW_SIGNAL_HANDLE || !valid_value(value, value.codec))
            return KOVAR_KVIEW_BINDING_ERROR;
    }
    return push(vm, value);
}

static bool resolve_callback(const KovarKviewHost* host, uint64_t id, uint64_t signature,
                             KovarKviewCallbackRole role, bool sandbox, KovarKviewCallback* out) {
    *out = (KovarKviewCallback){0};
    return host->resolve_callback && host->resolve_callback(host->context, id, signature, role, out) &&
           out->invoke && out->parameter_count <= STACK_LIMIT &&
           (!out->parameter_count || out->parameters) && (!sandbox || out->package_callable);
}

static bool valid_args(const KovarKviewCallback* callback, const KovarKviewValue* args, size_t count) {
    if (count != callback->parameter_count || (count && !args)) return false;
    for (size_t i = 0; i < count; ++i) {
        if (!valid_value(args[i], callback->parameters[i])) return false;
    }
    return true;
}

static KovarKviewStatus thunk(Vm* vm, const uint8_t* record) {
    const bool sandbox = vm->active->binding.module->mode == MODE_PACKAGE;
    KovarKviewCallback callback;
    if (vm->host->generation != vm->generation) return KOVAR_KVIEW_STALE_EVENT;
    if (!resolve_callback(vm->host, u64(record), u64(record + 8),
                          (KovarKviewCallbackRole)record[16], sandbox, &callback) ||
        callback.parameter_count > vm->value_count)
        return KOVAR_KVIEW_BINDING_ERROR;

    const size_t base = vm->value_count - callback.parameter_count;
    const KovarKviewValue* args = vm->values + base;
    KovarKviewValue result = {0};
    if (!valid_args(&callback, args, callback.parameter_count)) return KOVAR_KVIEW_BINDING_ERROR;
    if (vm->host->generation != vm->generation) return KOVAR_KVIEW_STALE_EVENT;
    if (!callback.invoke(vm->host->context, location(vm), args, callback.parameter_count,
                         callback.result_codec ? &result : NULL))
        return KOVAR_KVIEW_BINDING_ERROR;
    vm->value_count = base;
    if (!callback.result_codec) return KOVAR_KVIEW_OK;
    if (!valid_value(result, callback.result_codec)) return KOVAR_KVIEW_BINDING_ERROR;
    if (result.codec == KOVAR_KVIEW_STRING) {
        const KovarKviewStatus status = copy_text(vm, &result.text);
        if (status != KOVAR_KVIEW_OK) return status;
    }
    return push(vm, result);
}

static int64_t signed_value(KovarKviewValue value) {
    if (value.codec == KOVAR_KVIEW_I32) {
        const uint32_t bits = (uint32_t)value.bits;
        int32_t result;
        memcpy(&result, &bits, sizeof(result));
        return result;
    }
    int64_t result;
    memcpy(&result, &value.bits, sizeof(result));
    return result;
}

static KovarKviewStatus signed_math(unsigned opcode, KovarKviewValue* lhs, KovarKviewValue rhs) {
    const int64_t a = signed_value(*lhs), b = signed_value(rhs);
    const bool narrow = lhs->codec == KOVAR_KVIEW_I32;
    const int64_t min = narrow ? INT32_MIN : INT64_MIN;
    const int64_t max = narrow ? INT32_MAX : INT64_MAX;
    int64_t result;
    switch (opcode) {
        case ADD:
            if (b > 0 ? a > max - b : a < min - b) return KOVAR_KVIEW_ARITHMETIC_ERROR;
            result = a + b;
            break;
        case SUBTRACT:
            if (b > 0 ? a < min + b : a > max + b) return KOVAR_KVIEW_ARITHMETIC_ERROR;
            result = a - b;
            break;
        case MULTIPLY:
            if (a > 0 ? (b > max / a || b < min / a) :
                a < 0 && (b > 0 ? a < min / b : b < max / a))
                return KOVAR_KVIEW_ARITHMETIC_ERROR;
            result = a * b;
            break;
        case DIVIDE:
            if (!b || (a == min && b == -1)) return KOVAR_KVIEW_ARITHMETIC_ERROR;
            result = a / b;
            break;
        case LESS:
            *lhs = (KovarKviewValue){.codec = KOVAR_KVIEW_BOOL, .bits = a < b};
            return KOVAR_KVIEW_OK;
        default: return KOVAR_KVIEW_BINDING_ERROR;
    }
    lhs->bits = narrow ? (uint32_t)result : (uint64_t)result;
    return KOVAR_KVIEW_OK;
}

static KovarKviewStatus unsigned_math(unsigned opcode, KovarKviewValue* lhs, KovarKviewValue rhs) {
    const uint64_t a = lhs->bits, b = rhs.bits;
    const uint64_t max = lhs->codec == KOVAR_KVIEW_U32 ? UINT32_MAX : UINT64_MAX;
    switch (opcode) {
        case ADD:
            if (a > max - b) return KOVAR_KVIEW_ARITHMETIC_ERROR;
            lhs->bits = a + b;
            break;
        case SUBTRACT:
            if (a < b) return KOVAR_KVIEW_ARITHMETIC_ERROR;
            lhs->bits = a - b;
            break;
        case MULTIPLY:
            if (b && a > max / b) return KOVAR_KVIEW_ARITHMETIC_ERROR;
            lhs->bits = a * b;
            break;
        case DIVIDE:
            if (!b) return KOVAR_KVIEW_ARITHMETIC_ERROR;
            lhs->bits = a / b;
            break;
        case LESS:
            *lhs = (KovarKviewValue){.codec = KOVAR_KVIEW_BOOL, .bits = a < b};
            break;
        default: return KOVAR_KVIEW_BINDING_ERROR;
    }
    return KOVAR_KVIEW_OK;
}

/* Keep each operation in its declared precision and canonicalize NaNs. */
#define DEFINE_FLOAT_MATH(name, Float, Bits, nan_bits)                                      \
    static void name(unsigned opcode, KovarKviewValue* lhs, KovarKviewValue rhs) {          \
        Bits a_bits = (Bits)lhs->bits, b_bits = (Bits)rhs.bits;                            \
        Float a, b, result;                                                              \
        memcpy(&a, &a_bits, sizeof(a));                                                   \
        memcpy(&b, &b_bits, sizeof(b));                                                   \
        switch (opcode) {                                                                \
            case ADD: result = a + b; break;                                              \
            case SUBTRACT: result = a - b; break;                                         \
            case MULTIPLY: result = a * b; break;                                         \
            case DIVIDE:                                                                \
                if (b == 0) {                                                           \
                    result = (a == 0 || isnan(a)) ? (Float)NAN :                          \
                             (!!signbit(a) != !!signbit(b) ? -(Float)INFINITY : (Float)INFINITY); \
                } else {                                                                \
                    result = a / b;                                                     \
                }                                                                       \
                break;                                                                  \
            default:                                                                    \
                *lhs = (KovarKviewValue){.codec = KOVAR_KVIEW_BOOL,                         \
                    .bits = opcode == EQUAL ? a == b : a < b};                           \
                return;                                                                 \
        }                                                                               \
        memcpy(&a_bits, &result, sizeof(a_bits));                                         \
        lhs->bits = isnan(result) ? (nan_bits) : a_bits;                                  \
    }

DEFINE_FLOAT_MATH(float32_math, float, uint32_t, UINT32_C(0x7fc00000))
DEFINE_FLOAT_MATH(float64_math, double, uint64_t, UINT64_C(0x7ff8000000000000))
#undef DEFINE_FLOAT_MATH

static size_t decimal(char* dest, uint64_t value) {
    char reversed[20];
    size_t length = 0;
    do {
        reversed[length++] = (char)('0' + value % 10);
        value /= 10;
    } while (value);
    for (size_t i = 0; i < length; ++i) dest[i] = reversed[length - i - 1];
    return length;
}

static size_t float_text(char* dest, KovarKviewValue value) {
    const bool narrow = value.codec == KOVAR_KVIEW_F32;
    const unsigned mantissa = narrow ? 23 : 52;
    const unsigned exponent_max = narrow ? 255 : 2047;
    const unsigned exponent = (unsigned)(value.bits >> mantissa) & exponent_max;
    const uint64_t fraction = value.bits & ((UINT64_C(1) << mantissa) - 1);
    const bool negative = (value.bits >> (narrow ? 31 : 63)) != 0;
    char* p = dest;
    if (exponent == exponent_max && fraction) {
        memcpy(p, "nan", 3);
        return 3;
    }
    if (negative) *p++ = '-';
    if (exponent == exponent_max) {
        memcpy(p, "inf", 3);
        return (size_t)(p - dest) + 3;
    }
    *p++ = '0';
    *p++ = 'x';
    *p++ = exponent ? '1' : '0';
    if (fraction) {
        const char hex[] = "0123456789abcdef";
        const unsigned digits = (mantissa + 3) / 4;
        const uint64_t aligned = fraction << (digits * 4 - mantissa);
        *p++ = '.';
        for (unsigned shift = digits * 4; shift != 0;) {
            shift -= 4;
            *p++ = hex[(aligned >> shift) & 15];
        }
        while (p[-1] == '0') --p;
    }
    const int power = (!exponent && !fraction) ? 0 :
        (int)(exponent ? exponent : 1) - (int)(exponent_max / 2);
    *p++ = 'p';
    *p++ = power < 0 ? '-' : '+';
    return (size_t)(p - dest) + decimal(p, (uint64_t)(power < 0 ? -power : power));
}

static KovarKviewStatus stringify(Vm* vm, KovarKviewValue* value) {
    char buffer[32];
    size_t length;
    switch (value->codec) {
        case KOVAR_KVIEW_STRING: return KOVAR_KVIEW_OK;
        case KOVAR_KVIEW_BOOL:
            value->text = value->bits ? (KovarKviewText){"true", 4} : (KovarKviewText){"false", 5};
            value->codec = KOVAR_KVIEW_STRING;
            value->bits = 0;
            return KOVAR_KVIEW_OK;
        case KOVAR_KVIEW_I32: case KOVAR_KVIEW_I64: {
            const int64_t number = signed_value(*value);
            length = 0;
            if (number < 0) buffer[length++] = '-';
            length += decimal(buffer + length, number < 0 ? 0 - (uint64_t)number : (uint64_t)number);
            break;
        }
        case KOVAR_KVIEW_U32: case KOVAR_KVIEW_U64: case KOVAR_KVIEW_ENUM_TAG:
            length = decimal(buffer, value->bits);
            break;
        case KOVAR_KVIEW_F32: case KOVAR_KVIEW_F64:
            length = float_text(buffer, *value);
            break;
        default: return KOVAR_KVIEW_BINDING_ERROR;
    }
    KovarKviewText text = {buffer, length};
    const KovarKviewStatus status = copy_text(vm, &text);
    if (status == KOVAR_KVIEW_OK) *value = (KovarKviewValue){.codec = KOVAR_KVIEW_STRING, .text = text};
    return status;
}

static KovarKviewStatus concatenate(Vm* vm, KovarKviewValue* lhs, KovarKviewValue rhs) {
    if (lhs->codec != KOVAR_KVIEW_STRING) return KOVAR_KVIEW_BINDING_ERROR;
    const size_t left = lhs->text.length, right = rhs.text.length;
    if (left == SIZE_MAX || right > SIZE_MAX - left - 1) return KOVAR_KVIEW_ARENA_FULL;
    const KovarKviewStatus status = charge(vm, (left + right) / 64);
    if (status != KOVAR_KVIEW_OK) return status;
    char* text = arena_alloc(vm, left + right + 1, 1);
    if (!text) return KOVAR_KVIEW_ARENA_FULL;
    if (left) memcpy(text, lhs->text.data, left);
    if (right) memcpy(text + left, rhs.text.data, right);
    text[left + right] = '\0';
    lhs->text = (KovarKviewText){text, left + right};
    return KOVAR_KVIEW_OK;
}

static KovarKviewStatus expression(Vm* vm, unsigned opcode, const uint8_t* p) {
    switch (opcode) {
        case PUSH_LITERAL: {
            KovarKviewValue value;
            const KovarKviewStatus status = literal(vm, p, &value);
            return status == KOVAR_KVIEW_OK ? push(vm, value) : status;
        }
        case READ_FIELD: case READ_SIGNAL:
            return field_read(vm, u32(p), opcode == READ_SIGNAL);
        case DISPATCH_THUNK:
            return thunk(vm, vm->active->binding.module->callbacks.bytes +
                          (size_t)u32(p) * IMPORT_SIZE);
        default: break;
    }

    if (!vm->value_count) return KOVAR_KVIEW_BINDING_ERROR;
    KovarKviewValue* lhs = &vm->values[vm->value_count - 1];
    if (opcode == TO_STRING) return stringify(vm, lhs);
    if (opcode == NOT) {
        if (lhs->codec != KOVAR_KVIEW_BOOL) return KOVAR_KVIEW_BINDING_ERROR;
        lhs->bits = !lhs->bits;
        return KOVAR_KVIEW_OK;
    }

    if (vm->value_count < 2) return KOVAR_KVIEW_BINDING_ERROR;
    const KovarKviewValue rhs = *lhs--;
    --vm->value_count;
    if (lhs->codec != rhs.codec) return KOVAR_KVIEW_BINDING_ERROR;
    if (opcode == CONCAT) return concatenate(vm, lhs, rhs);
    if (opcode == AND || opcode == OR) {
        if (lhs->codec != KOVAR_KVIEW_BOOL) return KOVAR_KVIEW_BINDING_ERROR;
        lhs->bits = opcode == AND ? (lhs->bits && rhs.bits) : (lhs->bits || rhs.bits);
    } else if (lhs->codec == KOVAR_KVIEW_F32) {
        float32_math(opcode, lhs, rhs);
    } else if (lhs->codec == KOVAR_KVIEW_F64) {
        float64_math(opcode, lhs, rhs);
    } else if (opcode == EQUAL) {
        bool equal = lhs->bits == rhs.bits;
        if (lhs->codec == KOVAR_KVIEW_STRING) {
            const size_t length = lhs->text.length;
            equal = length == rhs.text.length;
            if (equal && length) {
                const KovarKviewStatus status = charge(vm, length / 64);
                if (status != KOVAR_KVIEW_OK) return status;
                equal = memcmp(lhs->text.data, rhs.text.data, length) == 0;
            }
        }
        *lhs = (KovarKviewValue){.codec = KOVAR_KVIEW_BOOL, .bits = equal};
    } else if (lhs->codec == KOVAR_KVIEW_I32 || lhs->codec == KOVAR_KVIEW_I64) {
        return signed_math(opcode, lhs, rhs);
    } else if (lhs->codec == KOVAR_KVIEW_U32 || lhs->codec == KOVAR_KVIEW_U64) {
        return unsigned_math(opcode, lhs, rhs);
    } else {
        return KOVAR_KVIEW_BINDING_ERROR;
    }
    return KOVAR_KVIEW_OK;
}

static KovarKviewStatus property(Vm* vm, uint16_t id, uint8_t tier, KovarKviewValue value) {
    const KovarKviewOp* node = &vm->ops[vm->nodes[vm->node_depth - 1]];
    if (value.codec == KOVAR_KVIEW_STRING) {
        value.bits = 0;
        KovarKviewStatus status = copy_text(vm, &value.text);
        if (status != KOVAR_KVIEW_OK) return status;
        if (vm->active->binding.module->mode == MODE_PACKAGE &&
            ((node->primitive == KOVAR_KVIEW_IMAGE && id == TEXT_PROPERTY) ||
             (vm->host->is_url_property &&
              vm->host->is_url_property(vm->host->context, (KovarKviewPrimitive)node->primitive, id)))) {
            if (memchr(value.text.data, 0, value.text.length)) return KOVAR_KVIEW_EGRESS_DENIED;
            status = (KovarKviewStatus)kovar_view_sandbox_check_egress(vm->budget, value.text.data);
            if (status != KOVAR_KVIEW_OK) return status;
        }
    } else {
        value.text = (KovarKviewText){0};
    }
    KovarKviewOp op = *node;
    op.kind = id == TEXT_PROPERTY ? KOVAR_KVIEW_SET_TEXT : KOVAR_KVIEW_SET_PROP;
    op.property_id = id;
    op.dirty_tier = tier;
    op.data.value = value;
    return emit(vm, op);
}

static KovarKviewStatus literal_property(Vm* vm, const uint8_t* p) {
    KovarKviewValue value;
    const KovarKviewStatus status = literal(vm, p + 4, &value);
    return status == KOVAR_KVIEW_OK ? property(vm, u16(p), p[2], value) : status;
}

static KovarKviewStatus open_node(Vm* vm, const uint8_t* p) {
    KovarKviewStatus status = enter_depth(vm);
    if (status != KOVAR_KVIEW_OK) return status;
    if (vm->node_depth == STACK_LIMIT) return KOVAR_KVIEW_DEPTH_LIMIT;
    if (vm->budget) {
        status = (KovarKviewStatus)kovar_view_budget_alloc_node(vm->budget);
        if (status != KOVAR_KVIEW_OK) return status;
    }
    if (vm->stats.nodes_emitted == UINT32_MAX) return KOVAR_KVIEW_NODE_LIMIT;
    if (vm->node_depth == vm->node_capacity) {
        void* storage = grow_stack(vm, vm->nodes, &vm->node_capacity, sizeof(*vm->nodes),
                                   _Alignof(size_t));
        if (!storage) return KOVAR_KVIEW_ARENA_FULL;
        vm->nodes = storage;
    }

    const KovarKviewOp op = {
        .location = {vm->active->scope, u32(p + 3)},
        .kind = KOVAR_KVIEW_CREATE_NODE,
        .primitive = p[0],
        .dirty_tier = p[1],
        .boundary_flags = p[2],
    };
    vm->nodes[vm->node_depth++] = vm->op_count;
    status = emit(vm, op);
    if (status != KOVAR_KVIEW_OK) return status;
    ++vm->stats.nodes_emitted;
    const uint32_t style = u32(p + 7);
    if (style == UINT32_MAX) return KOVAR_KVIEW_OK;

    const uint8_t* record;
    status = pool_record(vm, vm->active->binding.module->styles, style, 16, &record);
    if (status != KOVAR_KVIEW_OK) return status;
    const uint32_t count = u32(record);
    for (uint32_t i = 0; i < count; ++i) {
        status = charge(vm, 1);
        if (status != KOVAR_KVIEW_OK) return status;
        status = literal_property(vm, record + 4 + i * 16);
        if (status != KOVAR_KVIEW_OK) return status;
    }
    return KOVAR_KVIEW_OK;
}

static KovarKviewStatus bind_event(Vm* vm, const uint8_t* p) {
    const KovarKviewModule* module = vm->active->binding.module;
    const uint8_t* record = module->callbacks.bytes + (size_t)u32(p + 4) * IMPORT_SIZE;
    KovarKviewOp op = vm->ops[vm->nodes[vm->node_depth - 1]];
    op.kind = KOVAR_KVIEW_BIND_EVENT;
    op.data.event = (KovarKviewEvent){
        .callback_id = u64(record),
        .signature_id = u64(record + 8),
        .generation = vm->generation,
        .event_id = u32(p),
        .sandboxed = module->mode == MODE_PACKAGE,
    };
    KovarKviewCallback callback;
    if (!resolve_callback(vm->host, op.data.event.callback_id, op.data.event.signature_id,
                          KOVAR_KVIEW_EVENT_VOID, op.data.event.sandboxed, &callback) ||
        callback.result_codec)
        return KOVAR_KVIEW_BINDING_ERROR;
    return emit(vm, op);
}

static Program program_at(KovarKviewSection programs, const uint8_t* entry) {
    const uint8_t* start = programs.bytes + u32(entry + 4);
    return (Program){start, start + u32(entry + 8)};
}

static KovarKviewStatus find_program(Vm* vm, KovarKviewSection programs, uint32_t id, Program* out) {
    const uint8_t* entry = programs.bytes;
    for (uint32_t i = 0; i < programs.count; ++i, entry += PROGRAM_ENTRY_SIZE) {
        if (u32(entry) == id) {
            *out = program_at(programs, entry);
            return KOVAR_KVIEW_OK;
        }
        const KovarKviewStatus status = charge(vm, 1);
        if (status != KOVAR_KVIEW_OK) return status;
    }
    return KOVAR_KVIEW_MODULE_REJECTED;
}

static KovarKviewStatus assign_scope(Vm* vm, KovarKviewScopeKind kind, uint64_t key,
                                     const KovarKviewScope** out) {
    Activation* active = vm->active;
    KovarKviewScope* scope = arena_alloc(vm, sizeof(*scope), _Alignof(KovarKviewScope));
    if (!scope) return KOVAR_KVIEW_ARENA_FULL;
    *scope = (KovarKviewScope){active->parent->scope, key, active->slot, kind};
    *out = scope;
    return KOVAR_KVIEW_OK;
}

static KovarKviewStatus key_slot(Vm* vm, const KovarKviewScope** keys, size_t mask,
                                uint64_t key, size_t* out) {
    /* Mix both halves of the key before masking, then probe linearly. */
    uint64_t hash = key;
    hash = (hash ^ (hash >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    hash = (hash ^ (hash >> 27)) * UINT64_C(0x94d049bb133111eb);
    size_t i = (size_t)(hash ^ (hash >> 31)) & mask;
    while (keys[i]) {
        const KovarKviewStatus status = charge(vm, 1);
        if (status != KOVAR_KVIEW_OK) return status;
        if (keys[i]->key == key) return KOVAR_KVIEW_DUPLICATE_KEY;
        i = (i + 1) & mask;
    }
    *out = i;
    return KOVAR_KVIEW_OK;
}

static KovarKviewStatus grow_keys(Vm* vm, Activation* active, size_t old_capacity) {
    if (old_capacity > SIZE_MAX / 2 / sizeof(*active->keys)) return KOVAR_KVIEW_ARENA_FULL;
    const size_t capacity = old_capacity ? old_capacity * 2 : 2;
    KovarKviewStatus status = charge(vm, old_capacity);
    if (status != KOVAR_KVIEW_OK) return status;
    const KovarKviewScope** keys = arena_alloc(vm, capacity * sizeof(*keys),
                                              _Alignof(const KovarKviewScope*));
    if (!keys) return KOVAR_KVIEW_ARENA_FULL;
    for (size_t i = 0; i < capacity; ++i) keys[i] = NULL;
    for (size_t i = 0; i < old_capacity; ++i) {
        const KovarKviewScope* scope = active->keys[i];
        if (!scope) continue;
        size_t slot;
        status = key_slot(vm, keys, capacity - 1, scope->key, &slot);
        if (status != KOVAR_KVIEW_OK) return status;
        keys[slot] = scope;
    }
    active->keys = keys;
    active->key_mask = capacity - 1;
    return KOVAR_KVIEW_OK;
}

static KovarKviewStatus each_iteration(Vm* vm) {
    Activation* active = vm->active;
    KovarKviewStatus status = charge(vm, 1);
    if (status != KOVAR_KVIEW_OK) return status;
    uint64_t key = active->ordinal;
    if (!vm->host->each_key)
        return assign_scope(vm, KOVAR_KVIEW_EACH_SCOPE, key, &active->scope);

    const KovarKviewLocation each = {active->parent->scope, active->slot};
    if (!vm->host->each_key(vm->host->context, each, active->ordinal, &key))
        return KOVAR_KVIEW_BINDING_ERROR;
    const size_t capacity = active->keys ? active->key_mask + 1 : 0;
    if (active->ordinal >= capacity / 2) {
        status = grow_keys(vm, active, capacity);
        if (status != KOVAR_KVIEW_OK) return status;
    }
    size_t i;
    status = key_slot(vm, active->keys, active->key_mask, key, &i);
    if (status != KOVAR_KVIEW_OK) return status;
    status = assign_scope(vm, KOVAR_KVIEW_EACH_SCOPE, key, &active->scope);
    if (status == KOVAR_KVIEW_OK) active->keys[i] = active->scope;
    return status;
}

static KovarKviewStatus push_call(Vm* vm, KovarKviewBinding binding, Program program, uint32_t slot,
                                 KovarKviewScopeKind kind, uint64_t key, uint32_t count) {
    KovarKviewStatus status = enter_depth(vm);
    if (status != KOVAR_KVIEW_OK) return status;
    if (vm->call_depth == STACK_LIMIT) return KOVAR_KVIEW_DEPTH_LIMIT;

    Activation* active = vm->free_activation;
    if (active) {
        vm->free_activation = active->parent;
    } else {
        active = arena_alloc(vm, sizeof(*active), _Alignof(Activation));
        if (!active) return KOVAR_KVIEW_ARENA_FULL;
    }
    *active = (Activation){
        .parent = vm->active, .binding = binding, .program = program, .pc = program.start,
        .slot = slot, .count = count,
    };
    vm->active = active;
    ++vm->call_depth;
    if (kind != KOVAR_KVIEW_EACH_SCOPE) return assign_scope(vm, kind, key, &active->scope);

    return each_iteration(vm);
}

static KovarKviewStatus finish_call(Vm* vm) {
    Activation* active = vm->active;
    leave_depth(vm);
    if (active->count && ++active->ordinal < active->count) {
        const KovarKviewStatus status = enter_depth(vm);
        if (status != KOVAR_KVIEW_OK) return status;
        active->pc = active->program.start;
        return each_iteration(vm);
    }
    vm->active = active->parent;
    active->parent = vm->free_activation;
    vm->free_activation = active;
    --vm->call_depth;
    return KOVAR_KVIEW_OK;
}

static KovarKviewStatus structure(Vm* vm, unsigned opcode, const uint8_t* p) {
    const KovarKviewBinding* binding = &vm->active->binding;
    const uint32_t slot = u32(p + 1);
    uint32_t target = u32(p + 5);
    if (opcode == INVOKE_CHILD) {
        const uint8_t* record = binding->module->children.bytes + (size_t)target * IMPORT_SIZE;
        const KovarKviewLocation call = {vm->active->scope, slot};
        const uint64_t id = u64(record);
        KovarKviewBinding child = {0};
        if (!vm->host->resolve_child ||
            !vm->host->resolve_child(vm->host->context, call, id, u64(record + 8), &child) ||
            !child.module || child.module->mode != binding->module->mode)
            return KOVAR_KVIEW_BINDING_ERROR;
        const KovarKviewSection programs = child.module->programs;
        return push_call(vm, child, program_at(programs, programs.bytes), slot,
                         KOVAR_KVIEW_CHILD_SCOPE, id, 0);
    }

    if (vm->value_count != 1) return KOVAR_KVIEW_BINDING_ERROR;
    const KovarKviewValue value = vm->values[--vm->value_count];
    uint32_t count = 0;
    KovarKviewScopeKind kind = KOVAR_KVIEW_WHEN_SCOPE;
    if (opcode == WHEN) {
        if (value.codec != KOVAR_KVIEW_BOOL) return KOVAR_KVIEW_BINDING_ERROR;
        if (!value.bits) target = u32(p + 9);
        if (target == UINT32_MAX) return KOVAR_KVIEW_OK;
    } else {
        if (value.codec != KOVAR_KVIEW_U32) return KOVAR_KVIEW_BINDING_ERROR;
        count = (uint32_t)value.bits;
        if (!count) return KOVAR_KVIEW_OK;
        kind = KOVAR_KVIEW_EACH_SCOPE;
    }
    Program program;
    const KovarKviewStatus status = find_program(vm, binding->module->programs, target, &program);
    if (status != KOVAR_KVIEW_OK) return status;
    if (count && !vm->host->each_key && program.start == program.end) {
        /* A positional empty template has no per-item output or hooks. */
        const KovarKviewStatus depth = enter_depth(vm);
        if (depth != KOVAR_KVIEW_OK) return depth;
        leave_depth(vm);
        return charge(vm, count);
    }
    return push_call(vm, *binding, program, slot, kind, target, count);
}

static KovarKviewStatus instruction(Vm* vm) {
    /* Widths exclude the opcode byte. Admission verifies operand semantics. */
    static const uint8_t widths[] = {
        [OPEN_NODE] = 11, [SET_LITERAL_PROPERTY] = 16, [SET_PLATFORM_PROPERTY] = 17,
        [WRITE_PROPERTY] = 5, [BIND_EVENT] = 8, [WHEN] = 13, [EACH] = 9, [INVOKE_CHILD] = 9,
        [PUSH_LITERAL] = 12, [READ_FIELD] = 4, [READ_SIGNAL] = 4, [DISPATCH_THUNK] = 4,
        [CONCAT] = 0,
    };
    Activation* active = vm->active;
    const unsigned opcode = *active->pc++;
    const uint8_t* p = active->pc;
    if (opcode >= sizeof(widths) || widths[opcode] > (size_t)(active->program.end - p))
        return KOVAR_KVIEW_MODULE_REJECTED;
    active->pc += widths[opcode];

    switch (opcode) {
        case OPEN_NODE: return open_node(vm, p);
        case CLOSE_NODE: {
            KovarKviewOp op = vm->ops[vm->nodes[--vm->node_depth]];
            op.kind = KOVAR_KVIEW_CLOSE_NODE;
            leave_depth(vm);
            return emit(vm, op);
        }
        case SET_LITERAL_PROPERTY: return literal_property(vm, p);
        case SET_PLATFORM_PROPERTY:
            return (vm->host->platform_mask & p[0]) ? literal_property(vm, p + 1) : KOVAR_KVIEW_OK;
        case WRITE_PROPERTY:
            if (vm->value_count != 1 || vm->values[0].codec != (KovarKviewCodec)u16(p + 3))
                return KOVAR_KVIEW_BINDING_ERROR;
            vm->value_count = 0;
            return property(vm, u16(p), p[2], vm->values[0]);
        case BIND_EVENT: return bind_event(vm, p);
        case WHEN: case EACH: case INVOKE_CHILD:
            return structure(vm, opcode, p);
        default:
            return opcode >= PUSH_LITERAL ? expression(vm, opcode, p) : KOVAR_KVIEW_MODULE_REJECTED;
    }
}

KovarKviewStatus kovar_kview_execute(const KovarKviewBinding* binding, const KovarKviewHost* host,
                                  KovarViewBudget* budget, void* arena, size_t arena_size,
                                  KovarKviewFrame* out) {
    if (!out) return KOVAR_KVIEW_INVALID_ARGUMENT;
    *out = (KovarKviewFrame){0};
    if (!binding || !binding->module || !host || !arena ||
        (binding->module->mode != MODE_NATIVE && binding->module->mode != MODE_PACKAGE) ||
        (binding->module->mode == MODE_PACKAGE && !budget))
        return KOVAR_KVIEW_INVALID_ARGUMENT;

    const size_t misalignment = (uintptr_t)arena % _Alignof(KovarKviewOp);
    const size_t padding = misalignment ? _Alignof(KovarKviewOp) - misalignment : 0;
    if (padding > arena_size) return KOVAR_KVIEW_ARENA_FULL;
    const KovarKviewSection programs = binding->module->programs;
    const Program program = program_at(programs, programs.bytes);
    Activation root = {.binding = *binding, .program = program, .pc = program.start};
    KovarKviewValue values[16];
    size_t nodes[16];
    KovarViewBudget pending;
    if (budget) {
        pending = *budget;
        pending.live_view_nodes = 0;
    }
    Vm vm = {
        .host = host, .budget = budget ? &pending : NULL, .generation = host->generation,
        .arena = arena, .capacity = arena_size, .front = padding, .back = arena_size,
        .ops = (KovarKviewOp*)((uint8_t*)arena + padding),
        .values = values, .value_capacity = sizeof(values) / sizeof(values[0]),
        .nodes = nodes, .node_capacity = sizeof(nodes) / sizeof(nodes[0]),
        .active = &root,
    };
    KovarKviewStatus status = KOVAR_KVIEW_OK;
    while (status == KOVAR_KVIEW_OK) {
        if (vm.active->pc == vm.active->program.end) {
            if (vm.active == &root) break;
            status = finish_call(&vm);
        } else {
            status = charge(&vm, 1);
            if (status == KOVAR_KVIEW_OK) status = instruction(&vm);
        }
    }

    if (status == KOVAR_KVIEW_OK && host->generation != vm.generation)
        status = KOVAR_KVIEW_STALE_EVENT;
    if (budget) {
        budget->event_steps_used = pending.event_steps_used;
        if (status == KOVAR_KVIEW_OK) budget->live_view_nodes = pending.live_view_nodes;
    }
    vm.stats.arena_bytes_used = vm.front + (vm.capacity - vm.back);
    out->stats = vm.stats;
    if (status == KOVAR_KVIEW_OK) {
        out->ops = vm.op_count ? vm.ops : NULL;
        out->op_count = vm.op_count;
    }
    return status;
}

KovarKviewStatus kovar_kview_dispatch_event(const KovarKviewHost* host, KovarViewBudget* budget,
                                         const KovarKviewOp* op,
                                         const KovarKviewValue* args, size_t arg_count) {
    if (!host || !op || op->kind != KOVAR_KVIEW_BIND_EVENT || (op->data.event.sandboxed && !budget))
        return KOVAR_KVIEW_INVALID_ARGUMENT;
    const KovarKviewEvent event = op->data.event;
    if (event.generation != host->generation) return KOVAR_KVIEW_STALE_EVENT;
    if (budget) {
        const KovarViewBudgetStatus status = kovar_view_budget_charge_steps(budget, 1);
        if (status != KOVAR_VBUDGET_OK) return (KovarKviewStatus)status;
    }
    KovarKviewCallback callback;
    if (!resolve_callback(host, event.callback_id, event.signature_id, KOVAR_KVIEW_EVENT_VOID,
                          event.sandboxed, &callback) ||
        callback.result_codec || !valid_args(&callback, args, arg_count))
        return KOVAR_KVIEW_BINDING_ERROR;
    if (event.generation != host->generation) return KOVAR_KVIEW_STALE_EVENT;
    return callback.invoke(host->context, op->location, args, arg_count, NULL)
               ? KOVAR_KVIEW_OK : KOVAR_KVIEW_BINDING_ERROR;
}
