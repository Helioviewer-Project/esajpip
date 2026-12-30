#include <string.h>
#include "asn1crt_encoding_acn.h"

flag Asn1c_Enc_UInt(BitStream *s, asn1SccUint v, int nbits) {
    if (nbits <= 0 || nbits > 64) {
        return FALSE;
    }
    if (nbits < 64) {
        asn1SccUint max_v = (UINT64_C(1) << nbits) - UINT64_C(1);
        if (v > max_v) {
            return FALSE;
        }
    }
    if (s->currentBit == 0 && (nbits % 8) == 0) {
        int nbytes = nbits / 8;
        if (s->buf == NULL || s->currentByte < 0 || s->count - s->currentByte < nbytes) {
            return FALSE;
        }
        for (int i = nbytes - 1; i >= 0; i--) {
            s->buf[s->currentByte + i] = (byte)(v & 0xFFu);
            v >>= 8;
        }
        s->currentByte += nbytes;
        return TRUE;
    }
    for (int i = nbits - 1; i >= 0; i--) {
        flag bit = ((v >> i) & UINT64_C(1)) != 0;
        if (!BitStream_AppendBit(s, bit)) {
            return FALSE;
        }
    }
    return TRUE;
}

flag Asn1c_Dec_UInt(BitStream *s, asn1SccUint *v, int nbits) {
    if (nbits <= 0 || nbits > 64) {
        return FALSE;
    }
    if (s->currentBit == 0 && (nbits % 8) == 0) {
        int nbytes = nbits / 8;
        if (s->buf == NULL || s->currentByte < 0 || s->count - s->currentByte < nbytes) {
            return FALSE;
        }
        asn1SccUint acc = 0;
        for (int i = 0; i < nbytes; i++) {
            acc = (acc << 8) | (asn1SccUint)s->buf[s->currentByte + i];
        }
        s->currentByte += nbytes;
        *v = acc;
        return TRUE;
    }
    asn1SccUint acc = 0;
    for (int i = 0; i < nbits; i++) {
        flag bit = FALSE;
        if (!BitStream_ReadBit(s, &bit)) {
            return FALSE;
        }
        acc = (acc << 1) | (bit ? UINT64_C(1) : UINT64_C(0));
    }
    *v = acc;
    return TRUE;
}

flag Asn1c_Enc_SInt(BitStream *s, asn1SccSint v, int nbits) {
    if (nbits <= 0 || nbits > 64) {
        return FALSE;
    }
    if (nbits < 64) {
        asn1SccSint half = (asn1SccSint)(UINT64_C(1) << (nbits - 1));
        asn1SccSint min_v = -half;
        asn1SccSint max_v = half - 1;
        if (v < min_v || v > max_v) {
            return FALSE;
        }
        asn1SccUint mask = (UINT64_C(1) << nbits) - UINT64_C(1);
        return Asn1c_Enc_UInt(s, ((asn1SccUint)v) & mask, nbits);
    }
    return Asn1c_Enc_UInt(s, (asn1SccUint)v, 64);
}

flag Asn1c_Dec_SInt(BitStream *s, asn1SccSint *v, int nbits) {
    asn1SccUint raw = 0;
    if (!Asn1c_Dec_UInt(s, &raw, nbits)) {
        return FALSE;
    }
    if (nbits < 64) {
        asn1SccUint sign_bit = UINT64_C(1) << (nbits - 1);
        if ((raw & sign_bit) != 0) {
            asn1SccUint mask = ~((UINT64_C(1) << nbits) - UINT64_C(1));
            raw |= mask;
        }
    }
    *v = (asn1SccSint)raw;
    return TRUE;
}

flag Asn1c_Patch_UInt_BE(BitStream *s, long bytePos, asn1SccUint v, int nbytes) {
    if (s->buf == NULL || bytePos < 0 || nbytes <= 0 || nbytes > 8 || s->count - bytePos < nbytes) {
        return FALSE;
    }
    if (nbytes < 8) {
        asn1SccUint max_v = (UINT64_C(1) << (nbytes * 8)) - UINT64_C(1);
        if (v > max_v) {
            return FALSE;
        }
    }
    for (int i = nbytes - 1; i >= 0; i--) {
        s->buf[bytePos + i] = (byte)(v & 0xFFu);
        v >>= 8;
    }
    return TRUE;
}

flag Asn1c_HasBytes(const BitStream *s, asn1SccUint nbytes) {
    if (s->currentBit != 0 || s->currentByte < 0 || s->currentByte > s->count) {
        return FALSE;
    }
    asn1SccUint rem = (asn1SccUint)(s->count - s->currentByte);
    return nbytes <= rem;
}

flag Asn1c_PeekMatchBytes(BitStream *s, const byte *pat, int patLen) {
    if (s->buf == NULL || s->currentBit != 0 || s->currentByte < 0 || patLen <= 0) {
        return FALSE;
    }
    if (s->count - s->currentByte < patLen) {
        return FALSE;
    }
    if (memcmp(s->buf + s->currentByte, pat, (size_t)patLen) == 0) {
        s->currentByte += patLen;
        return TRUE;
    }
    return FALSE;
}

size_t Asn1c_Strnlen(const char *str, size_t maxLen) {
    size_t n = 0;
    while (n < maxLen && str[n] != 0) {
        n += 1;
    }
    return n;
}

flag Asn1c_Enc_IA5_Term(BitStream *s, const char *str, int maxLen, const byte *term, int termLen) {
    size_t len = Asn1c_Strnlen(str, (size_t)maxLen + 1u);
    if (len > (size_t)maxLen) {
        return FALSE;
    }
    if (!BitStream_EncodeOctetString_no_length(s, (const byte *)str, (int)len)) {
        return FALSE;
    }
    return BitStream_EncodeOctetString_no_length(s, term, termLen);
}

flag Asn1c_Dec_IA5_Term(BitStream *s, char *str, int maxLen, const byte *term, int termLen) {
    int n = 0;
    for (;;) {
        if (Asn1c_PeekMatchBytes(s, term, termLen)) {
            str[n] = 0;
            return TRUE;
        }
        if (n >= maxLen) {
            return FALSE;
        }
        byte b = 0;
        if (!BitStream_ReadByte(s, &b)) {
            return FALSE;
        }
        str[n] = (char)b;
        n += 1;
    }
}