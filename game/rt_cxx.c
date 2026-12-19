// C++ runtime pieces Black Ops imports that the mac32 runtime (written for GCC 4.2's libstdc++) does not have:
// operator new/delete and the parts of Apple's libc++ (std::__1) the game calls out of line: basic_string<char>
// and basic_string<wchar_t>, __next_prime, __sort for unsigned, the throw helpers, and Blocks runtime helpers.
//
// libc++ basic_string on i386 (default layout, little endian), 12 bytes:
//   long:  { uint32 cap | 1; uint32 size; uint32 data }      cap = allocated elements (even), capacity() = cap - 1
//   short: byte 0 = size << 1 (low bit 0); elements start at offset sizeof(T) (char: 1, wchar_t: 4)
//          char holds up to 10 chars + NUL, wchar_t up to 1 + NUL.
// Buffers come from gmalloc, like the game's own operator new (also defined here), so inline code and these
// functions can free each other's buffers.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rt.h"
#include "tables.h"

#define RET(v) (c->eax = (uint32_t)(v))
#define NPOS   0xFFFFFFFFu

// ---------- operator new / delete ----------
void I___Znwm(CPU *c) { RET(gmalloc(ARG(0) ? ARG(0) : 1)); }
void I___Znam(CPU *c) { RET(gmalloc(ARG(0) ? ARG(0) : 1)); }
void I___ZdlPv(CPU *c) { gfree(ARG(0)); }
void I___ZdaPv(CPU *c) { gfree(ARG(0)); }

// ---------- basic_string ----------
typedef struct {
    uint32_t data; // guest address of the elements
    uint32_t size, cap;
    int is_long;
} Str;

static inline uint32_t short_cap(int es) { return es == 1 ? 10u : 1u; }
static Str s_get(uint32_t s, int es) {
    Str r;
    uint8_t b0 = rd8(s);
    if (b0 & 1) {
        r.is_long = 1;
        r.cap = (rd32(s) & ~1u) - 1;
        r.size = rd32(s + 4);
        r.data = rd32(s + 8);
    } else {
        r.is_long = 0;
        r.cap = short_cap(es);
        r.size = b0 >> 1;
        r.data = s + es;
    }
    return r;
}
static void s_setsize(uint32_t s, int es, uint32_t n) {
    if (rd8(s) & 1)
        wr32(s + 4, n);
    else
        wr8(s, (uint8_t)(n << 1));
    uint32_t d = s_get(s, es).data;
    if (es == 1)
        wr8(d + n, 0);
    else
        wr32(d + 4 * n, 0);
}
static uint32_t recommend(uint32_t n, int es) {
    if (n <= short_cap(es))
        return short_cap(es);
    uint32_t g = es == 1 ? 16 : 4;
    return ((n + 1 + g - 1) & ~(g - 1)) - 1; // libc++ rounds the allocation up
}
// make room for at least n elements, keeping the current contents
static Str s_grow(uint32_t s, int es, uint32_t n) {
    Str r = s_get(s, es);
    if (n <= r.cap)
        return r;
    uint32_t want = r.cap * 2 > n ? r.cap * 2 : n;
    uint32_t cap = recommend(want, es), alloc = cap + 1;
    uint32_t nd = gmalloc(alloc * es);
    memcpy(G2H(nd), G2H(r.data), (r.size + 1) * es);
    if (r.is_long)
        gfree(r.data);
    wr32(s, alloc | 1);
    wr32(s + 4, r.size);
    wr32(s + 8, nd);
    return s_get(s, es);
}
static void s_init(uint32_t s, int es, const void *src, uint32_t n, uint32_t reserve) {
    uint32_t need = n > reserve ? n : reserve;
    if (need <= short_cap(es)) {
        memset(G2H(s), 0, 12);
        wr8(s, (uint8_t)(n << 1));
        memcpy(G2H(s + es), src, n * es);
    } else {
        uint32_t cap = recommend(need, es), alloc = cap + 1, d = gmalloc(alloc * es);
        memcpy(G2H(d), src, n * es);
        wr32(s, alloc | 1);
        wr32(s + 4, n);
        wr32(s + 8, d);
    }
    s_setsize(s, es, n);
}
// replace [pos, pos+n1) with n2 elements from src (src may point into the string itself) or n2 copies of ch
static void s_replace(uint32_t s, int es, uint32_t pos, uint32_t n1, const void *src, uint32_t n2, uint32_t ch) {
    Str r = s_get(s, es);
    if (pos > r.size) {
        fprintf(stderr, "[libc++] basic_string out_of_range (pos %u > size %u)\n", pos, r.size);
        abort();
    }
    if (n1 > r.size - pos)
        n1 = r.size - pos;
    uint8_t *tmp = NULL;
    if (src) { // copy first: the source can alias the buffer that may be reallocated
        tmp = malloc(n2 * es + 1);
        memcpy(tmp, src, n2 * es);
    }
    uint32_t nsize = r.size - n1 + n2;
    r = s_grow(s, es, nsize);
    uint8_t *d = G2H(r.data);
    memmove(d + (pos + n2) * es, d + (pos + n1) * es, (r.size - pos - n1) * es);
    if (tmp) {
        memcpy(d + pos * es, tmp, n2 * es);
        free(tmp);
    } else {
        for (uint32_t i = 0; i < n2; i++)
            if (es == 1)
                d[pos + i] = (uint8_t)ch;
            else
                memcpy(d + 4 * (pos + i), &ch, 4);
    }
    s_setsize(s, es, nsize);
}
static uint32_t glen(uint32_t p, int es) {
    uint32_t n = 0;
    if (es == 1)
        return (uint32_t)strlen((char *)G2H(p));
    while (rd32(p + 4 * n))
        n++;
    return n;
}

