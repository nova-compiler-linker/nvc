/* Compare independently generated objects through a C ABI observer. The
 * backing byte array contains an embedded NUL to catch C-string assumptions. */
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

typedef struct { const unsigned char *data; uint64_t length; } String;
typedef struct { int32_t *data; const int64_t *shape; } Array;
typedef struct { uint64_t i; double f; } ScalarFirst;
typedef struct { double f; uint64_t i; } FloatFirst;
typedef struct { double x, y; } FloatPair;
typedef struct { uint64_t a, b, last; } Triple;

extern String probe_string(String);
extern String probe_wrapper(String);
extern Array array_identity(Array);
extern Array probe_array(Array (*)(Array), Array, Array, bool);
extern FloatPair probe_sse(FloatPair);
extern ScalarFirst probe_mixed(ScalarFirst);
extern ScalarFirst mixed_roll(bool, uint64_t, ScalarFirst, ScalarFirst);
extern uint64_t probe_narrow(bool, uint8_t);
extern uint8_t negate_if(bool, uint8_t);
extern int64_t signed_sum(int32_t, int32_t);
extern int check_callee_saves(void);
extern int check_sret(void);
extern Triple write_triple(uint64_t, uint64_t);
extern uint64_t probe_triple(void);

static const unsigned char bytes[] = { 0x41, 0, 0xe4, 0xb8, 0xad };

const String *host_string_slice(const String *src) {
    static String slice, invalid;
    if (src->data != bytes || src->length != sizeof bytes)
        return &invalid;
    slice = (String){src->data + 1, src->length - 1};
    return &slice;
}

ScalarFirst host_mixed(FloatFirst v, uint64_t bias, double offset) {
    return (ScalarFirst){v.i + bias, v.f + offset};
}

Triple host_triple(uint64_t a, uint64_t b) {
    return (Triple){a, b, a - b};
}

#define CHECK(cond) do { if (!(cond)) { \
    fprintf(stderr, "ABI check failed at line %d: %s\n", __LINE__, #cond); \
    return 1; \
} } while (0)

int main(void) {
    String s = {bytes, sizeof bytes};
    String r = probe_string(s);
    CHECK(r.data == s.data && r.length == s.length + 4 + 9 + 25 + 49 + 121 + 169);
    String view = probe_wrapper(s);
    CHECK(view.data == bytes + 1 && view.length == 4 && view.data[0] == 0);

    int32_t a[] = {1, 2, 3}, b[] = {4, 5};
    const int64_t shape_a[] = {1, 3, 3}, shape_b[] = {1, 2, 2};
    Array left = {a, shape_a}, right = {b, shape_b};
    for (int i = 0; i < 2; ++i) {
        Array chosen = probe_array(array_identity, left, right, i);
        Array want = i ? left : right;
        CHECK(chosen.data == want.data && chosen.shape == want.shape);
    }

    FloatPair pair = probe_sse((FloatPair){-2.0, 15.75});
    CHECK(pair.x == 4.0 && pair.y == 10.75);
    ScalarFirst mixed = probe_mixed((ScalarFirst){100, -1.25});
    CHECK(mixed.i == 140 && mixed.f == 3.0);

    ScalarFirst x = {UINT64_MAX, -43.25}, y = {11, 1.5};
    for (unsigned n = 0; n < 16; ++n) {
        for (unsigned first = 0; first <= 1; ++first) {
            ScalarFirst got = mixed_roll(first, n, x, y);
            ScalarFirst want = (first != (n & 1)) ? x : y;
            CHECK(got.i == want.i && got.f == want.f);
        }
    }
    for (unsigned c = 0; c < 256; ++c) {
        CHECK(probe_narrow(false, c) == c);
        CHECK(probe_narrow(true, c) == 255 - c);
        CHECK(negate_if(true, c) == 255 - c);
    }
    CHECK(signed_sum(INT32_MIN, -1) == INT64_C(4294967296));
    CHECK(signed_sum(INT32_MAX, 1) == INT64_C(4294967296));
    CHECK(signed_sum(INT32_MIN, INT32_MAX) == -1);
    CHECK(signed_sum(INT32_MIN, 0) == INT32_MIN);
    CHECK(check_callee_saves() == 0);
    Triple v = write_triple(2000, 23);
    CHECK(v.a == 2000 && v.b == 23 && v.last == 2023);
    CHECK(check_sret() == 0);
    CHECK(probe_triple() == 77);
    return 0;
}
