#include "lzma_dec.h"

/*
 * Single-shot buffer-to-buffer LZMA_ALONE decompressor adapted from
 * LZMA SDK 4.40 (Igor Pavlov, public domain / CPL / LGPL).
 */

typedef uint8_t Byte;
typedef uint16_t UInt16;
typedef uint32_t UInt32;
typedef size_t SizeT;
typedef UInt16 CProb;

#define LZMA_BASE_SIZE		1846
#define LZMA_LIT_SIZE		768
#define LZMA_MAX_LC_LP		5
#define LZMA_MAX_PROBS		(LZMA_BASE_SIZE + (LZMA_LIT_SIZE << LZMA_MAX_LC_LP))

#define kNumTopBits		24
#define kTopValue		((UInt32)1 << kNumTopBits)
#define kNumBitModelTotalBits	11
#define kBitModelTotal		(1 << kNumBitModelTotalBits)
#define kNumMoveBits		5

#define RC_READ_BYTE		(*Buffer++)
#define RC_TEST			do { if (Buffer == BufferLim) return LZMA_ERR_DATA; } while (0)
#define RC_INIT(buf, sz) \
	do { \
		int i_; \
		Buffer = (buf); \
		BufferLim = (buf) + (sz); \
		Code = 0; \
		Range = 0xFFFFFFFFu; \
		for (i_ = 0; i_ < 5; i_++) { \
			RC_TEST; \
			Code = (Code << 8) | RC_READ_BYTE; \
		} \
	} while (0)

#define RC_NORMALIZE \
	do { \
		if (Range < kTopValue) { \
			RC_TEST; \
			Range <<= 8; \
			Code = (Code << 8) | RC_READ_BYTE; \
		} \
	} while (0)

#define IfBit0(p) \
	RC_NORMALIZE; \
	bound = (Range >> kNumBitModelTotalBits) * *(p); \
	if (Code < bound)

#define UpdateBit0(p) \
	do { \
		Range = bound; \
		*(p) += (CProb)((kBitModelTotal - *(p)) >> kNumMoveBits); \
	} while (0)

#define UpdateBit1(p) \
	do { \
		Range -= bound; \
		Code -= bound; \
		*(p) -= (CProb)(*(p) >> kNumMoveBits); \
	} while (0)

#define RC_GET_BIT2(p, mi, A0, A1) \
	IfBit0(p) { UpdateBit0(p); mi <<= 1; A0; } \
	else { UpdateBit1(p); mi = (mi + mi) + 1; A1; }

#define RC_GET_BIT(p, mi) RC_GET_BIT2(p, mi, ; , ;)

#define RangeDecoderBitTreeDecode(probs, numLevels, res) \
	do { \
		int i_ = (numLevels); \
		(res) = 1; \
		do { \
			CProb *p_ = (probs) + (res); \
			RC_GET_BIT(p_, (res)); \
		} while (--i_ != 0); \
		(res) -= (1 << (numLevels)); \
	} while (0)

#define kNumPosBitsMax		4
#define kNumPosStatesMax	(1 << kNumPosBitsMax)
#define kLenNumLowBits		3
#define kLenNumLowSymbols	(1 << kLenNumLowBits)
#define kLenNumMidBits		3
#define kLenNumMidSymbols	(1 << kLenNumMidBits)
#define kLenNumHighBits		8
#define kLenNumHighSymbols	(1 << kLenNumHighBits)

#define LenChoice		0
#define LenChoice2		(LenChoice + 1)
#define LenLow			(LenChoice2 + 1)
#define LenMid			(LenLow + (kNumPosStatesMax << kLenNumLowBits))
#define LenHigh			(LenMid + (kNumPosStatesMax << kLenNumMidBits))
#define kNumLenProbs		(LenHigh + kLenNumHighSymbols)

#define kNumStates		12
#define kNumLitStates		7
#define kStartPosModelIndex	4
#define kEndPosModelIndex	14
#define kNumFullDistances	(1 << (kEndPosModelIndex >> 1))
#define kNumPosSlotBits		6
#define kNumLenToPosStates	4
#define kNumAlignBits		4
#define kAlignTableSize		(1 << kNumAlignBits)
#define kMatchMinLen		2

