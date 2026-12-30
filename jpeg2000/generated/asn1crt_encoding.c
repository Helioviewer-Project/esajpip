#include <string.h>
#include "asn1crt_encoding.h"

void BitStream_Init(BitStream *s, unsigned char *buf, long count) {
    s->buf = buf;
    s->count = count;
    s->currentByte = 0;
    s->currentBit = 0;
    s->pushDataPrm = NULL;
    s->fetchDataPrm = NULL;
    if (buf != NULL && count > 0) {
        memset(buf, 0, (size_t)count);
    }
}

void BitStream_AttachBuffer(BitStream *s, unsigned char *buf, long count) {
    s->buf = buf;
    s->count = count;
    s->currentByte = 0;
    s->currentBit = 0;
    s->pushDataPrm = NULL;
    s->fetchDataPrm = NULL;
}

asn1SccSint BitStream_GetLength(BitStream *s) {
    long bytes = s->currentByte;
    if (s->currentBit > 0) {
        bytes += 1;
    }
    return (asn1SccSint)bytes;
}

flag BitStream_AppendBit(BitStream *s, flag v) {
    if (s->buf == NULL || s->currentByte < 0 || s->currentByte >= s->count) {
        return FALSE;
    }
    byte mask = (byte)(1u << (7 - s->currentBit));
    if (v) {
        s->buf[s->currentByte] = (byte)(s->buf[s->currentByte] | mask);
    } else {
        s->buf[s->currentByte] = (byte)(s->buf[s->currentByte] & (byte)(~mask));
    }
    s->currentBit += 1;
    if (s->currentBit == 8) {
        s->currentBit = 0;
        s->currentByte += 1;
    }
    return TRUE;
}

flag BitStream_AppendNBitZero(BitStream *s, int nbits) {
    for (int i = 0; i < nbits; i++) {
        if (!BitStream_AppendBit(s, FALSE)) {
            return FALSE;
        }
    }
    return TRUE;
}

flag BitStream_AppendByte(BitStream *s, byte v, flag negate) {
    if (negate) {
        v = (byte)(~v);
    }
    if (s->currentBit == 0) {
        if (s->buf == NULL || s->currentByte < 0 || s->currentByte >= s->count) {
            return FALSE;
        }
        s->buf[s->currentByte] = v;
        s->currentByte += 1;
        return TRUE;
    }
    for (int i = 7; i >= 0; i--) {
        if (!BitStream_AppendBit(s, ((v >> i) & 1u) != 0)) {
            return FALSE;
        }
    }
    return TRUE;
}

flag BitStream_ReadBit(BitStream *s, flag *v) {
    if (s->buf == NULL || s->currentByte < 0 || s->currentByte >= s->count) {
        return FALSE;
    }
    byte mask = (byte)(1u << (7 - s->currentBit));
    *v = (s->buf[s->currentByte] & mask) != 0;
    s->currentBit += 1;
    if (s->currentBit == 8) {
        s->currentBit = 0;
        s->currentByte += 1;
    }
    return TRUE;
}

flag BitStream_ReadByte(BitStream *s, byte *v) {
    if (s->currentBit == 0) {
        if (s->buf == NULL || s->currentByte < 0 || s->currentByte >= s->count) {
            return FALSE;
        }
        *v = s->buf[s->currentByte];
        s->currentByte += 1;
        return TRUE;
    }
    byte acc = 0;
    for (int i = 0; i < 8; i++) {
        flag bit = FALSE;
        if (!BitStream_ReadBit(s, &bit)) {
            return FALSE;
        }
        acc = (byte)((acc << 1) | (bit ? 1u : 0u));
    }
    *v = acc;
    return TRUE;
}

flag BitStream_EncodeOctetString_no_length(BitStream *s, const byte *arr, int nCount) {
    if (nCount < 0) {
        return FALSE;
    }
    if (nCount == 0) {
        return TRUE;
    }
    if (s->currentBit == 0) {
        if (s->buf == NULL || s->currentByte < 0 || s->count - s->currentByte < nCount) {
            return FALSE;
        }
        memcpy(s->buf + s->currentByte, arr, (size_t)nCount);
        s->currentByte += nCount;
        return TRUE;
    }
    for (int i = 0; i < nCount; i++) {
        if (!BitStream_AppendByte(s, arr[i], FALSE)) {
            return FALSE;
        }
    }
    return TRUE;
}

flag BitStream_DecodeOctetString_no_length(BitStream *s, byte *arr, int nCount) {
    if (nCount < 0) {
        return FALSE;
    }
    if (nCount == 0) {
        return TRUE;
    }
    if (s->currentBit == 0) {
        if (s->buf == NULL || s->currentByte < 0 || s->count - s->currentByte < nCount) {
            return FALSE;
        }
        memcpy(arr, s->buf + s->currentByte, (size_t)nCount);
        s->currentByte += nCount;
        return TRUE;
    }
    for (int i = 0; i < nCount; i++) {
        if (!BitStream_ReadByte(s, &arr[i])) {
            return FALSE;
        }
    }
    return TRUE;
}