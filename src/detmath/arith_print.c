/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/* See arith_print.h. The inputs go through volatile memory: the compiler must not work any of this out itself. */
#include "detmath_redirect.h"           /* as the lifted code: sin and the others are src/detmath's */
#define RECOMP_GENERATED_CODE           /* the MMX part of the header is for the lifted code only */
#ifdef ARITH_PRINT_TEMPLATE             /* tests: the toolkit's header by itself */
#include "recomp_types.h"
#else
#include "recomp/gen/recomp_types.h"
#endif
#include <float.h>
#include <limits.h>
#include "arith_print.h"

#define FNV0 14695981039346656037ull
static uint64_t mix(uint64_t h, uint64_t v)
{
    int i;
    for (i = 0; i < 8; i++) { h ^= (v >> (8 * i)) & 0xFF; h *= 1099511628211ull; }
    return h;
}

static uint64_t s_hash, s_nan;
static void put(uint64_t v) { s_hash = mix(s_hash, v); }
/* A result as its bits; a NaN as "NaN", its bits go into the hash of their own. */
static void putd(double v)
{
    uint64_t u;
    memcpy(&u, &v, 8);
    if (v != v) { s_nan = mix(s_nan, u); u = 0x7FF8000000000000ull; }
    put(u);
}
static void putf(float v)
{
    uint32_t u;
    memcpy(&u, &v, 4);
    if (v != v) { s_nan = mix(s_nan, u); u = 0x7FC00000u; }
    put(u);
}
static void putx(RecompXmm v) { int i; for (i = 0; i < 4; i++) putf(v.f[i]); }
static void putxu(RecompXmm v) { int i; for (i = 0; i < 4; i++) put(v.u[i]); }

static uint64_t s_rand;
static uint64_t next(void) { s_rand ^= s_rand << 13; s_rand ^= s_rand >> 7; s_rand ^= s_rand << 17; return s_rand; }

/* Named edges first, then numbers of a fight's size, then any bits. */
static const double k_edges[] = {
    0.0, -0.0, 1.0, -1.0, 0.5, -0.5, 1.5, -1.5, 2.5, -2.5, 0.1, 1.0 / 3.0, 3.141592653589793, -100.25, 1e-3, 16777216.0,
    16777217.0, 2147483647.0, 2147483647.5, 2147483648.0, -2147483648.0, -2147483648.5, -2147483649.0, 4294967295.0,
    4294967296.0, 9.2233720368547758e18, -9.2233720368547758e18, 1e30, -1e30, 3.4028234663852886e38, 3.5e38, 1e300,
    1.7976931348623157e308, 1.1754943508222875e-38, 1.17e-38, 1e-40, -1e-40, 1.4e-45, 7e-46, 2.2250738585072014e-308,
    1e-310, -1e-310, 4.9e-324, 32767.5, 32768.0, -32768.5, 65535.0, 127.5, 255.0, 0.99999997, 1.0000001 };
#define EDGES ((int)(sizeof(k_edges) / sizeof(k_edges[0])))
#define VALUES 600

static volatile double s_d[VALUES];
static volatile float s_f[VALUES];
static volatile uint32_t s_u[VALUES];

static void make_values(void)
{
    int i;
    s_rand = 0x20261228DEF1A3ull;
    for (i = 0; i < VALUES; i++) {
        uint64_t r = next();
        double d;
        float f;
        if (i < EDGES) {
            d = k_edges[i];
            f = (float)d;
        } else if (i < VALUES - 200) {
            d = ((double)(int64_t)(r >> 11) / 9007199254740992.0 - 0.5) * (double)(1 << (r & 15));
            f = (float)d;
        } else {
            uint32_t w = (uint32_t)(r >> 32);
            if ((r & 0x7FF0000000000000ull) == 0x7FF0000000000000ull) r &= ~0x0010000000000000ull;   /* NaNs: their own class */
            if ((w & 0x7F800000u) == 0x7F800000u) w &= ~0x00800000u;
            memcpy(&d, &r, 8);
            memcpy(&f, &w, 4);
        }
        s_d[i] = d;
        s_f[i] = f;
        s_u[i] = (uint32_t)(next() >> 16);
    }
}

typedef void (*Class)(void);

