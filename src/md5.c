/*
 * md5.c - MD5 message digest (RFC 1321)
 *
 * Used for the STREAMINFO MD5 signature which covers the raw decoded
 * sample bytes.  Matches the standard algorithm used by the original.
 */
#include "flacout.h"

static unsigned int rotl32(unsigned int x, int n)
{
    return (x << n) | (x >> (32 - n));
}

/* round constants: floor(abs(sin(i+1)) * 2^32) */
static const unsigned int K[64] = {
    0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee,
    0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
    0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be,
    0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
    0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa,
    0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
    0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed,
    0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
    0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c,
    0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
    0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05,
    0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
    0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039,
    0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
    0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1,
    0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391,
};

static const int S[64] = {
    7, 12, 17, 22,  7, 12, 17, 22,  7, 12, 17, 22,  7, 12, 17, 22,
    5,  9, 14, 20,  5,  9, 14, 20,  5,  9, 14, 20,  5,  9, 14, 20,
    4, 11, 16, 23,  4, 11, 16, 23,  4, 11, 16, 23,  4, 11, 16, 23,
    6, 10, 15, 21,  6, 10, 15, 21,  6, 10, 15, 21,  6, 10, 15, 21,
};

static void md5_transform(unsigned int state[4], const unsigned char block[64])
{
    unsigned int m[16], a, b, c, d, f, tmp;
    int i, g;

    for (i = 0; i < 16; i++)
        m[i] = (unsigned int)block[i * 4]
             | ((unsigned int)block[i * 4 + 1] << 8)
             | ((unsigned int)block[i * 4 + 2] << 16)
             | ((unsigned int)block[i * 4 + 3] << 24);

    a = state[0]; b = state[1]; c = state[2]; d = state[3];

    for (i = 0; i < 64; i++) {
        if (i < 16) {
            f = (b & c) | (~b & d);
            g = i;
        } else if (i < 32) {
            f = (d & b) | (~d & c);
            g = (5 * i + 1) & 15;
        } else if (i < 48) {
            f = b ^ c ^ d;
            g = (3 * i + 5) & 15;
        } else {
            f = c ^ (b | ~d);
            g = (7 * i) & 15;
        }
        tmp = d;
        d = c;
        c = b;
        b = b + rotl32(a + f + K[i] + m[g], S[i]);
        a = tmp;
    }

    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
}

void md5_init(MD5_CTX *ctx)
{
    ctx->state[0] = 0x67452301;
    ctx->state[1] = 0xefcdab89;
    ctx->state[2] = 0x98badcfe;
    ctx->state[3] = 0x10325476;
    ctx->count[0] = 0;
    ctx->count[1] = 0;
}

void md5_update(MD5_CTX *ctx, const unsigned char *buf, unsigned int len)
{
    unsigned int i, idx, part;

    idx = (ctx->count[0] >> 3) & 0x3f;
    ctx->count[0] += len << 3;
    if (ctx->count[0] < (len << 3))
        ctx->count[1]++;
    ctx->count[1] += len >> 29;

    part = 64 - idx;
    if (len >= part) {
        memcpy(&ctx->buf[idx], buf, part);
        md5_transform(ctx->state, ctx->buf);
        for (i = part; i + 63 < len; i += 64)
            md5_transform(ctx->state, &buf[i]);
        idx = 0;
    } else {
        i = 0;
    }
    memcpy(&ctx->buf[idx], &buf[i], len - i);
}

void md5_final(MD5_CTX *ctx, unsigned char digest[16])
{
    static const unsigned char pad[64] = { 0x80 };
    unsigned char bits[8];
    unsigned int idx, padlen, i;

    for (i = 0; i < 8; i++)
        bits[i] = (unsigned char)(ctx->count[i >> 2] >> ((i & 3) * 8));

    idx = (ctx->count[0] >> 3) & 0x3f;
    padlen = (idx < 56) ? (56 - idx) : (120 - idx);
    md5_update(ctx, pad, padlen);
    md5_update(ctx, bits, 8);

    for (i = 0; i < 16; i++)
        digest[i] = (unsigned char)(ctx->state[i >> 2] >> ((i & 3) * 8));
}
