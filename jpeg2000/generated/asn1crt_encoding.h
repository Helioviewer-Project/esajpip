#ifndef ASN1SCC_ASN1CRT_ENCODING_H_
#define ASN1SCC_ASN1CRT_ENCODING_H_

#include "asn1crt.h"

#ifdef __cplusplus
extern "C" {
#endif

void BitStream_Init(BitStream *pBitStrm, unsigned char *buf, long count);
void BitStream_AttachBuffer(BitStream *pBitStrm, unsigned char *buf, long count);
asn1SccSint BitStream_GetLength(BitStream *pBitStrm);
flag BitStream_AppendBit(BitStream *pBitStrm, flag v);
flag BitStream_AppendNBitZero(BitStream *pBitStrm, int nbits);
flag BitStream_AppendByte(BitStream *pBitStrm, byte v, flag negate);
flag BitStream_ReadBit(BitStream *pBitStrm, flag *v);
flag BitStream_ReadByte(BitStream *pBitStrm, byte *v);
flag BitStream_EncodeOctetString_no_length(BitStream *pBitStrm, const byte *arr, int nCount);
flag BitStream_DecodeOctetString_no_length(BitStream *pBitStrm, byte *arr, int nCount);

#ifdef __cplusplus
}
#endif

#endif