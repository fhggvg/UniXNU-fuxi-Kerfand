/* SPDX-License-Identifier: MIT */
#ifndef M2M_SHADER_ABI_H
#define M2M_SHADER_ABI_H
/* Constants of the M2M compute shaders (dword offsets in the shader's constant file) and the layout of the coefficient table. */
enum {
    M2mSrcBase = 0,       /* 64-bit GPU address of the source plane */
    M2mSrcStride = 2,
    M2mFlags = 3,
    M2mDstBase = 4,       /* 64-bit GPU address of the destination plane */
    M2mDstStride = 6,
    M2mDstWordOff = 7,    /* byte offset in a row of the first word touched, 4-byte aligned */
    M2mDstW = 8,          /* destination rectangle in elements */
    M2mDstH = 9,
    M2mDstY = 10,
    M2mFirstSkip = 11,    /* elements of the first word left of the rectangle */
    M2mStepX = 12,        /* source elements per output element, 8.24 */
    M2mStepY = 13,
    M2mOffX = 14,         /* source position of output element 0, signed 16.16 */
    M2mOffY = 15,
    M2mClampX0 = 16,      /* first and last source element that may be read */
    M2mClampX1 = 17,
    M2mClampY0 = 18,
    M2mClampY1 = 19,
    M2mFirstTapX = 20,    /* offset of the first tap from the centre element (signed) */
    M2mTapsX = 21,        /* 1..16 */
    M2mFirstTapY = 22,
    M2mTapsY = 23,
    M2mCoefBase = 24,     /* 64-bit GPU address of the coefficient tables */
    M2mGridW = 26,        /* words per row */
    M2mLowBits = 27,      /* unused low bits of a sample (6 for 10 bit in 16) */
    M2mFillWord = 28,
    /* The copy shaders read M2mOffX and M2mOffY as the whole source element of output element 0 (after a reversal). */
    M2mGain = 29,         /* floats: output sample = gain * source sample + bias, in steps of the output's lowest used bit */
    M2mBias = 30,
    M2mConvert = 31,      /* the conversion shader: bytes of a source sample, | samples an element << 4, | bytes of an output sample << 8 */
    M2mParamDwords = 32
};
enum {
    M2mFlagFill = 1, M2mFlagReverseX = 2, M2mFlagReverseY = 4,   /* source axes read from their far end */
    M2mFlagSwap = 8,                                             /* output rows follow the source's X axis */
    M2mFlagHalfX = 16, M2mFlagHalfY = 32   /* chroma filtered on the luma grid: 64 table rows, centre parity in bit 5 */
};
/* m2m_shaders: one filter shader per element class, one copy shader per element size (1, 2 and 4 bytes), and the conversion between 8 and 10 bit. */
enum {M2mFilterShaders = 5, M2mCopyShaders = 3, M2mConvertShader = M2mFilterShaders + M2mCopyShaders, M2mShaderCount};
enum {
    M2mLocalX = 8, M2mLocalY = 8,
    M2mTableRows = 64, M2mTableTaps = 16,   /* int16 coefficients, 4.12 */
    M2mVTable = M2mTableRows * M2mTableTaps * 2,
    M2mTableBytes = 2 * M2mVTable
};
#endif
