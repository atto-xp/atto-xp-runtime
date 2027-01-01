/* atto_rt.h: runtime contract for C emitted by attoc-c.
 *
 * Generated code includes only this header. It needs nothing beyond C11
 * freestanding headers; I/O and process control live in atto_rt.c.
 *
 * Panic codes match the guest Wasm ABI (atto.browser.guest.v2):
 *   1 = integer overflow, 2 = division by zero, 3 = string and object memory full,
 *   6 = too many live recursive calls.
 *
 * Checked arithmetic has three forms with identical results:
 *   - ATTO_SOFT_I64 for freestanding targets without wide multiply/divide helpers;
 *   - compiler builtins on gcc and clang;
 *   - portable range checks elsewhere (tcc, CompCert), or when
 *     ATTO_PORTABLE_CHECKED is defined.
 */
#ifndef ATTO_RT_H
#define ATTO_RT_H

#include <stdint.h>
#include <stddef.h>

#define ATTO_PANIC_OVERFLOW 1
#define ATTO_PANIC_DIV_ZERO 2
#define ATTO_PANIC_HEAP 3
#define ATTO_PANIC_STACK 6

/* Live calls that can lead back to their caller, as in the guest Wasm. Each
 * level needs native stack for its frame: 8 MiB gives 8 KiB per level. */
#define ATTO_MAX_CALL_DEPTH 1024

#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
#define ATTO_NORETURN _Noreturn
#else
#define ATTO_NORETURN
#endif

ATTO_NORETURN void atto_panic(int32_t code);

/* For programs with actors. `atto_attempt` runs one turn and returns 0, or the
 * code of the panic that stopped it. Attempts do not nest. */
int32_t atto_attempt(void (*turn)(void));
int64_t atto_elapsed_ms(void);
void atto_report_failure(uint32_t actor, int32_t code, int32_t ended);
void atto_report_abandoned(uint32_t actor, int64_t messages);
ATTO_NORETURN void atto_unreachable(void);
void atto_print_i64(int64_t value);
void atto_print_bool(int32_t value);
void atto_print_str(const unsigned char *bytes, uint32_t len);
void atto_print_newline(void);

/* Entry point defined by every generated translation unit. */
int64_t atto_guest_main(void);

#if !defined(ATTO_SOFT_I64) && !defined(ATTO_PORTABLE_CHECKED) && (defined(__GNUC__) || defined(__clang__)) \
    && !defined(__TINYC__) && !defined(__COMPCERT__)
#define ATTO_CHECKED_FORM "builtin"
static inline int64_t atto_add64(int64_t a, int64_t b) {
    int64_t r;
    if (__builtin_add_overflow(a, b, &r)) atto_panic(ATTO_PANIC_OVERFLOW);
    return r;
}
static inline int64_t atto_sub64(int64_t a, int64_t b) {
    int64_t r;
    if (__builtin_sub_overflow(a, b, &r)) atto_panic(ATTO_PANIC_OVERFLOW);
    return r;
}
static inline int64_t atto_mul64(int64_t a, int64_t b) {
    int64_t r;
    if (__builtin_mul_overflow(a, b, &r)) atto_panic(ATTO_PANIC_OVERFLOW);
    return r;
}
#else
#if defined(ATTO_SOFT_I64)
#define ATTO_CHECKED_FORM "soft-i64"
#else
#define ATTO_CHECKED_FORM "portable"
#endif
static inline int64_t atto_add64(int64_t a, int64_t b) {
    if ((b > 0 && a > INT64_MAX - b) || (b < 0 && a < INT64_MIN - b)) atto_panic(ATTO_PANIC_OVERFLOW);
    return a + b;
}
static inline int64_t atto_sub64(int64_t a, int64_t b) {
    if ((b < 0 && a > INT64_MAX + b) || (b > 0 && a < INT64_MIN + b)) atto_panic(ATTO_PANIC_OVERFLOW);
    return a - b;
}
#if defined(ATTO_SOFT_I64)
/* Unsigned magnitude also represents |INT64_MIN|. Every shift is by a
 * constant so the compiler can lower it to word operations on ARM32. */
static inline uint64_t atto_mag64(int64_t x) {
    return x < 0 ? UINT64_C(0) - (uint64_t)x : (uint64_t)x;
}
static inline int64_t atto_signed64(uint64_t mag, int negative) {
    if (mag > (uint64_t)INT64_MAX) {
        if (negative && mag == (UINT64_C(1) << 63)) return INT64_MIN;
        atto_panic(ATTO_PANIC_OVERFLOW);
    }
    return negative ? -(int64_t)mag : (int64_t)mag;
}
static inline int64_t atto_mul64(int64_t a, int64_t b) {
    const int negative = (a < 0) != (b < 0);
    const uint64_t limit = (uint64_t)INT64_MAX + (uint64_t)negative;
    uint64_t x = atto_mag64(a), y = atto_mag64(b), product = 0;
    while (y) {
        if (y & 1) {
            if (x > limit - product) atto_panic(ATTO_PANIC_OVERFLOW);
            product += x;
        }
        y >>= 1;
        if (!y) break;
        if (x > (limit >> 1)) atto_panic(ATTO_PANIC_OVERFLOW);
        x <<= 1;
    }
    return atto_signed64(product, negative);
}
#else
static inline int64_t atto_mul64(int64_t a, int64_t b) {
    if (a > 0) {
        if (b > 0) { if (a > INT64_MAX / b) atto_panic(ATTO_PANIC_OVERFLOW); }
        else if (b < INT64_MIN / a) atto_panic(ATTO_PANIC_OVERFLOW);
    } else if (a < 0) {
        if (b > 0) { if (a < INT64_MIN / b) atto_panic(ATTO_PANIC_OVERFLOW); }
        else if (b < 0 && a < INT64_MAX / b) atto_panic(ATTO_PANIC_OVERFLOW);
    }
    return a * b;
}
#endif
#endif

static inline int64_t atto_neg64(int64_t a) {
    if (a == INT64_MIN) atto_panic(ATTO_PANIC_OVERFLOW);
    return -a;
}
static inline int64_t atto_div64(int64_t a, int64_t b) {
    if (b == 0) atto_panic(ATTO_PANIC_DIV_ZERO);
    if (a == INT64_MIN && b == -1) atto_panic(ATTO_PANIC_OVERFLOW);
#if defined(ATTO_SOFT_I64)
    uint64_t dividend = atto_mag64(a), divisor = atto_mag64(b);
    uint64_t quotient = 0, remainder = 0;
    for (unsigned i = 0; i < 64; ++i) {
        /* remainder < divisor <= 2^63, so the next shift fits. */
        remainder = (remainder << 1) | (dividend >> 63);
        dividend <<= 1;
        quotient <<= 1;
        if (remainder >= divisor) {
            remainder -= divisor;
            quotient |= 1;
        }
    }
    return atto_signed64(quotient, (a < 0) != (b < 0));
#else
    return a / b;
#endif
}

#endif /* ATTO_RT_H */
