/* SPDX-License-Identifier: MIT */
/* M2M scaler compute shader, built as NIR and compiled by Mesa's ir3 for the A740. One invocation writes one 32-bit word of the
 * destination plane. The filter arithmetic is the one measured on Apple's M2M scaler (reports/m2m-scaler.md):
 *   k = floor(p * 32 + 0.5), centre = (k + 16) >> 5, phase = k & 31, out = sum V[phase][i] * sum H[phase][j] * src, rounded once.
 * All memory is read and written by GPU address (ldg/stg): there are no descriptors. */
#pragma once
#include "compiler/nir/nir.h"
#include "compiler/nir/nir_builder.h"
#include "M2mShaderAbi.h"

struct M2mClass {const char *name; unsigned comps, bytes;};   /* components per element, bytes per component */
static const M2mClass kClasses[M2mFilterShaders] = {{"R8", 1, 1}, {"RG8", 2, 1}, {"R16", 1, 2}, {"RG16", 2, 2}, {"RGBA8", 4, 1}};

struct Gen {
    nir_builder *b; M2mClass k; unsigned bpp, ppw;
    nir_def *i(int v) {return nir_imm_int(b, v);}
    nir_def *u(unsigned dword) {return nir_load_const_ir3(b, 1, 32, i(0), .base = int(dword));}
    nir_def *addr(unsigned dword, nir_def *off) {return nir_iadd(b, nir_pack_64_2x32_split(b, u(dword), u(dword + 1)), nir_u2u64(b, off));}
    nir_def *load(unsigned base, nir_def *off, unsigned n) {return nir_load_global(b, n, 32, addr(base, off), .align_mul = 4, .access = ACCESS_CAN_REORDER);}
    nir_def *shl(nir_def *a, nir_def *s) {return nir_ishl(b, a, s);}
    nir_def *field(nir_def *w, unsigned bit, unsigned bits) {return nir_ubitfield_extract_imm(b, w, bit, bits);}
};

