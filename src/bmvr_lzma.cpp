// LZMA decoder, see bmvr_lzma.h. Written from the LZMA format description
// (LZMA SDK "lzma-specification", public domain): range decoder, literal /
// match / rep coding with the usual probability models. The output size is
// always known for Source lumps, so the output buffer is the dictionary.
#include "bmvr_lzma.h"
#include <cstdint>
#include <cstring>
#include <memory>

namespace
{
    constexpr int kNumBitModelTotalBits = 11;
    constexpr uint32_t kBitModelTotal = 1u << kNumBitModelTotalBits;
    constexpr int kNumMoveBits = 5;
    constexpr int kNumStates = 12;
    constexpr int kNumPosBitsMax = 4;
    constexpr int kNumLenToPosStates = 4;
    constexpr int kNumAlignBits = 4;
    constexpr int kStartPosModelIndex = 4;
    constexpr int kEndPosModelIndex = 14;
    constexpr int kNumFullDistances = 1 << (kEndPosModelIndex >> 1);

    using Prob = uint16_t;

    struct RangeDecoder
    {
        const unsigned char* p = nullptr;
        const unsigned char* end = nullptr;
        uint32_t range = 0xFFFFFFFFu;
        uint32_t code = 0;
        bool bad = false;

        unsigned char Next()
        {
            if (p < end)
                return *p++;
            bad = true;
            return 0;
        }
        bool Init(const unsigned char* in, size_t len)
        {
            p = in;
            end = in + len;
            const unsigned char first = Next();
            for (int i = 0; i < 4; ++i)
                code = (code << 8) | Next();
            return !bad && first == 0 && code != range;
        }
        void Normalize()
        {
            if (range < (1u << 24))
            {
                range <<= 8;
                code = (code << 8) | Next();
            }
        }
        uint32_t DirectBits(int numBits)
        {
            uint32_t res = 0;
            do
            {
                range >>= 1;
                code -= range;
                const uint32_t t = 0u - (code >> 31);
                code += range & t;
                if (code == range)
                    bad = true;
                Normalize();
                res = (res << 1) + (t + 1);
            } while (--numBits);
            return res;
        }
        uint32_t Bit(Prob* prob)
        {
            const uint32_t v = *prob;
            const uint32_t bound = (range >> kNumBitModelTotalBits) * v;
            uint32_t symbol;
            if (code < bound)
            {
                *prob = static_cast<Prob>(v + ((kBitModelTotal - v) >> kNumMoveBits));
                range = bound;
                symbol = 0;
            }
            else
            {
                *prob = static_cast<Prob>(v - (v >> kNumMoveBits));
                code -= bound;
                range -= bound;
                symbol = 1;
            }
            Normalize();
            return symbol;
        }
    };

    void InitProbs(Prob* p, size_t n)
    {
        for (size_t i = 0; i < n; ++i)
            p[i] = kBitModelTotal >> 1;
    }

    uint32_t BitTree(Prob* probs, int numBits, RangeDecoder& rc)
    {
        uint32_t m = 1;
        for (int i = 0; i < numBits; ++i)
            m = (m << 1) + rc.Bit(&probs[m]);
        return m - (1u << numBits);
    }

    uint32_t BitTreeReverse(Prob* probs, int numBits, RangeDecoder& rc)
    {
        uint32_t m = 1, symbol = 0;
        for (int i = 0; i < numBits; ++i)
        {
            const uint32_t bit = rc.Bit(&probs[m]);
            m = (m << 1) + bit;
            symbol |= bit << i;
        }
        return symbol;
    }

    struct LenDecoder
    {
        Prob choice, choice2;
        Prob low[1 << kNumPosBitsMax][1 << 3];
        Prob mid[1 << kNumPosBitsMax][1 << 3];
        Prob high[1 << 8];
        void Init()
        {
            choice = choice2 = kBitModelTotal >> 1;
            InitProbs(&low[0][0], sizeof(low) / sizeof(Prob));
            InitProbs(&mid[0][0], sizeof(mid) / sizeof(Prob));
            InitProbs(high, sizeof(high) / sizeof(Prob));
        }
        uint32_t Decode(RangeDecoder& rc, uint32_t posState)
        {
            if (!rc.Bit(&choice))
                return BitTree(low[posState], 3, rc);
            if (!rc.Bit(&choice2))
                return 8 + BitTree(mid[posState], 3, rc);
            return 16 + BitTree(high, 8, rc);
        }
    };

