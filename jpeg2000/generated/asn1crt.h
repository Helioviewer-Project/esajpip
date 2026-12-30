#ifndef ASN1SCC_ASN1CRT_H_
#define ASN1SCC_ASN1CRT_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <inttypes.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef TRUE
#define TRUE true
#endif

#ifndef FALSE
#define FALSE false
#endif

#define WORD_SIZE 8
#define NO_OF_BITS_IN_BYTE 8

typedef bool flag;
typedef uint8_t byte;
typedef uint64_t asn1SccUint;
typedef int64_t asn1SccSint;
typedef uint32_t asn1SccUint32;
typedef int32_t asn1SccSint32;
typedef uint64_t asn1SccUint64;
typedef int64_t asn1SccSint64;
typedef char NullType;

#define ASN1SCC_PRId PRId64
#define ASN1SCC_PRIu PRIu64

typedef struct {
    byte *buf;
    long count;
    long currentByte;
    int currentBit;
    void *pushDataPrm;
    void *fetchDataPrm;
} BitStream;

typedef struct {
    byte *buf;
    long count;
    long currentByte;
    flag EncodeWhiteSpace;
} ByteStream;

#ifdef __cplusplus
}
#endif

#endif