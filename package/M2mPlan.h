/* SPDX-License-Identifier: MIT */
#ifndef M2M_PLAN_H
#define M2M_PLAN_H
/* From one IOSurfaceAccelerator request to the parameters and packets of the M2M compute shaders. Integer arithmetic only and no
 * kernel dependency; addresses, wiring and submission are M2mScaler.cpp's.
 *
 * Positions and filters follow what Apple's scaler does with the same request (measured bit for bit on its luma output):
 *   downscale:        source position = offset + x * ratio
 *   1:1 and upscale:  source position = offset + (x + 0.5) * ratio - 0.5
 *   chroma of a subsampled axis, scaled: filtered on the luma grid at every second output position (offset by (ratio - 1) / 4 when it
 *                     enlarges), the samples between two chroma samples being their average.
 *                     A source offset counts whole chroma samples, and its fraction at half weight.
 * Taps past the source rectangle repeat its edge. */
#include <stddef.h>
#include <stdint.h>
#include "M2mShaderAbi.h"
#include "M2mShaders.h"
#include "M2mLanczos.h"

enum {M2mVTaps = 9, M2mHTaps = 15, M2mPhases = 32, M2mFilterWords = 2 * M2mPhases * (M2mVTaps + M2mHTaps)};
enum {M2mClassR8, M2mClassRG8, M2mClassR16, M2mClassRG16, M2mClassRGBA8};
struct M2mFormat {uint32_t fourcc; uint8_t planes, cls[2], lowBits, subX, subY;};
static constexpr uint32_t m2mCC(const char (&s)[5]) {return uint32_t(uint8_t(s[0])) << 24 | uint32_t(uint8_t(s[1])) << 16 | uint32_t(uint8_t(s[2])) << 8 | uint8_t(s[3]);}
static inline const M2mFormat *m2mFormat(uint32_t fourcc)
{
    M2M_RO static const M2mFormat table[] = {
        {m2mCC("420f"), 2, {M2mClassR8, M2mClassRG8}, 0, 2, 2}, {m2mCC("420v"), 2, {M2mClassR8, M2mClassRG8}, 0, 2, 2},
        {m2mCC("422f"), 2, {M2mClassR8, M2mClassRG8}, 0, 2, 1}, {m2mCC("422v"), 2, {M2mClassR8, M2mClassRG8}, 0, 2, 1},
        {m2mCC("444f"), 2, {M2mClassR8, M2mClassRG8}, 0, 1, 1}, {m2mCC("444v"), 2, {M2mClassR8, M2mClassRG8}, 0, 1, 1},
        {m2mCC("xf20"), 2, {M2mClassR16, M2mClassRG16}, 6, 2, 2}, {m2mCC("x420"), 2, {M2mClassR16, M2mClassRG16}, 6, 2, 2},
        {m2mCC("xf22"), 2, {M2mClassR16, M2mClassRG16}, 6, 2, 1}, {m2mCC("x422"), 2, {M2mClassR16, M2mClassRG16}, 6, 2, 1},
        {m2mCC("xf44"), 2, {M2mClassR16, M2mClassRG16}, 6, 1, 1}, {m2mCC("x444"), 2, {M2mClassR16, M2mClassRG16}, 6, 1, 1},
        {m2mCC("L008"), 1, {M2mClassR8, 0}, 0, 1, 1}, {m2mCC("L016"), 1, {M2mClassR16, 0}, 0, 1, 1},
        {m2mCC("BGRA"), 1, {M2mClassRGBA8, 0}, 0, 1, 1},
    };
    for (const M2mFormat &f : table) if (f.fourcc == fourcc) return &f;
    return nullptr;
}
struct M2mPlane {uint64_t gpu; uint32_t stride, width, height;};   /* width and height in elements */
struct M2mSurface {uint32_t width, height; M2mPlane plane[2];};
struct M2mJob {
    const M2mFormat *format;
    M2mSurface src, dst;
    uint64_t sx, sy, sw, sh;         /* source rectangle, 16.16 */
    uint32_t dx, dy, dw, dh;
    uint32_t transform;              /* bit 0 flip vertically, bit 1 flip horizontally, bit 2 rotate 90 degrees clockwise first */
    bool fill;
    uint16_t fillValue[4];           /* alpha, luma or red, Cb or green, Cr or blue */
    const uint32_t *filter;          /* null, or V chroma, V luma, H chroma, H luma: [tap][phase], 4.12 in the low 16 bits */
};
/* One axis of one filter: 32 phases of up to 16 taps, the first at `first` from the centre element. */
struct M2mBank {int32_t first; uint32_t count; int16_t c[M2mPhases][M2mTableTaps];};