#define IsMatch			0
#define IsRep			(IsMatch + (kNumStates << kNumPosBitsMax))
#define IsRepG0			(IsRep + kNumStates)
#define IsRepG1			(IsRepG0 + kNumStates)
#define IsRepG2			(IsRepG1 + kNumStates)
#define IsRep0Long		(IsRepG2 + kNumStates)
#define PosSlot			(IsRep0Long + (kNumStates << kNumPosBitsMax))
#define SpecPos			(PosSlot + (kNumLenToPosStates << kNumPosSlotBits))
#define Align			(SpecPos + kNumFullDistances - kEndPosModelIndex)
#define LenCoder		(Align + kAlignTableSize)
#define RepLenCoder		(LenCoder + kNumLenProbs)
#define Literal			(RepLenCoder + kNumLenProbs)

static CProb g_lzma_probs[LZMA_MAX_PROBS];

static int lzma_decode_raw(CProb *p, int lc, int lp, int pb,
			   const Byte *inStream, SizeT inSize,
			   Byte *outStream, SizeT outSize,
			   SizeT *outSizeProcessed, int *eos_hit)
{
	SizeT nowPos = 0;
	Byte previousByte = 0;
	UInt32 posStateMask = ((UInt32)1 << pb) - 1;
	UInt32 literalPosMask = ((UInt32)1 << lp) - 1;
	int state = 0;
	UInt32 rep0 = 1, rep1 = 1, rep2 = 1, rep3 = 1;
	int len = 0;
	const Byte *Buffer;
	const Byte *BufferLim;
	UInt32 Range;
	UInt32 Code;
	UInt32 numProbs = Literal + ((UInt32)LZMA_LIT_SIZE << (lc + lp));
	UInt32 i;

	*outSizeProcessed = 0;
	*eos_hit = 0;

	for (i = 0; i < numProbs; i++)
		p[i] = kBitModelTotal >> 1;

	RC_INIT(inStream, inSize);

	while (nowPos < outSize) {
		CProb *prob;
		UInt32 bound;
		int posState = (int)(nowPos & posStateMask);

		prob = p + IsMatch + (state << kNumPosBitsMax) + posState;
		IfBit0(prob) {
			int symbol = 1;
			UpdateBit0(prob);
			prob = p + Literal + (LZMA_LIT_SIZE *
				(((nowPos & literalPosMask) << lc) + (previousByte >> (8 - lc))));

			if (state >= kNumLitStates) {
				int matchByte = outStream[nowPos - rep0];
				do {
					int bit;
					CProb *probLit;
					matchByte <<= 1;
					bit = (matchByte & 0x100);
					probLit = prob + 0x100 + bit + symbol;
					RC_GET_BIT2(probLit, symbol,
						    if (bit != 0) break,
						    if (bit == 0) break);
				} while (symbol < 0x100);
			}
			while (symbol < 0x100) {
				CProb *probLit = prob + symbol;
				RC_GET_BIT(probLit, symbol);
			}
			previousByte = (Byte)symbol;
			outStream[nowPos++] = previousByte;
			if (state < 4)
				state = 0;
			else if (state < 10)
				state -= 3;
			else
				state -= 6;
		} else {
			UpdateBit1(prob);
			prob = p + IsRep + state;
			IfBit0(prob) {
				UpdateBit0(prob);
				rep3 = rep2;
				rep2 = rep1;
				rep1 = rep0;
				state = state < kNumLitStates ? 0 : 3;
				prob = p + LenCoder;
			} else {
				UpdateBit1(prob);
				prob = p + IsRepG0 + state;
				IfBit0(prob) {
					UpdateBit0(prob);
					prob = p + IsRep0Long + (state << kNumPosBitsMax) + posState;
					IfBit0(prob) {
						UpdateBit0(prob);
						if (nowPos == 0)
							return LZMA_ERR_DATA;
						state = state < kNumLitStates ? 9 : 11;
						previousByte = outStream[nowPos - rep0];
						outStream[nowPos++] = previousByte;
						continue;
					} else {
						UpdateBit1(prob);
					}
				} else {
					UInt32 distance;
					UpdateBit1(prob);
					prob = p + IsRepG1 + state;
					IfBit0(prob) {
						UpdateBit0(prob);
						distance = rep1;
					} else {
						UpdateBit1(prob);
						prob = p + IsRepG2 + state;
						IfBit0(prob) {
							UpdateBit0(prob);
							distance = rep2;
						} else {
							UpdateBit1(prob);
							distance = rep3;
							rep3 = rep2;
						}
						rep2 = rep1;
					}
					rep1 = rep0;
					rep0 = distance;
				}
				state = state < kNumLitStates ? 8 : 11;
				prob = p + RepLenCoder;
			}
			{
				int numBits, offset;
				CProb *probLen = prob + LenChoice;
				IfBit0(probLen) {
					UpdateBit0(probLen);
					probLen = prob + LenLow + (posState << kLenNumLowBits);
					offset = 0;
					numBits = kLenNumLowBits;
				} else {
					UpdateBit1(probLen);
					probLen = prob + LenChoice2;
					IfBit0(probLen) {
						UpdateBit0(probLen);
						probLen = prob + LenMid + (posState << kLenNumMidBits);
						offset = kLenNumLowSymbols;
						numBits = kLenNumMidBits;
					} else {
						UpdateBit1(probLen);
						probLen = prob + LenHigh;
						offset = kLenNumLowSymbols + kLenNumMidSymbols;
						numBits = kLenNumHighBits;
					}
				}
				RangeDecoderBitTreeDecode(probLen, numBits, len);
				len += offset;
			}

			if (state < 4) {
				int posSlot;
				state += kNumLitStates;
				prob = p + PosSlot +
					((len < kNumLenToPosStates ? len : kNumLenToPosStates - 1) << kNumPosSlotBits);
				RangeDecoderBitTreeDecode(prob, kNumPosSlotBits, posSlot);
				if (posSlot >= kStartPosModelIndex) {
					int numDirectBits = ((posSlot >> 1) - 1);
					rep0 = (2u | ((UInt32)posSlot & 1u));
					if (posSlot < kEndPosModelIndex) {
						rep0 <<= numDirectBits;
						prob = p + SpecPos + rep0 - posSlot - 1;
					} else {
						numDirectBits -= kNumAlignBits;
						do {
							RC_NORMALIZE;
							Range >>= 1;
							rep0 <<= 1;
							if (Code >= Range) {
								Code -= Range;
								rep0 |= 1;
							}
						} while (--numDirectBits != 0);
						prob = p + Align;
						rep0 <<= kNumAlignBits;
						numDirectBits = kNumAlignBits;
					}
					{
						int j = 1;
						int mi = 1;
						do {
							CProb *prob3 = prob + mi;
							RC_GET_BIT2(prob3, mi, ; , rep0 |= (UInt32)j);
							j <<= 1;
						} while (--numDirectBits != 0);
					}
				} else {
					rep0 = (UInt32)posSlot;
				}
				if (++rep0 == 0u) {
					*eos_hit = 1;
					break;
				}
			}

			len += kMatchMinLen;
			if (rep0 > nowPos)
				return LZMA_ERR_DATA;

			do {
				previousByte = outStream[nowPos - rep0];
				len--;
				outStream[nowPos++] = previousByte;
			} while (len != 0 && nowPos < outSize);
		}
	}
	RC_NORMALIZE;

	*outSizeProcessed = nowPos;
	return LZMA_OK;
}