static void c_float(void)               /* + - * / and the root, single: what the SSE code and MEMF do */
{
    int i, j;
    for (i = 0; i < VALUES; i++) {
        for (j = 0; j < VALUES; j += 1 + (i & 3)) {
            float a = s_f[i], b = s_f[j];
            putf(a + b); putf(a - b); putf(a * b); putf(a / b);
        }
        putf(sqrtf(s_f[i])); putf(fabsf(s_f[i])); putf(-s_f[i]);
    }
}
static void c_double(void)
{
    int i, j;
    for (i = 0; i < VALUES; i++) {
        for (j = 0; j < VALUES; j += 1 + (i & 3)) {
            double a = s_d[i], b = s_d[j];
            putd(a + b); putd(a - b); putd(a * b); putd(a / b);
        }
        putd(sqrt(s_d[i])); putd(fabs(s_d[i]));
    }
}
static void c_muladd(void)              /* one rounding too few where a multiply and an add were fused */
{
    int i;
    for (i = 0; i + 2 < VALUES; i++) {
        float a = s_f[i], b = s_f[i + 1], c = s_f[i + 2], f;
        double x = s_d[i], y = s_d[i + 1], z = s_d[i + 2], d;
        f = a * b + c; putf(f);
        f = a * b - c; putf(f);
        f = c - a * b; putf(f);
        f = a * a + b * b + c * c; putf(f);
        d = x * y + z; putd(d);
        d = x * y - z; putd(d);
        d = z - x * y; putd(d);
        d = x * x + y * y + z * z; putd(d);
        d = (double)a * b + c; putd(d);
    }
}
static void c_x87_precision(void)       /* the x87 stack's arithmetic: rounded to 24 bits, or not */
{
    int i, j, mode;
    for (mode = 0; mode < 2; mode++) {
        g_fp_control_word = mode ? 0x027Fu : 0x007Fu;
        for (i = 0; i < VALUES; i++)
            for (j = i % 7; j < VALUES; j += 7) {
                double a = s_d[i], b = s_d[j];
                putd(RECOMP_FP_PC(a + b)); putd(RECOMP_FP_PC(a * b)); putd(RECOMP_FP_PC(a / b)); putd(RECOMP_FP_PC(sqrt(a)));
                putd(RECOMP_FP_PC(a * b + 1.0));
            }
    }
    g_fp_control_word = 0x027Fu;
}
static void c_convert(void)             /* between the widths, and from integers */
{
    int i;
    for (i = 0; i < VALUES; i++) {
        uint32_t u = s_u[i];
        int64_t q = (int64_t)(((uint64_t)u << 32) | s_u[VALUES - 1 - i]);
        putf((float)s_d[i]); putd((double)s_f[i]);
        putf((float)(int32_t)u); putd((double)(int32_t)u); putf((float)u); putd((double)u);
        putf((float)q); putd((double)q); putd((double)(uint64_t)q); putf((float)(int16_t)u); putf((float)(int8_t)u);
    }
}
static void c_to_integer(void)          /* in every rounding, out of range and from no number at all */
{
    static const double odd[] = { INFINITY, -INFINITY, NAN };
    int i, rc;
    for (i = 0; i < VALUES + 3; i++) {
        volatile double vd = i < VALUES ? s_d[i] : odd[i - VALUES];
        volatile float vf = i < VALUES ? s_f[i] : (float)odd[i - VALUES];
        double d = vd;
        float f = vf;
        for (rc = 0; rc < 4; rc++) {
            uint16_t cw = (uint16_t)(rc << 10);
            put((uint64_t)recomp_fist(d, cw, 16)); put((uint64_t)recomp_fist(d, cw, 32)); put((uint64_t)recomp_fist(d, cw, 64));
            putd(recomp_frndint(d, cw));
            put((uint32_t)recomp_cvt_si32(d, (uint32_t)rc << 13, 0)); put((uint32_t)recomp_cvt_si32(d, (uint32_t)rc << 13, 1));
            put((uint32_t)recomp_cvt_si32(f, (uint32_t)rc << 13, 1));
        }
        put((uint32_t)MMX_CVT_F2I(f, 0)); put((uint32_t)MMX_CVT_F2I(f, 1));
        put((uint32_t)recomp_sse_d2i(d, 0)); put((uint32_t)recomp_sse_d2i(d, 1));
    }
}
static void c_compare(void)
{
    int i, j, p;
    for (i = 0; i < VALUES + 2; i++)
        for (j = i % 5; j < VALUES + 2; j += 5) {
            volatile double va = i < VALUES ? s_d[i] : i == VALUES ? INFINITY : NAN, vb = j < VALUES ? s_d[j] : j == VALUES ? -INFINITY : NAN;
            double a = va, b = vb;
            int c = RECOMP_FCMP(a, b);
            put(RECOMP_FCMP_CC(c)); put(recomp_fxam(a));
            for (p = 0; p < 8; p++) put((uint64_t)recomp_cmp_pred((float)a, (float)b, p));
            put((uint64_t)((a < b) | (a <= b) << 1 | (a > b) << 2 | (a >= b) << 3 | (a == b) << 4 | (a != b) << 5));
        }
}
static void c_denormal(void)            /* flushed to zero anywhere? */
{
    int i;
    for (i = 0; i < 64; i++) {
        uint32_t w = (s_u[i] & 0x007FFFFFu) | 1u;
        volatile float v;
        float f;
        double d;
        uint64_t q = (((uint64_t)w << 29) | s_u[i + 64]) & 0x000FFFFFFFFFFFFFull;
        memcpy(&f, &w, 4);
        v = f;
        memcpy(&d, &q, 8);
        putf(v + v); putf(v * 0.5f); putf(v * 3.0f); putf(v - f * 0.25f); putf(sqrtf(v)); putd((double)v); put(v != 0.0f);
        s_d[0] = d;
        putd(s_d[0] + s_d[0]); putd(s_d[0] * 0.5); putf((float)s_d[0]); put(s_d[0] > 0.0);
        s_d[0] = k_edges[0];
        putd(RECOMP_FP_PC((double)v * 1e-300)); putf(1.2e-38f * (float)(1.0 / (2 + i)));
    }
}
static void c_x87_other(void)           /* fprem, fscale, the 80-bit loads and stores */
{
    int i;
    for (i = 0; i + 1 < VALUES; i++) {
        double a = s_d[i], b = s_d[i + 1];
        uint64_t m;
        uint16_t se = recomp_f80_store(a, &m);
        put(se); put(m); putd(recomp_f80_load(m, se)); putd(recomp_f80_load(((uint64_t)s_u[i] << 32) | 0x8000000000000001ull, 0x3FFFu));
        g_fp_cc = 0;
        putd(recomp_fprem(a, b, 0)); put(g_fp_cc);
        putd(recomp_fprem(a, b, 1)); put(g_fp_cc);
        putd(recomp_fscale(a, s_f[i + 1]));
        putd(floor(a)); putd(ceil(a)); putd(trunc(a)); putd(fmod(a, b));
    }
}
static void c_trig(void)                /* the x87's sine and the others, through src/detmath */
{
    int i;
    for (i = 0; i + 1 < VALUES; i++) {
        double a = s_d[i], b = s_d[i + 1], c;
        g_fp_cc = 0;
        if (recomp_fp_trig_in_range(a)) {
            putd(recomp_x87_sin(a)); putd(recomp_x87_cos(a)); putd(recomp_x87_sincos(a, &c)); putd(c); putd(recomp_x87_tan(a));
        }
        put(g_fp_cc);
        putd(atan2(a, b)); putd(log2(fabs(a))); putd(log1p(a)); putd(expm1(a)); putd(dm_atan(a)); putd(dm_log(fabs(a)));
    }
}
static RecompXmm xmm(int i) { RecompXmm v; int k; for (k = 0; k < 4; k++) v.f[k] = s_f[(i + 37 * k) % VALUES]; return v; }
static void c_sse(void)
{
    int i, p;
    for (i = 0; i + 1 < VALUES; i++) {
        RecompXmm a = xmm(i), b = xmm(i + 1);
        putx(XMM_ADD(a, b)); putx(XMM_SUB(a, b)); putx(XMM_MUL(a, b)); putx(XMM_DIV(a, b)); putx(XMM_MIN(a, b)); putx(XMM_MAX(a, b));
        putx(XMM_SQRT(a, b));
        putxu(XMM_AND(a, b)); putxu(XMM_OR(a, b)); putxu(XMM_XOR(a, b)); putxu(XMM_ANDN(a, b));
        for (p = 0; p < 8; p++) putxu(XMM_CMP_PRED(a, b, p));
        putxu(XMM_SHUFFLE(a, b, s_u[i] & 0xFF)); putxu(XMM_UNPACK_LOW(a, b)); putxu(XMM_UNPACK_HIGH(a, b));
        putxu(XMM_CVT_PS2DQ(a, 0)); putxu(XMM_CVT_PS2DQ(a, 1)); put(XMM_MOVEMASK(a));
    }
}
static RecompMmx mmx(int i) { RecompMmx v; v.ud[0] = s_u[i % VALUES]; v.ud[1] = s_u[(i + 91) % VALUES]; return v; }
#define M2(f) put(f(a, b).q)
static void c_mmx(void)
{
    int i;
    for (i = 0; i < VALUES; i++) {
        RecompMmx a = mmx(i), b = mmx(i + 17);
        unsigned n = s_u[i] % 70u;
        M2(MMX_PADDB); M2(MMX_PADDW); M2(MMX_PADDD); M2(MMX_PSUBB); M2(MMX_PSUBW); M2(MMX_PSUBD); M2(MMX_PADDSB); M2(MMX_PADDSW);
        M2(MMX_PSUBSB); M2(MMX_PSUBSW); M2(MMX_PADDUSB); M2(MMX_PSUBUSB); M2(MMX_PADDUSW); M2(MMX_PSUBUSW); M2(MMX_PMULLW);
        M2(MMX_PMULHW); M2(MMX_PAVGB); M2(MMX_PAVGW); M2(MMX_PMINSW); M2(MMX_PMAXSW); M2(MMX_PCMPEQB); M2(MMX_PCMPEQW);
        M2(MMX_PCMPEQD); M2(MMX_PCMPGTB); M2(MMX_PCMPGTW); M2(MMX_PCMPGTD); M2(MMX_PMADDWD); M2(MMX_PAND); M2(MMX_PANDN);
        M2(MMX_POR); M2(MMX_PXOR); M2(MMX_PUNPCKLBW); M2(MMX_PUNPCKHBW); M2(MMX_PUNPCKLWD); M2(MMX_PUNPCKHWD); M2(MMX_PUNPCKLDQ);
        M2(MMX_PUNPCKHDQ); M2(MMX_PACKSSWB); M2(MMX_PACKUSWB); M2(MMX_PACKSSDW); M2(MMX_PSADBW);
        put(MMX_PSLLW(a, n).q); put(MMX_PSRLW(a, n).q); put(MMX_PSLLD(a, n).q); put(MMX_PSRLD(a, n).q); put(MMX_PSLLQ(a, n).q);
        put(MMX_PSRLQ(a, n).q); put(MMX_PSRAW(a, n).q); put(MMX_PSRAD(a, n).q);
        put(MMX_PSHUFW(a, n).q); put(MMX_PINSRW(a, s_u[i], n).q); put(MMX_PEXTRW(a, n)); put(MMX_PMOVMSKB(a));
        put(MMX_FROM_PS(s_f[i], s_f[(i + 1) % VALUES], 0).q);
    }
}
static void c_integer(void)             /* shifts, rotates, carries, sign extensions, products and quotients */
{
    int i;
    for (i = 0; i + 1 < VALUES; i++) {
        uint32_t a = s_u[i], b = s_u[i + 1] | 1u;
        int n = (int)(b & 31u), cf = (int)(a & 1u);
        put(a << n); put(a >> n); put((uint32_t)((int32_t)a >> n));
        put(ROL32(a, (int)b)); put(ROR32(a, (int)b)); put(ROL16((uint16_t)a, (int)b)); put(ROR16((uint16_t)a, (int)b));
        put(ROL8((uint8_t)a, (int)b)); put(ROR8((uint8_t)a, (int)b));
        put(RC_ROT(a, b, &cf, 32, 1)); put((uint64_t)cf); put(RC_ROT(a, b, &cf, 8, 0)); put((uint64_t)cf);
        put(ADD32_CF(a, b, &cf)); put((uint64_t)cf); put(SUB32_CF(a, b, &cf)); put((uint64_t)cf);
        put(SX8(a)); put(SX16(a)); put(ZX8(a)); put(ZX16(a)); put(BSWAP32(a)); put(BSWAP16((uint16_t)a)); put((uint64_t)RECOMP_PARITY8(a));
        put((uint64_t)((int64_t)(int32_t)a * (int32_t)b)); put((uint64_t)a * b); put(a / b); put(a % b);
        put((uint32_t)((int32_t)a / (int32_t)b)); put((uint32_t)((int32_t)a % (int32_t)b));
        put((uint64_t)CMP_L(a, b)); put((uint64_t)CMP_GE((uint8_t)a, (uint8_t)b)); put((uint64_t)CMP_G((uint16_t)a, (uint16_t)b));
        put((uint64_t)TEST_S((uint8_t)a, (uint8_t)b));
    }
}
static void c_char(void)                /* a plain char: signed on Windows, Linux x86-64 and macOS, not on Linux arm64 */
{
    volatile char c = (char)0xC8;
    volatile unsigned char u = 0xC8;
    put((uint64_t)(int64_t)c); put((uint64_t)(int64_t)(char)u); put((uint64_t)CHAR_MIN); put(sizeof(int) * 100 + sizeof(void *));
}
static void c_nan_made(void)            /* what an invalid operation gives: 0xFFC00000 on x86, 0x7FC00000 on arm64 */
{
    volatile double z = 0.0, inf = INFINITY, m = -1.0;
    volatile float fz = 0.0f, finf = INFINITY, fm = -1.0f;
    putd(z / z); putd(inf - inf); putd(inf * z); putd(sqrt(m)); putf(fz / fz); putf(finf - finf); putf(finf * fz); putf(sqrtf(fm));
    putd(fmod(m, z));
}
static void c_nan_kept(void)            /* a NaN that goes through an operation, and which of two stays */
{
    static const uint64_t k[] = { 0x7FF8000000000001ull, 0xFFF8000000000002ull, 0x7FF4000000000003ull, 0xFFF4000000000004ull };
    int i, j;
    for (i = 0; i < 4; i++)
        for (j = 0; j < 5; j++) {
            volatile double va, vb = 1.5;
            volatile float fa, fb;
            double d;
            memcpy(&d, &k[i], 8);
            va = d;
            if (j < 4) { memcpy(&d, &k[j], 8); vb = d; }
            fa = (float)va; fb = (float)vb;
            putd(va + vb); putd(va * vb); putd(vb - va); putd(sqrt(va)); putf(fa); putf(fa + fb); putf(fb / fa);
        }
}
static void c_nan_detmath(void)         /* src/detmath gives x86's NaN on every system */
{
    volatile double inf = INFINITY, m = -1.0, big = 1e30;
    putd(dm_sin(inf)); putd(dm_cos(-inf)); putd(dm_tan(inf)); putd(dm_log2(m)); putd(dm_log1p(m * 2.0)); putd(dm_log(m)); putd(dm_sin(big));
}