    struct Decoder
    {
        Prob isMatch[kNumStates << kNumPosBitsMax];
        Prob isRep[kNumStates], isRepG0[kNumStates], isRepG1[kNumStates], isRepG2[kNumStates];
        Prob isRep0Long[kNumStates << kNumPosBitsMax];
        Prob posSlot[kNumLenToPosStates][1 << 6];
        Prob posDecoders[1 + kNumFullDistances - kEndPosModelIndex];
        Prob align[1 << kNumAlignBits];
        LenDecoder lenDecoder, repLenDecoder;
        std::vector<Prob> literal;

        void Init(int lc, int lp)
        {
            InitProbs(isMatch, sizeof(isMatch) / sizeof(Prob));
            InitProbs(isRep, kNumStates);
            InitProbs(isRepG0, kNumStates);
            InitProbs(isRepG1, kNumStates);
            InitProbs(isRepG2, kNumStates);
            InitProbs(isRep0Long, sizeof(isRep0Long) / sizeof(Prob));
            InitProbs(&posSlot[0][0], sizeof(posSlot) / sizeof(Prob));
            InitProbs(posDecoders, sizeof(posDecoders) / sizeof(Prob));
            InitProbs(align, sizeof(align) / sizeof(Prob));
            lenDecoder.Init();
            repLenDecoder.Init();
            literal.assign(static_cast<size_t>(0x300) << (lc + lp), static_cast<Prob>(kBitModelTotal >> 1));
        }

        uint32_t Distance(RangeDecoder& rc, uint32_t len)
        {
            const uint32_t lenState = len < kNumLenToPosStates - 1 ? len : kNumLenToPosStates - 1;
            const uint32_t slot = BitTree(posSlot[lenState], 6, rc);
            if (slot < 4)
                return slot;
            const int numDirectBits = static_cast<int>((slot >> 1) - 1);
            uint32_t dist = (2 | (slot & 1)) << numDirectBits;
            if (slot < kEndPosModelIndex)
                dist += BitTreeReverse(posDecoders + dist - slot, numDirectBits, rc);
            else
            {
                dist += rc.DirectBits(numDirectBits - kNumAlignBits) << kNumAlignBits;
                dist += BitTreeReverse(align, kNumAlignBits, rc);
            }
            return dist;
        }
    };
}

namespace bmvr::lzma
{
    bool ValveHeader(const void* in, size_t inLen, unsigned int& actualSize, unsigned int& lzmaSize)
    {
        if (!in || inLen < kValveHeaderSize)
            return false;
        unsigned int h[3];
        std::memcpy(h, in, sizeof(h));
        if (h[0] != kValveId)
            return false;
        actualSize = h[1];
        lzmaSize = h[2];
        return true;
    }