int lzma_alone_decompress(const uint8_t *src, size_t src_len,
			  uint8_t *dst, size_t dst_cap, size_t *out_len)
{
	uint8_t prop0;
	int lc, lp, pb;
	uint32_t size_lo, size_hi;
	size_t target_out;
	int unknown_size = 0;
	int eos_hit = 0;
	int rc;

	if (!src || !dst || !out_len || src_len < 13)
		return LZMA_ERR_HDR;

	prop0 = src[0];
	if (prop0 >= (9 * 5 * 5))
		return LZMA_ERR_PROPS;

	for (pb = 0; prop0 >= 45; pb++, prop0 -= 45)
		;
	for (lp = 0; prop0 >= 9; lp++, prop0 -= 9)
		;
	lc = prop0;

	if (lc + lp > LZMA_MAX_LC_LP)
		return LZMA_ERR_PROPS;

	size_lo = (uint32_t)src[5] |
		  ((uint32_t)src[6] << 8) |
		  ((uint32_t)src[7] << 16) |
		  ((uint32_t)src[8] << 24);
	size_hi = (uint32_t)src[9] |
		  ((uint32_t)src[10] << 8) |
		  ((uint32_t)src[11] << 16) |
		  ((uint32_t)src[12] << 24);

	if (size_lo == 0xFFFFFFFFu && size_hi == 0xFFFFFFFFu) {
		unknown_size = 1;
		target_out = dst_cap;
	} else {
		if (size_hi != 0 || size_lo == 0 || size_lo > dst_cap)
			return LZMA_ERR_SIZE;
		target_out = size_lo;
	}

	rc = lzma_decode_raw(g_lzma_probs, lc, lp, pb,
			     src + 13, src_len - 13,
			     dst, target_out, out_len, &eos_hit);
	if (rc != LZMA_OK)
		return rc;

	if (unknown_size) {
		if (!eos_hit || *out_len == 0)
			return LZMA_ERR_SIZE;
	} else if (*out_len != target_out) {
		return LZMA_ERR_SIZE;
	}

	return LZMA_OK;
}