static const struct { const char *name; Class run; int nan_bits; } k_classes[] = {
    { "float", c_float }, { "double", c_double }, { "multiply-add", c_muladd }, { "x87-precision", c_x87_precision },
    { "convert", c_convert }, { "to-integer", c_to_integer }, { "compare", c_compare }, { "denormal", c_denormal },
    { "x87-other", c_x87_other }, { "trig", c_trig }, { "sse", c_sse }, { "mmx", c_mmx }, { "integer", c_integer }, { "char", c_char },
    { "detmath-nan", c_nan_detmath, 1 },
    { "nan-made", c_nan_made, 1 }, { "nan-kept", c_nan_kept, 1 },
};

void arith_print(void (*line)(void *user, const char *text), void *user)
{
    uint16_t cw = g_fp_control_word, cc = g_fp_cc;
    unsigned i;
    char text[64];
    make_values();
    for (i = 0; i < sizeof(k_classes) / sizeof(k_classes[0]); i++) {
        s_hash = s_nan = FNV0;
        k_classes[i].run();
        snprintf(text, sizeof(text), "%s %016llx", k_classes[i].name, (unsigned long long)(k_classes[i].nan_bits ? s_nan : s_hash));
        line(user, text);
    }
    g_fp_control_word = cw;
    g_fp_cc = cc;
    arith_invalid_since();
}

int arith_invalid_since(void)
{
#if defined(_M_X64) || defined(_M_IX86) || defined(__x86_64__) || defined(__i386__)
    unsigned v = _mm_getcsr();
    if (!(v & 1u)) return 0;
    _mm_setcsr(v & ~1u);
    return 1;
#elif defined(__aarch64__)
    uint64_t v;
    __asm__ volatile("mrs %0, fpsr" : "=r"(v));
    if (!(v & 1u)) return 0;
    v &= ~(uint64_t)1;
    __asm__ volatile("msr fpsr, %0" : : "r"(v));
    return 1;
#else
    return 0;
#endif
}
