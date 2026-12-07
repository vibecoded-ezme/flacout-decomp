/*
 * util.c - status output, CRC tables, bitstream writer, byte swaps
 */
#include "flacout.h"
#include <stdarg.h>

FILE *statusfp;
FILE *outfp;

int verbose = 1;
int subset = 0;
int keeptime = 0;

int samp[8][MAXBLKSAMP];

unsigned char crc8table[256];
unsigned short crc16table[256];

int bitbuf = 0;
int bitcnt = 0;
int crc16 = 0;

/* Status text goes to a Windows text-mode stream in the original, so every
 * '\n' it writes reaches the console as "\r\n" while a lone '\r' (progress
 * carriage return) is passed through unchanged.  Reproduce those exact bytes
 * on Linux by translating '\n' -> "\r\n" here.  The binary FLAC stream is
 * written separately through outfp and must never be translated. */
void statusprintf(const char *fmt, ...)
{
    va_list ap;
    char stackbuf[512];
    char *buf = stackbuf;
    int len, i;

    if (statusfp == NULL)
        return;

    va_start(ap, fmt);
    len = vsnprintf(stackbuf, sizeof(stackbuf), fmt, ap);
    va_end(ap);
    if (len < 0)
        return;
    if ((size_t)len >= sizeof(stackbuf)) {
        buf = (char *)malloc((size_t)len + 1);
        if (buf == NULL)
            return;
        va_start(ap, fmt);
        vsnprintf(buf, (size_t)len + 1, fmt, ap);
        va_end(ap);
    }

    for (i = 0; i < len; i++) {
        if (buf[i] == '\n')
            fputc('\r', statusfp);
        fputc((unsigned char)buf[i], statusfp);
    }

    if (buf != stackbuf)
        free(buf);
}

/* CRC-8 (poly 0x07) and CRC-16 (poly 0x8005) tables used for FLAC
 * frame headers / frame bodies.  Both are computed MSB first. */
void crctableinit(void)
{
    int c, k, a;

    for (c = 255; c >= 0; c--) {
        a = c;
        for (k = 8; k > 0; k--) {
            a <<= 1;
            if (a & 0x100)
                a ^= 7;
        }
        crc8table[c] = (unsigned char)a;

        a = c << 8;
        for (k = 8; k > 0; k--) {
            a <<= 1;
            if (a & 0x10000)
                a ^= 0x8005;
        }
        crc16table[c] = (unsigned short)a;
    }
}

/* write nbits of val into the output stream, most significant bit first */
void putbits(unsigned int val, int nbits)
{
    int i;

    for (i = nbits - 1; i >= 0; i--) {
        bitbuf += ((int)(val >> (i & 31)) & 1) << (7 - (bitcnt & 31));
        bitcnt++;
        if (bitcnt > 7) {
            fputc(bitbuf, outfp);
            crc16 = crc16table[((crc16 >> 8) & 0xff) ^ (bitbuf & 0xff)]
                  ^ ((crc16 & 0xff) << 8);
            bitbuf = 0;
            bitcnt = 0;
        }
    }
}

/* FLAC "UTF-8" style coded number: writes val (up to 36 bits) into buf
 * and returns the number of bytes written. */
int writeutf8(unsigned char *buf, unsigned int val)
{
    int n, i, sh;

    if (val < 0x80) {
        buf[0] = (unsigned char)val;
        return 1;
    }
    n = 2;
    for (sh = 0x800; val >= (unsigned int)sh && n < 6; n++, sh <<= 5)
        ;
    for (i = n - 1, sh = 0; i >= 0; i--, sh += 6)
        buf[i] = 0x80 | ((val >> sh) & 0x3f);
    buf[0] |= (unsigned char)(0xffffff00u >> n);
    return n;
}

unsigned int be32swap(unsigned int v)
{
    return (((v & 0xff00) + (v << 16)) << 8)
         + ((v >> 16) & 0xff) * 0x100
         + (v >> 24);
}

unsigned int be16swap(unsigned int v)
{
    return ((v & 0xffff) >> 8) + (v & 0xffff) * 0x100;
}