#define STR "__ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE"
// __init(const char *, size_t)
void I___ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE6__initEPKcm(CPU *c) {
    s_init(ARG(0), 1, G2H(ARG(1)), ARG(2), 0);
}
// __init(const char *, size_t size, size_t reserve)
void I___ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE6__initEPKcmm(CPU *c) {
    s_init(ARG(0), 1, G2H(ARG(1)), ARG(2), ARG(3));
}
// basic_string(const basic_string &)
void I___ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEC1ERKS5_(CPU *c) {
    Str o = s_get(ARG(1), 1);
    s_init(ARG(0), 1, G2H(o.data), o.size, 0);
    RET(ARG(0));
}
// basic_string(const basic_string &, size_t pos, size_t n, const allocator &)
void I___ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEC1ERKS5_mmRKS4_(CPU *c) {
    Str o = s_get(ARG(1), 1);
    uint32_t pos = ARG(2), n = ARG(3);
    if (pos > o.size) {
        fprintf(stderr, "[libc++] basic_string(str, pos) out_of_range\n");
        abort();
    }
    if (n > o.size - pos)
        n = o.size - pos;
    s_init(ARG(0), 1, G2H(o.data + pos), n, 0);
    RET(ARG(0));
}
void I___ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEED1Ev(CPU *c) {
    Str r = s_get(ARG(0), 1);
    if (r.is_long)
        gfree(r.data);
}
// operator=(const basic_string &)
void I___ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEaSERKS5_(CPU *c) {
    if (ARG(0) != ARG(1)) {
        Str o = s_get(ARG(1), 1), r = s_get(ARG(0), 1);
        s_replace(ARG(0), 1, 0, r.size, G2H(o.data), o.size, 0);
    }
    RET(ARG(0));
}
void I___ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE6appendEPKc(CPU *c) {
    Str r = s_get(ARG(0), 1);
    s_replace(ARG(0), 1, r.size, 0, G2H(ARG(1)), glen(ARG(1), 1), 0);
    RET(ARG(0));
}
void I___ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE6appendEPKcm(CPU *c) {
    Str r = s_get(ARG(0), 1);
    s_replace(ARG(0), 1, r.size, 0, G2H(ARG(1)), ARG(2), 0);
    RET(ARG(0));
}
void I___ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE6assignEPKc(CPU *c) {
    Str r = s_get(ARG(0), 1);
    s_replace(ARG(0), 1, 0, r.size, G2H(ARG(1)), glen(ARG(1), 1), 0);
    RET(ARG(0));
}
void I___ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE6assignEPKcm(CPU *c) {
    Str r = s_get(ARG(0), 1);
    s_replace(ARG(0), 1, 0, r.size, G2H(ARG(1)), ARG(2), 0);
    RET(ARG(0));
}
// insert(size_t pos, const char *, size_t n)
void I___ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE6insertEmPKcm(CPU *c) {
    s_replace(ARG(0), 1, ARG(1), 0, G2H(ARG(2)), ARG(3), 0);
    RET(ARG(0));
}
// replace(size_t pos, size_t n1, const char *, size_t n2)
void I___ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE7replaceEmmPKcm(CPU *c) {
    s_replace(ARG(0), 1, ARG(1), ARG(2), G2H(ARG(3)), ARG(4), 0);
    RET(ARG(0));
}
// replace(size_t pos, size_t n1, size_t n2, char c)
void I___ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE7replaceEmmmc(CPU *c) {
    s_replace(ARG(0), 1, ARG(1), ARG(2), NULL, ARG(3), ARG(4) & 0xFF);
    RET(ARG(0));
}
void I___ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE7reserveEm(CPU *c) {
    s_grow(ARG(0), 1, ARG(1));
}
void I___ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE9push_backEc(CPU *c) {
    Str r = s_get(ARG(0), 1);
    s_replace(ARG(0), 1, r.size, 0, NULL, 1, ARG(1) & 0xFF);
}
// erase(size_t pos, size_t n)
void I___ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE5eraseEmm(CPU *c) {
    s_replace(ARG(0), 1, ARG(1), ARG(2), "", 0, 0);
    RET(ARG(0));
}
// find(const char *, size_t pos, size_t n) const
void I___ZNKSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE4findEPKcmm(CPU *c) {
    Str r = s_get(ARG(0), 1);
    uint32_t pos = ARG(2), n = ARG(3);
    const char *h = G2H(r.data), *nd = G2H(ARG(1));
    if (pos > r.size || n > r.size - pos) {
        RET(n == 0 && pos <= r.size ? pos : NPOS);
        return;
    }
    for (uint32_t i = pos; i + n <= r.size; i++)
        if (!memcmp(h + i, nd, n)) {
            RET(i);
            return;
        }
    RET(NPOS);
}
// find(char, size_t pos) const
void I___ZNKSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE4findEcm(CPU *c) {
    Str r = s_get(ARG(0), 1);
    const char *h = G2H(r.data);
    for (uint32_t i = ARG(2); i < r.size; i++)
        if (h[i] == (char)ARG(1)) {
            RET(i);
            return;
        }
    RET(NPOS);
}
// rfind(char, size_t pos) const
void I___ZNKSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE5rfindEcm(CPU *c) {
    Str r = s_get(ARG(0), 1);
    const char *h = G2H(r.data);
    if (!r.size) {
        RET(NPOS);
        return;
    }
    uint32_t i = ARG(2) < r.size ? ARG(2) : r.size - 1;
    for (;; i--) {
        if (h[i] == (char)ARG(1)) {
            RET(i);
            return;
        }
        if (!i)
            break;
    }
    RET(NPOS);
}
// compare(const char *) const
void I___ZNKSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE7compareEPKc(CPU *c) {
    Str r = s_get(ARG(0), 1);
    uint32_t n = glen(ARG(1), 1), m = r.size < n ? r.size : n;
    int k = memcmp(G2H(r.data), G2H(ARG(1)), m);
    RET(k ? k : (r.size < n ? -1 : r.size > n ? 1 : 0));
}

