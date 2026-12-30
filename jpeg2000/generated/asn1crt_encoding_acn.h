#ifndef ASN1SCC_ASN1CRT_ENCODING_ACN_H_
#define ASN1SCC_ASN1CRT_ENCODING_ACN_H_

#include "asn1crt_encoding.h"

#ifdef __cplusplus
extern "C" {
#endif

flag Asn1c_Enc_UInt(BitStream *s, asn1SccUint v, int nbits);
flag Asn1c_Dec_UInt(BitStream *s, asn1SccUint *v, int nbits);
flag Asn1c_Enc_SInt(BitStream *s, asn1SccSint v, int nbits);
flag Asn1c_Dec_SInt(BitStream *s, asn1SccSint *v, int nbits);
flag Asn1c_Patch_UInt_BE(BitStream *s, long bytePos, asn1SccUint v, int nbytes);
flag Asn1c_HasBytes(const BitStream *s, asn1SccUint nbytes);
flag Asn1c_PeekMatchBytes(BitStream *s, const byte *pat, int patLen);
size_t Asn1c_Strnlen(const char *str, size_t maxLen);
flag Asn1c_Enc_IA5_Term(BitStream *s, const char *str, int maxLen, const byte *term, int termLen);
flag Asn1c_Dec_IA5_Term(BitStream *s, char *str, int maxLen, const byte *term, int termLen);

#ifdef __cplusplus
}
#endif

#endif