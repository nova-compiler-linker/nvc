/* SysV byval: force the callee's writes so a pointer passed instead of its
 * value-copy cannot satisfy this test, even when compiling the C side at O2. */
#include <stdint.h>
#include <stdio.h>

typedef uint64_t Word;
typedef struct { Word x, y; } Pair;
typedef struct { Word a, b, c; } Triple;
typedef struct { unsigned char bytes[19]; } Blob;
typedef struct { unsigned char bytes[127]; } Large;
typedef struct { _Alignas(16) unsigned char bytes[19]; } Aligned;

extern Word send_pair(Pair *);
extern Word send_large(Large *);
extern Word send_many(Aligned *, Blob *, Triple *);
extern Word send_odd(Blob *);
extern Word take_pair_ir(Word, Word, Word, Word, Word, Pair, Word, Word);
extern Word take_many_ir(Word, Word, Word, Word, Word, Word, Word,
                         Aligned, Blob, Word, Triple, Word);

Word take_pair_c(Word a, Word b, Word c, Word d, Word e, Pair pair, Word f, Word g) {
    Word result = (pair.x - pair.y) * f + g;
    *(volatile Word *)&pair.x = 0;
    return a == 1 && b == 2 && c == 3 && d == 4 && e == 5 ? result : 0;
}

Word take_many_c(Word a, Word b, Word c, Word d, Word e, Word f, Word g,
                 Aligned aligned, Blob blob, Word pre, Triple triple, Word post) {
    if (a != 1 || b != 2 || c != 3 || d != 4 || e != 5 || f != 6 || g != 7 ||
        (uintptr_t)&aligned % 16 || pre != 101 || post != 199 ||
        triple.a != 13 || triple.b != 15 || triple.c != 17)
        return 0;
    for (unsigned i = 0; i < 19; ++i)
        if (aligned.bytes[i] != 90 + i || blob.bytes[i] != 40 + i)
            return 0;
    *(volatile unsigned char *)&aligned.bytes[18] = 0;
    *(volatile unsigned char *)&blob.bytes[18] = 0;
    *(volatile Word *)&triple.c = 0;
    return 127;
}

Word take_large_c(Word left, Large data, Word right) {
    for (unsigned i = 0; i < 127; ++i)
        if (data.bytes[i] != 255 - i)
            return 0;
    *(volatile unsigned char *)&data.bytes[126] = 0;
    return 3 * left + right;
}

#define CHECK(cond) do { if (!(cond)) { \
    fprintf(stderr, "byval failure at line %d: %s\n", __LINE__, #cond); \
    return 1; \
} } while (0)

int main(void) {
    Pair pair = {313, 21};
    Triple triple = {13, 15, 17};
    _Alignas(16) Blob blob = {0};
    Aligned aligned = {0};
    for (unsigned i = 0; i < 19; ++i) {
        aligned.bytes[i] = 90 + i;
        blob.bytes[i] = 40 + i;
    }

    _Alignas(8) Large large;
    for (unsigned i = 0; i < 127; ++i)
        large.bytes[i] = 255 - i;
    CHECK(send_large(&large) == 70);
    CHECK(large.bytes[126] == 129);

    CHECK(send_pair(&pair) == (313 - 21) * 61 + 79);
    CHECK(pair.x == 313 && pair.y == 21);
    CHECK(take_pair_ir(1, 2, 3, 4, 5, pair, 61, 79) == (313 - 21) * 61 + 79);
    CHECK(send_many(&aligned, &blob, &triple) == 127);
    CHECK(aligned.bytes[18] == 108 && blob.bytes[18] == 58 && triple.c == 17);
    CHECK(take_many_ir(1, 2, 3, 4, 5, 6, 7, aligned, blob, 101, triple, 199)
          == (108 - 58) * 7 + 101 - 199 + 17);
    CHECK(send_odd(&blob) == 58 * 7 + 79);
    CHECK(blob.bytes[18] == 58);
    return 0;
}