// ---------- basic_string<wchar_t> (4-byte elements) ----------
void I___ZNSt3__112basic_stringIwNS_11char_traitsIwEENS_9allocatorIwEEE6__initEPKwm(CPU *c) {
    s_init(ARG(0), 4, G2H(ARG(1)), ARG(2), 0);
}
void I___ZNSt3__112basic_stringIwNS_11char_traitsIwEENS_9allocatorIwEEED1Ev(CPU *c) {
    Str r = s_get(ARG(0), 4);
    if (r.is_long)
        gfree(r.data);
}
void I___ZNSt3__112basic_stringIwNS_11char_traitsIwEENS_9allocatorIwEEE5eraseEmm(CPU *c) {
    s_replace(ARG(0), 4, ARG(1), ARG(2), "", 0, 0);
    RET(ARG(0));
}
// resize(size_t n, wchar_t c)
void I___ZNSt3__112basic_stringIwNS_11char_traitsIwEENS_9allocatorIwEEE6resizeEmw(CPU *c) {
    Str r = s_get(ARG(0), 4);
    uint32_t n = ARG(1);
    if (n > r.size)
        s_replace(ARG(0), 4, r.size, 0, NULL, n - r.size, ARG(2));
    else
        s_setsize(ARG(0), 4, n);
}

// ---------- other libc++ helpers ----------
void I___ZNKSt3__120__vector_base_commonILb1EE20__throw_length_errorEv(CPU *c) {
    fprintf(stderr, "[libc++] vector length_error\n");
    abort();
}
void I___ZNKSt3__121__basic_string_commonILb1EE20__throw_length_errorEv(CPU *c) {
    fprintf(stderr, "[libc++] basic_string length_error\n");
    abort();
}
void I___ZNKSt3__121__basic_string_commonILb1EE20__throw_out_of_rangeEv(CPU *c) {
    fprintf(stderr, "[libc++] basic_string out_of_range\n");
    abort();
}
// size_t __next_prime(size_t n): smallest prime >= n (unordered_map bucket counts)
void I___ZNSt3__112__next_primeEm(CPU *c) {
    uint32_t n = ARG(0);
    if (n <= 2) {
        RET(2);
        return;
    }
    for (uint64_t p = n | 1;; p += 2) {
        int prime = 1;
        for (uint64_t d = 3; d * d <= p; d += 2)
            if (p % d == 0) {
                prime = 0;
                break;
            }
        if (prime) {
            RET((uint32_t)p);
            return;
        }
    }
}
static int cmp_u32(const void *a, const void *b) {
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}
// void __sort<__less<unsigned, unsigned>&, unsigned*>(unsigned *first, unsigned *last, __less &)
void I___ZNSt3__16__sortIRNS_6__lessIjjEEPjEEvT0_S5_T_(CPU *c) {
    uint32_t f = ARG(0), l = ARG(1);
    if (l > f)
        qsort(G2H(f), (l - f) / 4, 4, cmp_u32);
}

// ---------- Blocks runtime (captured variables of blocks the game copies) ----------
// _Block_object_assign(void *dst, const void *obj, int flags): plain pointer copy; objects are never released
void I___Block_object_assign(CPU *c) { wr32(ARG(0), ARG(1)); }
void I___Block_object_dispose(CPU *c) {}