    bool Decode(const unsigned char* props, const unsigned char* in, size_t inLen, unsigned char* out, size_t outLen)
    {
        unsigned d = props[0];
        if (d >= 9 * 5 * 5)
            return false;
        const int lc = static_cast<int>(d % 9);
        d /= 9;
        const int lp = static_cast<int>(d % 5);
        const int pb = static_cast<int>(d / 5);
        if (pb > kNumPosBitsMax || lc + lp > 12)
            return false;
        uint32_t dictSize = 0;
        for (int i = 0; i < 4; ++i)
            dictSize |= static_cast<uint32_t>(props[1 + i]) << (8 * i);
        if (dictSize < (1u << 12))
            dictSize = 1u << 12;

        RangeDecoder rc;
        if (!rc.Init(in, inLen))
            return false;
        std::unique_ptr<Decoder> dp(new Decoder);
        Decoder& m = *dp;
        m.Init(lc, lp);

        uint32_t rep0 = 0, rep1 = 0, rep2 = 0, rep3 = 0;
        uint32_t state = 0;
        size_t pos = 0;
        const uint32_t pbMask = (1u << pb) - 1;
        const uint32_t lpMask = (1u << lp) - 1;
        while (pos < outLen)
        {
            if (rc.bad)
                return false;
            const uint32_t posState = static_cast<uint32_t>(pos) & pbMask;
            if (!rc.Bit(&m.isMatch[(state << kNumPosBitsMax) + posState]))
            {
                // Literal.
                const unsigned prev = pos > 0 ? out[pos - 1] : 0;
                const uint32_t litState = ((static_cast<uint32_t>(pos) & lpMask) << lc) + (prev >> (8 - lc));
                Prob* probs = &m.literal[static_cast<size_t>(0x300) * litState];
                uint32_t symbol = 1;
                if (state >= 7)
                {
                    if (rep0 >= pos)
                        return false;
                    unsigned matchByte = out[pos - rep0 - 1];
                    do
                    {
                        const unsigned matchBit = (matchByte >> 7) & 1;
                        matchByte <<= 1;
                        const uint32_t bit = rc.Bit(&probs[((1 + matchBit) << 8) + symbol]);
                        symbol = (symbol << 1) | bit;
                        if (matchBit != bit)
                            break;
                    } while (symbol < 0x100);
                }
                while (symbol < 0x100)
                    symbol = (symbol << 1) | rc.Bit(&probs[symbol]);
                out[pos++] = static_cast<unsigned char>(symbol - 0x100);
                state = state < 4 ? 0 : (state < 10 ? state - 3 : state - 6);
                continue;
            }
            uint32_t len;
            if (rc.Bit(&m.isRep[state]))
            {
                if (pos == 0)
                    return false;
                if (!rc.Bit(&m.isRepG0[state]))
                {
                    if (!rc.Bit(&m.isRep0Long[(state << kNumPosBitsMax) + posState]))
                    {
                        // Short rep: one byte at rep0.
                        if (rep0 >= pos)
                            return false;
                        state = state < 7 ? 9 : 11;
                        out[pos] = out[pos - rep0 - 1];
                        ++pos;
                        continue;
                    }
                }
                else
                {
                    uint32_t dist;
                    if (!rc.Bit(&m.isRepG1[state]))
                        dist = rep1;
                    else
                    {
                        if (!rc.Bit(&m.isRepG2[state]))
                            dist = rep2;
                        else
                        {
                            dist = rep3;
                            rep3 = rep2;
                        }
                        rep2 = rep1;
                    }
                    rep1 = rep0;
                    rep0 = dist;
                }
                len = m.repLenDecoder.Decode(rc, posState);
                state = state < 7 ? 8 : 11;
            }
            else
            {
                rep3 = rep2;
                rep2 = rep1;
                rep1 = rep0;
                len = m.lenDecoder.Decode(rc, posState);
                state = state < 7 ? 7 : 10;
                rep0 = m.Distance(rc, len);
                if (rep0 == 0xFFFFFFFFu)
                    break;   // end marker
                if (rep0 >= dictSize || rep0 >= pos)
                    return false;
            }
            len += 2;
            if (rep0 >= pos)
                return false;
            for (; len > 0 && pos < outLen; --len, ++pos)
                out[pos] = out[pos - rep0 - 1];
        }
        return !rc.bad && pos == outLen;
    }

    bool DecodeValve(const void* in, size_t inLen, std::vector<char>& out, size_t maxOut)
    {
        out.clear();
        unsigned int actual = 0, packed = 0;
        if (!ValveHeader(in, inLen, actual, packed) || actual == 0 || actual > maxOut)
            return false;
        if (packed > inLen - kValveHeaderSize)
            return false;
        const unsigned char* b = static_cast<const unsigned char*>(in);
        out.resize(actual);
        if (!Decode(b + 12, b + kValveHeaderSize, packed, reinterpret_cast<unsigned char*>(out.data()), actual))
        {
            out.clear();
            return false;
        }
        return true;
    }
}