/* The client's coefficients of one axis, without the taps no phase uses. */
static inline bool m2mCustomBank(const uint32_t *in, uint32_t taps, M2mBank *out)
{
    uint32_t lo = taps, hi = 0;
    for (uint32_t t = 0; t < taps; ++t) for (uint32_t p = 0; p < M2mPhases; ++p) if (int16_t(in[t * M2mPhases + p])) {if (t < lo) lo = t; hi = t;}
    if (lo > hi) return false;
    *out = M2mBank{};
    out->first = int32_t(lo) - int32_t(taps / 2);
    out->count = hi - lo + 1;
    for (uint32_t t = lo; t <= hi; ++t) for (uint32_t p = 0; p < M2mPhases; ++p) out->c[p][t - lo] = int16_t(in[t * M2mPhases + p]);
    return true;
}
/* Without client coefficients: Lanczos-2, widened by the ratio when it reduces. ratio: source per destination element, 16.16, at most 4. */
static inline bool m2mDefaultBank(uint64_t ratio, M2mBank *out)
{
    const int64_t scale = ratio > 65536 ? int64_t(ratio) : 65536, shift = (scale - 65536) / 2;   /* 16.16 */
    if (scale > 4 * 65536) return false;
    const int32_t first = int32_t((shift - 2 * scale - 32768 + 65535) >> 16);
    *out = M2mBank{};
    out->first = first;
    out->count = M2mTableTaps;
    for (int32_t p = 0; p < int32_t(M2mPhases); ++p) {
        const int64_t frac = int64_t(p >= 16 ? p - 32 : p) * 2048;
        int32_t w[M2mTableTaps], sum = 0, best = 0;
        for (int32_t t = 0; t < int32_t(M2mTableTaps); ++t) {
            int64_t d = int64_t(first + t) * 65536 - frac - shift; if (d < 0) d = -d;
            const int64_t at = d * (M2mLanczosSteps * 256) / scale;          /* kernel position in 1/256 table steps */
            const int64_t i = at >> 8, r = at & 255;
            w[t] = i >= M2mLanczosEntries - 1 ? 0 : int32_t((m2m_lanczos2[i] * (256 - r) + m2m_lanczos2[i + 1] * r) >> 8);
            sum += w[t];
            if (w[t] > w[best]) best = t;
        }
        int32_t total = 0;
        for (int32_t t = 0; t < int32_t(M2mTableTaps); ++t) {
            const int64_t n = int64_t(w[t]) * 4096 * 2 + (w[t] < 0 ? -sum : sum);
            out->c[p][t] = int16_t(n / (2 * int64_t(sum)));
            total += out->c[p][t];
        }
        out->c[p][best] = int16_t(out->c[p][best] + 4096 - total);
    }
    return true;
}
/* Table rows of an axis whose samples lie on every second element of the grid the filter works on: row = phase + 32 * (centre odd). */
static inline void m2mHalfBank(const M2mBank &in, int32_t *first, uint32_t *count, int16_t (*rows)[M2mTableTaps])
{
    const int32_t lo = in.first >> 1, hi = (in.first + int32_t(in.count) - 1 + 2) >> 1;
    *first = lo; *count = uint32_t(hi - lo + 1);
    for (uint32_t parity = 0; parity < 2; ++parity) for (uint32_t p = 0; p < M2mPhases; ++p) for (uint32_t t = 0; t < in.count; ++t) {
        const int32_t o = in.first + int32_t(t) + int32_t(parity), c = in.c[p][t], a = (o >> 1) - lo;
        if (o & 1) {rows[parity * 32 + p][a] = int16_t(rows[parity * 32 + p][a] + c / 2); rows[parity * 32 + p][a + 1] = int16_t(rows[parity * 32 + p][a + 1] + c - c / 2);}
        else rows[parity * 32 + p][a] = int16_t(rows[parity * 32 + p][a] + c);
    }
}
/* The taps of an axis read from its far end. */
static inline void m2mReverse(int32_t *first, uint32_t count, int16_t (*rows)[M2mTableTaps])
{
    *first = -(*first + int32_t(count) - 1);
    for (uint32_t r = 0; r < M2mTableRows; ++r) for (uint32_t a = 0, b = count - 1; a < b; ++a, --b) {const int16_t t = rows[r][a]; rows[r][a] = rows[r][b]; rows[r][b] = t;}
}
struct M2mAxis {uint32_t step, clamp0, clamp1, taps; int32_t off, first; bool half;};
/* n: output elements of the whole picture along this source axis; off, len: source rectangle (16.16); sub: subsampling of this plane;
 * limit: elements of the source plane on this axis. */