/* Components of the element at (x, y), one word read; x and y already clamped. */
static nir_def *fetch(Gen &g, nir_def *x, nir_def *rowOff)
{
    nir_builder *b = g.b;
    nir_def *byte = nir_iadd(b, rowOff, nir_imul_imm(b, x, g.bpp));
    nir_def *w = g.load(M2mSrcBase, nir_iand_imm(b, byte, ~3u), 1);
    w = nir_ushr(b, w, nir_ishl_imm(b, nir_iand_imm(b, byte, 3), 3));
    nir_def *c[4];
    for (unsigned n = 0; n < g.k.comps; ++n) c[n] = nir_u2f32(b, g.field(w, n * 8 * g.k.bytes, 8 * g.k.bytes));
    return nir_vec(b, c, g.k.comps);
}
static nir_def *coef(Gen &g, nir_def *word, unsigned half)
{
    nir_builder *b = g.b;
    return nir_i2f32(b, half ? nir_ishr_imm(b, word, 16) : nir_ishr_imm(b, nir_ishl_imm(b, word, 16), 16));
}
/* The 16 coefficients of one table row in two vectors; the second is read only when more than 8 taps use it. */
static void coefs(Gen &g, nir_def *off, nir_def *taps, nir_def *out[2])
{
    nir_builder *b = g.b;
    out[0] = g.load(M2mCoefBase, off, 4);
    nir_def *none = nir_imm_zero(b, 4, 32);
    nir_push_if(b, nir_ult(b, g.i(8), taps));
    nir_def *more = g.load(M2mCoefBase, nir_iadd_imm(b, off, 16), 4);
    nir_pop_if(b, NULL);
    out[1] = nir_if_phi(b, more, none);
}
/* Word n (0..7) of the two vectors. */
static nir_def *pick(Gen &g, nir_def *const v[2], nir_def *n)
{
    nir_builder *b = g.b;
    nir_def *hi = nir_test_mask(b, n, 4), *two = nir_test_mask(b, n, 2), *one = nir_test_mask(b, n, 1), *q[4];
    for (unsigned c = 0; c < 4; ++c) q[c] = nir_bcsel(b, hi, nir_channel(b, v[1], c), nir_channel(b, v[0], c));
    return nir_bcsel(b, two, nir_bcsel(b, one, q[3], q[2]), nir_bcsel(b, one, q[1], q[0]));
}
/* Position of output index n on one axis: centre element and table row. */
static void locate(Gen &g, nir_def *n, unsigned step, unsigned off, unsigned halfFlag, nir_def **centre, nir_def **row)
{
    nir_builder *b = g.b;
    nir_def *p = nir_fadd(b, nir_fmul(b, nir_u2f32(b, n), nir_fmul_imm(b, nir_u2f32(b, g.u(step)), 1.0 / 16777216.0)),
                          nir_fmul_imm(b, nir_i2f32(b, g.u(off)), 1.0 / 65536.0));
    nir_def *k = nir_f2i32(b, nir_ffloor(b, nir_fadd_imm(b, nir_fmul_imm(b, p, 32.0), 0.5)));
    nir_def *c = nir_ishr_imm(b, nir_iadd_imm(b, k, 16), 5), *r = nir_iand_imm(b, k, 31);
    nir_def *hr = nir_test_mask(b, g.u(M2mFlags), halfFlag);
    *row = nir_bcsel(b, hr, nir_iadd(b, r, nir_ishl_imm(b, nir_iand_imm(b, c, 1), 5)), r);
    *centre = nir_bcsel(b, hr, nir_ishr_imm(b, c, 1), c);
}
static nir_shader *m2m_build(const nir_shader_compiler_options *o, const M2mClass &k)
{
    nir_builder bs = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, o, "m2m-%s", k.name), *b = &bs;
    b->shader->info.workgroup_size[0] = M2mLocalX; b->shader->info.workgroup_size[1] = M2mLocalY; b->shader->info.workgroup_size[2] = 1;
    Gen g{b, k, k.comps * k.bytes, 4 / (k.comps * k.bytes)};
    const glsl_type *vecT = glsl_vector_type(GLSL_TYPE_FLOAT, k.comps);
    nir_def *wg = nir_load_workgroup_id(b), *li = nir_load_local_invocation_id(b);
    nir_def *gx = nir_iadd(b, nir_imul_imm(b, nir_channel(b, wg, 0), M2mLocalX), nir_channel(b, li, 0));
    nir_def *gy = nir_iadd(b, nir_imul_imm(b, nir_channel(b, wg, 1), M2mLocalY), nir_channel(b, li, 1));
    nir_push_if(b, nir_iand(b, nir_ult(b, gx, g.u(M2mGridW)), nir_ult(b, gy, g.u(M2mDstH))));
    nir_def *dstOff = nir_iadd(b, nir_iadd(b, nir_imul(b, nir_iadd(b, gy, g.u(M2mDstY)), g.u(M2mDstStride)), g.u(M2mDstWordOff)),
                               nir_ishl_imm(b, gx, 2));
    nir_variable *px = nir_local_variable_create(b->impl, glsl_uint_type(), "px"), *word = nir_local_variable_create(b->impl, glsl_uint_type(), "word"),
                 *mask = nir_local_variable_create(b->impl, glsl_uint_type(), "mask");
    nir_store_var(b, px, g.i(0), 1); nir_store_var(b, word, g.i(0), 1); nir_store_var(b, mask, g.i(0), 1);
    nir_push_loop(b);
    {
        nir_def *n = nir_load_var(b, px);
        nir_break_if(b, nir_uge_imm(b, n, g.ppw));
        nir_store_var(b, px, nir_iadd_imm(b, n, 1), 1);
        /* Output column relative to the destination rectangle; before its left edge it wraps to a large number. */
        nir_def *X = nir_isub(b, nir_iadd(b, nir_imul_imm(b, gx, g.ppw), n), g.u(M2mFirstSkip)), *Y = gy;
        nir_push_if(b, nir_ult(b, X, g.u(M2mDstW)));
        nir_def *flags = g.u(M2mFlags), *value;
        nir_push_if(b, nir_test_mask(b, flags, M2mFlagFill));
        nir_def *filled = g.u(M2mFillWord);
        if (g.ppw > 1) filled = nir_ushr(b, filled, nir_imul_imm(b, n, 8 * g.bpp));
        nir_push_else(b, NULL);
        {
            nir_def *swap = nir_test_mask(b, flags, M2mFlagSwap);
            nir_def *un = nir_bcsel(b, swap, Y, X), *vn = nir_bcsel(b, swap, X, Y);
            nir_def *cx, *rx, *cy, *ry;
            locate(g, un, M2mStepX, M2mOffX, M2mFlagHalfX, &cx, &rx);
            locate(g, vn, M2mStepY, M2mOffY, M2mFlagHalfY, &cy, &ry);
            /* A reversed axis is read from its other end (its table rows hold the taps in reverse). */
            cx = nir_bcsel(b, nir_test_mask(b, flags, M2mFlagReverseX), nir_isub(b, nir_iadd(b, g.u(M2mClampX0), g.u(M2mClampX1)), cx), cx);
            cy = nir_bcsel(b, nir_test_mask(b, flags, M2mFlagReverseY), nir_isub(b, nir_iadd(b, g.u(M2mClampY0), g.u(M2mClampY1)), cy), cy);
            nir_def *x0 = nir_iadd(b, cx, g.u(M2mFirstTapX)), *y0 = nir_iadd(b, cy, g.u(M2mFirstTapY));
            nir_def *nx = g.u(M2mTapsX), *hOff = nir_ishl_imm(b, rx, 5), *vOff = nir_iadd_imm(b, nir_ishl_imm(b, ry, 5), M2mVTable);
            nir_def *cf[2], *vf[2];
            coefs(g, hOff, nx, cf);
            coefs(g, vOff, g.u(M2mTapsY), vf);
            /* The row window [x0, x0 + taps) inside the clamp range, with room for the four words read from its last taps. */
            nir_def *inside = nir_iand(b, nir_ige(b, x0, g.u(M2mClampX0)), nir_ige(b, g.u(M2mClampX1), nir_iadd(b, x0, nir_iadd_imm(b, nx, int(16 / g.bpp)))));
            nir_variable *acc = nir_local_variable_create(b->impl, vecT, "acc"), *t = nir_local_variable_create(b->impl, glsl_uint_type(), "t");
            nir_store_var(b, acc, nir_imm_zero(b, k.comps, 32), (1u << k.comps) - 1); nir_store_var(b, t, g.i(0), 1);
            nir_push_loop(b);
            {
                nir_def *tn = nir_load_var(b, t);
                nir_break_if(b, nir_uge(b, tn, g.u(M2mTapsY)));
                nir_store_var(b, t, nir_iadd_imm(b, tn, 1), 1);
                nir_def *vc = nir_i2f32(b, nir_ishr_imm(b, nir_ishl(b, pick(g, vf, nir_ushr_imm(b, tn, 1)), nir_bcsel(b, nir_test_mask(b, tn, 1), g.i(0), g.i(16))), 16));
                nir_def *sy = nir_imax(b, nir_imin(b, nir_iadd(b, y0, tn), g.u(M2mClampY1)), g.u(M2mClampY0));
                nir_def *rowOff = nir_imul(b, sy, g.u(M2mSrcStride));
                nir_variable *row = nir_local_variable_create(b->impl, vecT, "row");
                nir_store_var(b, row, nir_imm_zero(b, k.comps, 32), (1u << k.comps) - 1);
                nir_push_if(b, inside);
                {
                    nir_def *byte = nir_iadd(b, rowOff, nir_imul_imm(b, x0, g.bpp)), *base = nir_iand_imm(b, byte, ~3u);
                    nir_def *sh = nir_ishl_imm(b, nir_iand_imm(b, byte, 3), 3), *back = nir_isub_imm(b, 32, sh);
                    /* As many taps as four words hold wherever the first one starts in its word. */
                    const bool aligned = g.bpp == 4;
                    const unsigned words = aligned ? 4 : 3, taps = words * 4 / g.bpp, groups = (M2mTableTaps + taps - 1) / taps;
                    for (unsigned c = 0; c < groups; ++c) {
                        if (c) nir_push_if(b, nir_ult(b, g.i(int(c * taps)), nx));
                        nir_def *w = g.load(M2mSrcBase, nir_iadd_imm(b, base, c * words * 4), 4), *a[4];
                        for (unsigned n2 = 0; n2 < words; ++n2) {
                            a[n2] = nir_channel(b, w, n2);
                            if (!aligned) a[n2] = nir_bcsel(b, nir_ieq_imm(b, sh, 0), a[n2],
                                nir_ior(b, nir_ushr(b, a[n2], sh), nir_ishl(b, nir_channel(b, w, n2 + 1), back)));
                        }
                        nir_def *sum = nir_load_var(b, row);
                        for (unsigned j = 0; j < taps && c * taps + j < M2mTableTaps; ++j) {
                            nir_def *comp[4];
                            for (unsigned m = 0; m < k.comps; ++m) {
                                const unsigned at = j * g.bpp + m * k.bytes;
                                comp[m] = nir_u2f32(b, g.field(a[at / 4], (at & 3) * 8, 8 * k.bytes));
                            }
                            const unsigned h = c * taps + j;
                            nir_def *hc = coef(g, nir_channel(b, cf[h / 8], (h % 8) / 2), h & 1);
                            sum = nir_fadd(b, sum, nir_fmul(b, nir_vec(b, comp, k.comps), nir_replicate(b, hc, k.comps)));
                        }
                        nir_store_var(b, row, sum, (1u << k.comps) - 1);
                    }
                    for (unsigned c = 1; c < groups; ++c) nir_pop_if(b, NULL);
                }
                nir_push_else(b, NULL);
                {
                    nir_variable *h = nir_local_variable_create(b->impl, glsl_uint_type(), "h"); nir_store_var(b, h, g.i(0), 1);
                    nir_push_loop(b);
                    {
                        nir_def *hn = nir_load_var(b, h);
                        nir_break_if(b, nir_uge(b, hn, nx));
                        nir_store_var(b, h, nir_iadd_imm(b, hn, 1), 1);
                        nir_def *sx = nir_imax(b, nir_imin(b, nir_iadd(b, x0, hn), g.u(M2mClampX1)), g.u(M2mClampX0));
                        nir_def *hw = pick(g, cf, nir_ushr_imm(b, hn, 1));
                        nir_def *hc = nir_i2f32(b, nir_ishr_imm(b, nir_ishl(b, hw, nir_bcsel(b, nir_test_mask(b, hn, 1), g.i(0), g.i(16))), 16));
                        nir_store_var(b, row, nir_fadd(b, nir_load_var(b, row), nir_fmul(b, fetch(g, sx, rowOff), nir_replicate(b, hc, k.comps))), (1u << k.comps) - 1);
                    }
                    nir_pop_loop(b, NULL);
                }
                nir_pop_if(b, NULL);
                nir_store_var(b, acc, nir_fadd(b, nir_load_var(b, acc), nir_fmul(b, nir_load_var(b, row), nir_replicate(b, vc, k.comps))), (1u << k.comps) - 1);
            }
            nir_pop_loop(b, NULL);
            /* 4.12 times 4.12 coefficients; samples with unused low bits (10 bit in 16) are rounded to their own step. */
            nir_def *lsb = g.u(M2mLowBits), *limit = nir_ushr(b, g.i(k.bytes == 1 ? 255 : 65535), lsb);
            nir_def *scale = nir_fdiv(b, nir_imm_float(b, 1.0f / 16777216.0f), nir_u2f32(b, nir_ishl(b, g.i(1), lsb)));
            nir_def *packed = NULL;
            for (unsigned m = 0; m < k.comps; ++m) {
                nir_def *v = nir_fmul(b, nir_channel(b, nir_load_var(b, acc), m), scale);
                nir_def *q = nir_f2i32(b, nir_ffloor(b, nir_fadd_imm(b, nir_fadd(b, nir_fmul(b, v, g.u(M2mGain)), g.u(M2mBias)), 0.5)));
                q = nir_ishl(b, nir_imax(b, nir_imin(b, q, limit), g.i(0)), lsb);
                q = nir_ishl_imm(b, q, m * 8 * k.bytes);
                packed = packed ? nir_ior(b, packed, q) : q;
            }
            value = packed;
        }
        nir_pop_if(b, NULL);
        value = nir_if_phi(b, filled, value);
        nir_def *at = nir_imul_imm(b, n, 8 * g.bpp), *full = g.i(g.bpp == 4 ? -1 : int((1u << (8 * g.bpp)) - 1));
        nir_store_var(b, word, nir_ior(b, nir_load_var(b, word), nir_ishl(b, nir_iand(b, value, full), at)), 1);
        nir_store_var(b, mask, nir_ior(b, nir_load_var(b, mask), nir_ishl(b, full, at)), 1);
        nir_pop_if(b, NULL);
    }
    nir_pop_loop(b, NULL);
    /* A word only partly inside the rectangle keeps its other bytes. */
    nir_def *m = nir_load_var(b, mask), *w = nir_load_var(b, word);
    nir_push_if(b, nir_ine_imm(b, m, -1));
    nir_def *kept = nir_ior(b, w, nir_iand(b, g.load(M2mDstBase, dstOff, 1), nir_inot(b, m)));
    nir_push_else(b, NULL); nir_pop_if(b, NULL);
    w = nir_if_phi(b, kept, w);
    nir_store_global(b, w, g.addr(M2mDstBase, dstOff), .align_mul = 4, .write_mask = 1);
    nir_pop_if(b, NULL);
    return b->shader;
}
/* Whole-element copy with any of the eight flips and rotations: what a filter with one unit tap gives, without the filter. */
static nir_shader *m2m_build_copy(const nir_shader_compiler_options *o, unsigned bpp)
{
    nir_builder bs = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, o, "m2m-copy%u", bpp), *b = &bs;
    b->shader->info.workgroup_size[0] = M2mLocalX; b->shader->info.workgroup_size[1] = M2mLocalY; b->shader->info.workgroup_size[2] = 1;
    Gen g{b, M2mClass{"copy", 1, bpp}, bpp, 4 / bpp};
    nir_def *wg = nir_load_workgroup_id(b), *li = nir_load_local_invocation_id(b);
    nir_def *gx = nir_iadd(b, nir_imul_imm(b, nir_channel(b, wg, 0), M2mLocalX), nir_channel(b, li, 0));
    nir_def *gy = nir_iadd(b, nir_imul_imm(b, nir_channel(b, wg, 1), M2mLocalY), nir_channel(b, li, 1));
    nir_push_if(b, nir_iand(b, nir_ult(b, gx, g.u(M2mGridW)), nir_ult(b, gy, g.u(M2mDstH))));
    nir_def *dstOff = nir_iadd(b, nir_iadd(b, nir_imul(b, nir_iadd(b, gy, g.u(M2mDstY)), g.u(M2mDstStride)), g.u(M2mDstWordOff)), nir_ishl_imm(b, gx, 2));
    nir_def *flags = g.u(M2mFlags), *skip = g.u(M2mFirstSkip), *swap = nir_test_mask(b, flags, M2mFlagSwap);
    nir_def *first = nir_isub(b, nir_imul_imm(b, gx, g.ppw), skip);          /* output column of this word's first element; negative left of the rectangle */
    nir_def *backX = nir_test_mask(b, flags, M2mFlagReverseX), *backY = nir_test_mask(b, flags, M2mFlagReverseY);
    /* The rows of an upright copy whose words lie on the source's words are read one word at a time. */
    nir_def *straight = nir_iand(b, nir_ieq_imm(b, nir_iand_imm(b, flags, M2mFlagSwap | M2mFlagReverseX), 0),
                                 nir_ieq_imm(b, nir_ior(b, skip, nir_iand_imm(b, nir_imul_imm(b, g.u(M2mOffX), bpp), 3)), 0));
    nir_def *full = g.i(bpp == 4 ? -1 : int((1u << (8 * bpp)) - 1));
    nir_push_if(b, straight);
    nir_def *sy = nir_bcsel(b, backY, nir_isub(b, g.u(M2mOffY), gy), nir_iadd(b, g.u(M2mOffY), gy));
    nir_def *whole = g.load(M2mSrcBase, nir_iadd(b, nir_imul(b, sy, g.u(M2mSrcStride)), nir_imul_imm(b, nir_iadd(b, g.u(M2mOffX), first), bpp)), 1);
    nir_push_else(b, NULL);
    nir_def *packed = NULL;
    for (unsigned n = 0; n < g.ppw; ++n) {
        /* Elements outside the rectangle read its nearest column; the mask below drops them. */
        nir_def *X = nir_imax(b, nir_imin(b, nir_iadd_imm(b, first, n), nir_iadd_imm(b, g.u(M2mDstW), -1)), g.i(0));
        nir_def *un = nir_bcsel(b, swap, gy, X), *vn = nir_bcsel(b, swap, X, gy);
        nir_def *sx = nir_iadd(b, g.u(M2mOffX), nir_bcsel(b, backX, nir_ineg(b, un), un)), *s = nir_iadd(b, g.u(M2mOffY), nir_bcsel(b, backY, nir_ineg(b, vn), vn));
        nir_def *byte = nir_iadd(b, nir_imul(b, s, g.u(M2mSrcStride)), nir_imul_imm(b, sx, bpp));
        nir_def *w = g.load(M2mSrcBase, nir_iand_imm(b, byte, ~3u), 1);
        if (bpp < 4) w = nir_ishl_imm(b, nir_iand(b, nir_ushr(b, w, nir_ishl_imm(b, nir_iand_imm(b, byte, 3), 3)), full), 8 * bpp * n);
        packed = packed ? nir_ior(b, packed, w) : w;
    }
    nir_pop_if(b, NULL);
    nir_def *word = nir_iand(b, nir_if_phi(b, whole, packed), g.u(M2mFillWord));     /* the bits a sample of this format has */
    nir_def *mask = g.i(-1);
    if (g.ppw > 1) {
        mask = g.i(0);
        for (unsigned n = 0; n < g.ppw; ++n) mask = nir_ior(b, mask, nir_bcsel(b, nir_ult(b, nir_iadd_imm(b, first, n), g.u(M2mDstW)), g.i(int((bpp == 2 ? 0xffffu : 0xffu) << (8 * bpp * n))), g.i(0)));
        nir_push_if(b, nir_ine_imm(b, mask, -1));
        nir_def *kept = nir_ior(b, nir_iand(b, word, mask), nir_iand(b, g.load(M2mDstBase, dstOff, 1), nir_inot(b, mask)));
        nir_push_else(b, NULL); nir_pop_if(b, NULL);
        word = nir_if_phi(b, kept, word);
    }
    nir_store_global(b, word, g.addr(M2mDstBase, dstOff), .align_mul = 4, .write_mask = 1);
    nir_pop_if(b, NULL);
    return b->shader;
}
/* One sample in, one out, between 8 and 10 bit samples and full and video range; any flip or rotation, no scaling. */
static nir_shader *m2m_build_convert(const nir_shader_compiler_options *o)
{
    nir_builder bs = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, o, "m2m-convert"), *b = &bs;
    b->shader->info.workgroup_size[0] = M2mLocalX; b->shader->info.workgroup_size[1] = M2mLocalY; b->shader->info.workgroup_size[2] = 1;
    Gen g{b, M2mClass{"convert", 1, 4}, 4, 1};
    nir_def *wg = nir_load_workgroup_id(b), *li = nir_load_local_invocation_id(b);
    nir_def *gx = nir_iadd(b, nir_imul_imm(b, nir_channel(b, wg, 0), M2mLocalX), nir_channel(b, li, 0));
    nir_def *gy = nir_iadd(b, nir_imul_imm(b, nir_channel(b, wg, 1), M2mLocalY), nir_channel(b, li, 1));
    nir_push_if(b, nir_iand(b, nir_ult(b, gx, g.u(M2mGridW)), nir_ult(b, gy, g.u(M2mDstH))));
    nir_def *dstOff = nir_iadd(b, nir_iadd(b, nir_imul(b, nir_iadd(b, gy, g.u(M2mDstY)), g.u(M2mDstStride)), g.u(M2mDstWordOff)), nir_ishl_imm(b, gx, 2));
    nir_def *how = g.u(M2mConvert), *flags = g.u(M2mFlags), *swap = nir_test_mask(b, flags, M2mFlagSwap);
    nir_def *srcBytes = nir_iand_imm(b, how, 15), *comps = nir_iand_imm(b, nir_ushr_imm(b, how, 4), 15), *dstBytes = nir_iand_imm(b, nir_ushr_imm(b, how, 8), 15);
    /* Samples of a word: 4 of 8 bit or 2 of 16; the sample's number in the row gives its element and its place in it (1 or 2 samples an element). */
    nir_def *perWord = nir_bcsel(b, nir_ieq_imm(b, dstBytes, 1), g.i(4), g.i(2));
    nir_def *pair = nir_iadd_imm(b, comps, -1), *first = nir_isub(b, nir_imul(b, gx, perWord), nir_ishl(b, g.u(M2mFirstSkip), pair));
    nir_def *bits = nir_ishl_imm(b, dstBytes, 3), *srcBits = nir_ishl_imm(b, srcBytes, 3);
    nir_def *full = nir_bcsel(b, nir_ieq_imm(b, dstBytes, 1), g.i(0xff), g.i(0xffff)), *lsb = g.u(M2mLowBits), *limit = nir_ushr(b, full, lsb);
    nir_def *across = nir_ishl(b, g.u(M2mDstW), pair), *word = g.i(0), *mask = g.i(0);
    for (unsigned n = 0; n < 4; ++n) {
        nir_def *s = nir_iadd_imm(b, first, n), *in = nir_iand(b, nir_ult(b, g.i(int(n)), perWord), nir_ult(b, s, across));
        nir_def *c = nir_imax(b, nir_imin(b, s, nir_iadd_imm(b, across, -1)), g.i(0));
        nir_def *X = nir_ushr(b, c, pair), *part = nir_iand(b, c, pair);
        nir_def *un = nir_bcsel(b, swap, gy, X), *vn = nir_bcsel(b, swap, X, gy);
        nir_def *sx = nir_iadd(b, g.u(M2mOffX), nir_bcsel(b, nir_test_mask(b, flags, M2mFlagReverseX), nir_ineg(b, un), un));
        nir_def *sy = nir_iadd(b, g.u(M2mOffY), nir_bcsel(b, nir_test_mask(b, flags, M2mFlagReverseY), nir_ineg(b, vn), vn));
        nir_def *byte = nir_iadd(b, nir_imul(b, sy, g.u(M2mSrcStride)), nir_imul(b, nir_iadd(b, nir_ishl(b, sx, pair), part), srcBytes));
        nir_def *w = nir_ushr(b, g.load(M2mSrcBase, nir_iand_imm(b, byte, ~3u), 1), nir_ishl_imm(b, nir_iand_imm(b, byte, 3), 3));
        w = nir_iand(b, w, nir_iadd_imm(b, nir_ishl(b, g.i(1), srcBits), -1));
        nir_def *q = nir_f2i32(b, nir_ffloor(b, nir_fadd_imm(b, nir_fadd(b, nir_fmul(b, nir_u2f32(b, w), g.u(M2mGain)), g.u(M2mBias)), 0.5)));
        q = nir_ishl(b, nir_imax(b, nir_imin(b, q, limit), g.i(0)), lsb);
        nir_def *at = nir_iand_imm(b, nir_imul_imm(b, bits, n), 31);
        word = nir_ior(b, word, nir_bcsel(b, in, nir_ishl(b, q, at), g.i(0)));
        mask = nir_ior(b, mask, nir_bcsel(b, in, nir_ishl(b, full, at), g.i(0)));
    }
    nir_push_if(b, nir_ine_imm(b, mask, -1));
    nir_def *kept = nir_ior(b, word, nir_iand(b, g.load(M2mDstBase, dstOff, 1), nir_inot(b, mask)));
    nir_push_else(b, NULL); nir_pop_if(b, NULL);
    word = nir_if_phi(b, kept, word);
    nir_store_global(b, word, g.addr(M2mDstBase, dstOff), .align_mul = 4, .write_mask = 1);
    nir_pop_if(b, NULL);
    return b->shader;
}
/* Shader n of m2m_shaders. */
static nir_shader *m2m_build_any(const nir_shader_compiler_options *o, unsigned n)
{
    return n < M2mFilterShaders ? m2m_build(o, kClasses[n]) : n < M2mConvertShader ? m2m_build_copy(o, 1u << (n - M2mFilterShaders)) : m2m_build_convert(o);
}
