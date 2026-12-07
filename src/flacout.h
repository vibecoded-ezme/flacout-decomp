/*
 * flacout.h - shared declarations for FLACOUT
 *
 * Functionally equivalent reimplementation of flacout.exe
 * (FLACOUT by Ken Silverman, http://advsys.net/ken, Jul  3 2014 build).
 *
 * The original is a Windows console tool that reads a WAV (or FLAC) file and
 * re-encodes it as FLAC using an exhaustive search over subframe types,
 * LPC orders and quantization settings, with an optional variable block
 * size scheduler.  This codebase is a decompilation of the packed
 * flacout.exe and is meant to compile and run on Linux with identical
 * behaviour and (byte for byte) identical output.
 */
#ifndef FLACOUT_H
#define FLACOUT_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* globals (all defined in main.c unless noted)                        */
/* ------------------------------------------------------------------ */

extern FILE *statusfp;   /* where progress/diagnostic output goes      */
extern FILE *outfp;      /* the FLAC file being written                */

extern int verbose;      /* 0 = quiet, 1 = normal, 2 = verbose         */
extern int subset;       /* /sub: FLAC subset mode                     */
extern int keeptime;     /* /kt: keep file time                        */

/* per channel sample planes: 8 planes of 65536 samples each
 *   plane 0: left / channel 0
 *   plane 1: right / channel 1
 *   plane 2: left  - right        (side)
 *   plane 3: (left + right) >> 1  (mid)
 */
#define MAXBLKSAMP 65536
extern int samp[8][MAXBLKSAMP];

/* ------------------------------------------------------------------ */
/* util.c                                                              */
/* ------------------------------------------------------------------ */

void statusprintf(const char *fmt, ...);   /* printf to statusfp      */

void crctableinit(void);                   /* CRC8 + CRC16 tables     */

extern unsigned char crc8table[256];
extern unsigned short crc16table[256];

/* bitstream writer state */
extern int bitbuf;      /* partial output byte                        */
extern int bitcnt;      /* number of bits already in bitbuf           */
extern int crc16;       /* running CRC-16 of the current frame        */

void putbits(unsigned int val, int nbits); /* MSB first               */
int  writeutf8(unsigned char *buf, unsigned int val);
unsigned int be32swap(unsigned int v);
unsigned int be16swap(unsigned int v);

/* ------------------------------------------------------------------ */
/* wav.c                                                               */
/* ------------------------------------------------------------------ */

/* returns input file size, 0 on failure.
 * *buf receives a malloc()ed sample block (interleaved, little endian),
 * *nsamp = samples per channel, *rate = sample rate,
 * *bytes = bytes per sample, *chan = channel count.                    */
int loadwav(const char *fname, int **buf, int *nsamp, int *rate,
            int *bytes, int *chan);

/* ------------------------------------------------------------------ */
/* flacdec.c                                                           */
/* ------------------------------------------------------------------ */

/* returns total samples, -1 on failure.  Opens the file and keeps it open
 * for the following flacrender() call.                                 */
int flacgethead(const char *fname, int *rate, int *bytes, int *chan,
                int *fsize);

/* decodes up to nsamp samples of interleaved PCM into buf.
 * returns samples decoded or -1 on failure.                            */
int flacrender(int *buf, int nsamp, int bytes, int chan);

/* ------------------------------------------------------------------ */
/* flacenc.c                                                           */
/* ------------------------------------------------------------------ */

/* bit cost of a constant subframe holding val */
int est_subframe_bits(const int *smp, int nsamp, int mode, int order,
                      int lpcbits, int shift, int bps);

/* write one subframe to the bitstream */
void write_subframe(const int *smp, int nsamp, int mode, int order,
                    int lpcbits, int shift, int bps);

/* LPC coefficient analysis of samp[0..nsamp-1] using order taps.
 * coefs[] receives floats at indices 1..order.                          */
void lpc_analyze(const float *smp, int nsamp, float *coefs, int order);

/* Cholesky solve of a symmetric positive definite system (upper
 * triangle in A, row major).  Returns -1 when not positive definite.   */
int cholesky_solve(float *A, float *x, const float *b, int n);

/* ------------------------------------------------------------------ */
/* scheduler.c                                                         */
/* ------------------------------------------------------------------ */

/* Computes the variable block size schedule for nsamp samples in smp.
 * Returns the number of blocks; the global blocklens[] receives their
 * lengths and a 0x3fffffff sentinel.  Returns 0 on allocation failure
 * (caller falls back to a fixed block size of 4096).                 */
int sched_optimize(const float *smp, int nsamp);

extern int *blocklens;   /* current schedule (malloc'd, NULL if none)  */
extern int blockidx;     /* next entry to read from blocklens          */

/* ------------------------------------------------------------------ */
/* md5.c                                                               */
/* ------------------------------------------------------------------ */

typedef struct {
    unsigned int state[4];
    unsigned int count[2];
    unsigned char buf[64];
} MD5_CTX;

void md5_init(MD5_CTX *ctx);
void md5_update(MD5_CTX *ctx, const unsigned char *buf, unsigned int len);
void md5_final(MD5_CTX *ctx, unsigned char digest[16]);

#endif /* FLACOUT_H */