static inline bool m2mAxis(uint32_t n, uint64_t off, uint64_t len, uint32_t sub, uint32_t limit, const M2mBank &bank, M2mAxis *a, int16_t (*rows)[M2mTableTaps])
{
    const uint64_t step = (len << 8) / n;                    /* 8.24 */
    const bool reduce = len > uint64_t(n) << 16;
    a->half = sub == 2 && len != uint64_t(n) << 16;
    const uint64_t s = a->half ? step * 2 : step;
    if (!s || s >> 32) return false;
    a->step = uint32_t(s);
    int64_t at = int64_t(off);
    if (sub == 2) at = a->half ? int64_t(off & ~uint64_t(0x1ffff)) + int64_t(off & 0xffff) / 2 : at / 2;
    if (!reduce) at += (int64_t(step >> 8) - 65536) / (sub == 2 ? 4 : 2);
    a->off = int32_t(at);
    const uint32_t first = uint32_t(off >> 16), last = first + uint32_t((len + 65535) >> 16);   /* luma elements, end exclusive */
    a->clamp0 = first / sub;
    a->clamp1 = (last + sub - 1) / sub - 1;
    if (a->clamp0 >= limit) return false;
    if (a->clamp1 >= limit) a->clamp1 = limit - 1;
    if (a->half) m2mHalfBank(bank, &a->first, &a->taps, rows);
    else {
        a->first = bank.first; a->taps = bank.count;
        for (uint32_t p = 0; p < M2mPhases; ++p) for (uint32_t t = 0; t < bank.count; ++t) rows[p][t] = bank.c[p][t];
    }
    return a->taps && a->taps <= M2mTableTaps;
}
/* Parameters of one plane and its coefficient table (M2mTableBytes, zeroed by the caller) at GPU address `coef`. */
static inline bool m2mPlan(const M2mJob &j, unsigned plane, const M2mBank bank[2], int16_t (*table)[M2mTableTaps], uint64_t coef, uint32_t k[M2mParamDwords])
{
    const M2mFormat &f = *j.format;
    const M2mShader &sh = m2m_shaders[f.cls[plane]];
    const uint32_t subX = plane ? f.subX : 1, subY = plane ? f.subY : 1, bpp = sh.bytesPerElement;
    const M2mPlane &d = j.dst.plane[plane], &s = j.src.plane[plane];
    const uint32_t x0 = j.dx / subX, y0 = j.dy / subY, w = (j.dx + j.dw + subX - 1) / subX - x0, h = (j.dy + j.dh + subY - 1) / subY - y0;
    if (!w || !h || x0 + w > d.width || y0 + h > d.height || (d.gpu & 3) || (d.stride & 3)) return false;
    for (unsigned i = 0; i < M2mParamDwords; ++i) k[i] = 0;
    k[M2mDstBase] = uint32_t(d.gpu); k[M2mDstBase + 1] = uint32_t(d.gpu >> 32);
    k[M2mDstStride] = d.stride; k[M2mDstWordOff] = (x0 * bpp) & ~3u;
    k[M2mDstW] = w; k[M2mDstH] = h; k[M2mDstY] = y0;
    k[M2mFirstSkip] = ((x0 * bpp) & 3) / bpp;
    const uint32_t perWord = 4 / bpp;
    k[M2mGridW] = (k[M2mFirstSkip] + w + perWord - 1) / perWord;
    k[M2mLowBits] = f.lowBits;
    if (j.fill) {
        uint32_t v = 0;
        if (f.cls[plane] == M2mClassRGBA8) v = (j.fillValue[3] & 255u) | (j.fillValue[2] & 255u) << 8 | (j.fillValue[1] & 255u) << 16 | (j.fillValue[0] & 255u) << 24;
        else {
            const uint32_t bits = 8 * sh.bytesPerComponent, mask = (1u << bits) - 1, comps = bpp / sh.bytesPerComponent;
            uint32_t e = 0;
            for (uint32_t c = 0; c < comps; ++c) e |= ((uint32_t(j.fillValue[plane ? 2 + c : 1]) << f.lowBits) & mask) << (bits * c);
            for (uint32_t i = 0; i < perWord; ++i) v |= e << (8 * bpp * i);
        }
        k[M2mFlags] = M2mFlagFill; k[M2mFillWord] = v;
        return true;
    }
    if ((s.gpu & 3) || (s.stride & 3)) return false;
    const bool rot = j.transform & 4;
    M2mAxis ax{}, ay{};
    if (!m2mAxis(rot ? j.dh : j.dw, j.sx, j.sw, subX, s.width, bank[rot ? 0 : 1], &ax, table) ||
        !m2mAxis(rot ? j.dw : j.dh, j.sy, j.sh, subY, s.height, bank[rot ? 1 : 0], &ay, table + M2mTableRows)) return false;
    k[M2mSrcBase] = uint32_t(s.gpu); k[M2mSrcBase + 1] = uint32_t(s.gpu >> 32); k[M2mSrcStride] = s.stride;
    /* Rotated clockwise, output rows follow the source's X axis and output columns its Y axis from the bottom; flips follow. */
    const bool backX = rot ? j.transform & 1 : j.transform & 2, backY = rot ? !(j.transform & 2) : j.transform & 1;
    if (backX) m2mReverse(&ax.first, ax.taps, table);
    if (backY) m2mReverse(&ay.first, ay.taps, table + M2mTableRows);
    k[M2mFlags] = (backX ? M2mFlagReverseX : 0) | (backY ? M2mFlagReverseY : 0) | (rot ? M2mFlagSwap : 0) |
                  (ax.half ? M2mFlagHalfX : 0) | (ay.half ? M2mFlagHalfY : 0);
    k[M2mStepX] = ax.step; k[M2mStepY] = ay.step; k[M2mOffX] = uint32_t(ax.off); k[M2mOffY] = uint32_t(ay.off);
    k[M2mClampX0] = ax.clamp0; k[M2mClampX1] = ax.clamp1; k[M2mClampY0] = ay.clamp0; k[M2mClampY1] = ay.clamp1;
    k[M2mFirstTapX] = uint32_t(ax.first); k[M2mTapsX] = ax.taps; k[M2mFirstTapY] = uint32_t(ay.first); k[M2mTapsY] = ay.taps;
    k[M2mCoefBase] = uint32_t(coef); k[M2mCoefBase + 1] = uint32_t(coef >> 32);
    return true;
}
/* A rectangle this backend can take: inside the surfaces, on whole chroma elements, 1/4 to 4 times the size. */
static inline bool m2mCheck(const M2mJob &j)
{
    const M2mFormat &f = *j.format;
    if (!j.dw || !j.dh || j.dw > 16384 || j.dh > 16384 || uint64_t(j.dx) + j.dw > j.dst.width || uint64_t(j.dy) + j.dh > j.dst.height) return false;
    if (j.dx % f.subX || j.dy % f.subY) return false;
    if (j.fill) return true;
    if (j.transform > 7 || !j.sw || !j.sh || j.sw > uint64_t(16384) << 16 || j.sh > uint64_t(16384) << 16 ||
        j.sx + j.sw > uint64_t(j.src.width) << 16 || j.sy + j.sh > uint64_t(j.src.height) << 16 || j.sx > uint64_t(16384) << 16 || j.sy > uint64_t(16384) << 16) return false;
    const bool rot = j.transform & 4;
    if (rot && j.filter) return false;
    const uint64_t w = uint64_t(rot ? j.dh : j.dw) << 16, h = uint64_t(rot ? j.dw : j.dh) << 16;
    if (f.cls[0] == M2mClassRGBA8 && (j.sw != w || j.sh != h || ((j.sx | j.sy) & 0xffff))) return false;   /* Apple scales RGB through a transfer curve */
    return j.sw <= 4 * w && j.sh <= 4 * h && w <= 4 * j.sw && h <= 4 * j.sh;
}
/* Both filters of one plane by output axis: vertical in bank[0], horizontal in bank[1] (a rotation comes before the filters). */
static inline bool m2mBanks(const M2mJob &j, unsigned plane, M2mBank bank[2])
{
    if (j.filter) {
        const uint32_t *base = j.filter, vSize = M2mVTaps * M2mPhases, hSize = M2mHTaps * M2mPhases;
        return m2mCustomBank(base + (plane ? 0 : vSize), M2mVTaps, &bank[0]) && m2mCustomBank(base + 2 * vSize + (plane ? 0 : hSize), M2mHTaps, &bank[1]);
    }
    const bool rot = j.transform & 4;
    return m2mDefaultBank((rot ? j.sw : j.sh) / j.dh, &bank[0]) && m2mDefaultBank((rot ? j.sh : j.sw) / j.dw, &bank[1]);
}
/* Words of one plane's dispatch: the shader binding, the constants with the shader's immediates after them, and the grid. */
static inline size_t m2mEmit(const M2mFormat &f, unsigned plane, uint64_t code, const uint32_t k[M2mParamDwords], uint32_t *out, size_t room);
static inline uint32_t m2mParity(uint32_t v) {v ^= v >> 16; v ^= v >> 8; v ^= v >> 4; return (0x9669u >> (v & 15)) & 1;}
static inline uint32_t m2mPkt7(uint32_t op, uint32_t count) {return 0x70000000u | count | m2mParity(count) << 15 | (op & 0x7f) << 16 | m2mParity(op) << 23;}
static inline size_t m2mEmit(const M2mFormat &f, unsigned plane, uint64_t code, const uint32_t k[M2mParamDwords], uint32_t *out, size_t room)
{
    const M2mShader &s = m2m_shaders[f.cls[plane]];
    const size_t dispatch = sizeof m2m_dispatch / 4, need = s.bindWords + 4 + s.immDwords + dispatch;
    if (need > room) return 0;
    size_t n = 0;
    for (uint32_t i = 0; i < s.bindWords; ++i) out[n++] = s.bind[i];
    out[s.bindBase] = uint32_t(code); out[s.bindBase + 2] = uint32_t(code >> 32);
    /* the shader preload that ends the binding names the same address in its last two words */
    out[n - 2] = uint32_t(code); out[n - 1] = uint32_t(code >> 32);
    if (s.immDwords) {
        out[n++] = m2mPkt7(0x34, 3 + s.immDwords);                               /* CP_LOAD_STATE6_FRAG */
        out[n++] = (m2m_dispatch[1] & ~0xffc03fffu) | s.immDword / 4 | (s.immDwords / 4) << 22;
        out[n++] = 0; out[n++] = 0;
        for (uint32_t i = 0; i < s.immDwords; ++i) out[n++] = s.imm[i];
    }
    const uint32_t gx = (k[M2mGridW] + M2mLocalX - 1) / M2mLocalX, gy = (k[M2mDstH] + M2mLocalY - 1) / M2mLocalY;
    for (size_t i = 0; i < dispatch; ++i) {
        uint32_t w = m2m_dispatch[i];
        if (i >= 4 && i < 4 + size_t(M2mParamDwords)) w = k[i - 4];
        else if (w == 0xaaaa0001u) w = gx * M2mLocalX;
        else if (w == 0xaaaa0002u) w = gy * M2mLocalY;
        else if (w == 0xaaaa0003u) w = gx;
        else if (w == 0xaaaa0004u) w = gy;
        out[n++] = w;
    }
    return n;
}
#endif
