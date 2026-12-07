/*
 * scheduler.c - variable block size optimizer
 *
 * This reproduces the original's two stage dynamic program:
 *
 * Stage 1 splits the file into units of 16 samples.  For every candidate
 * block (128..4096 samples) the cost of encoding it with an order 8 LPC
 * predictor is estimated as the residual energy (least squares fit over
 * the range) plus a fixed per block overhead, and a DP picks the best
 * segmentation.
 *
 * Stage 2 merges the resulting segments (up to 16 at a time, and at most
 * 65535 samples per block) using an estimated Rice coded size for the
 * merged range, again with a DP.
 *
 * The least squares fit accumulates windowed correlations V[k].  The
 * original caches those between calls: when a query extends the previous
 * range, per-16-sample-block dot products (precomputed in stage 0) are
 * added to the cached V in float precision; otherwise V is recomputed
 * from scratch with extended precision.  Both paths are reproduced
 * exactly because they give slightly different rounding.
 */
#include "flacout.h"
#include <math.h>

#define SCHORDER 8            /* LPC order used for the estimates */

int *blocklens = NULL;
int blockidx = 0;

static float *dots;           /* nblocks * 9 windowed block dot products */
static float *dpcost;
static int *dpprev;
static int *segs;             /* boundary positions in samples */

static float V[SCHORDER + 1];
static int cache_start = -1, cache_end = -1;
float sched_coefs[SCHORDER + 1];   /* 1 based */
#define coefs sched_coefs

/* ---------------------------------------------------------------- */

/* refresh V[0..order] for the range [start,end) using the cache when
 * possible */
static void update_V(const float *smp, int start, int end)
{
    int k, b;

    if (start == cache_start && cache_end < end &&
        (cache_end & 15) == 0 && (end & 15) == 0) {
        int b0 = cache_end >> 4;
        int b1 = end >> 4;

        for (b = b0; b < b1; b++)
            for (k = 0; k <= SCHORDER; k++)
                V[k] += dots[b * 9 + k];
    } else {
        for (k = 0; k <= SCHORDER; k++) {
            long double s = 0.0;
            int i;

            for (i = start + SCHORDER; i < end; i++)
                s += (long double)smp[i] * smp[i - k];
            V[k] = (float)s;
        }
    }
    cache_start = start;
    cache_end = end;
}

/*
 * Least squares LPC over [start,end) with order SCHORDER.  Fills
 * coefs[1..order] and returns the estimated residual energy as an
 * extended precision value.
 */
/* Least squares LPC over [start,end) with order SCHORDER.  Fills
 * coefs[1..order] and returns the estimated residual energy as an
 * extended precision value. */
long double lpc_cost_range(const float *smp, int start, int end)
{
    float A[SCHORDER * SCHORDER];
    int n = SCHORDER;
    int i, j, k;
    long double E;

    update_V(smp, start, end);

    for (j = 0; j < n; j++) {
        long double v = (long double)smp[start + n - 1 - j]
                              * smp[start + n - 1]
                      + (long double)V[j];
        v -= (long double)smp[end - 1] * smp[end - 1 - j];
        A[j] = (float)v;
    }
    for (i = 1; i < n; i++) {
        for (j = i; j < n; j++) {
            long double v = (long double)smp[start + n - 1 - i]
                                  * smp[start + n - 1 - j]
                          + (long double)A[(i - 1) * n + j - 1];
            v -= (long double)smp[end - 1 - i] * smp[end - 1 - j];
            A[i * n + j] = (float)v;
        }
    }

    if (cholesky_solve(A, coefs + 1, V + 1, n) < 0)
        return 0.0L;

    for (i = 1; i < n; i++)
        for (j = 0; j < i; j++)
            A[i * n + j] = A[j * n + i];

    E = (long double)V[0];
    for (k = n; k >= 1; k--) {
        long double s = 0.0;
        long double t;

        for (j = k + 1; j <= n; j++)
            s += (long double)coefs[j] * A[(k - 1) * n + j - 1];
        s -= (long double)V[k];
        t = (long double)coefs[k] * A[(k - 1) * n + k - 1];
        E += ((t + s) + s) * coefs[k];
    }
    return E;
}

/*
 * Estimated Rice coded size of the range [start,end) predicted with the
 * (floating point) coefficients in coefs[1..order].  The prediction
 * rounds each product to integer like the original did.
 */
static int rice_est_range(const float *smp, int start, int end)
{
    int bucket[15];
    int count = (end - start) - SCHORDER;
    int i, p;

    for (i = 0; i < 15; i++)
        bucket[i] = (count + 4) + i * count;

    for (p = start + SCHORDER; p < end; p++) {
        int acc = 0;
        int r, u;

        for (i = 0; i < SCHORDER; i++)
            acc = (int)((long double)smp[p - 1 - i]
                        * (long double)coefs[i + 1] + (long double)acc);
        r = (int)((long double)smp[p] - (long double)acc);
        u = (r << 1) ^ (r >> 31);
        for (i = 0; i < 15; i++) {
            bucket[i] += u;
            u >>= 1;
            if (u == 0)
                break;
        }
    }

    {
        int best = 14;

        for (i = 13; i >= 0; i--)
            if (bucket[i] < bucket[best])
                best = i;
        return bucket[best] + SCHORDER * 0x1a + 0x5f;
    }
}

/* ---------------------------------------------------------------- */

int sched_optimize(const float *smp, int nsamp)
{
    int nblocks = (nsamp + 15) >> 4;
    int i, j, k, n, nseg;

    dots = (float *)malloc((size_t)nblocks * 9 * sizeof(float));
    dpcost = (float *)malloc((size_t)nblocks * sizeof(float));
    dpprev = (int *)malloc((size_t)nblocks * sizeof(int));
    segs = (int *)malloc((size_t)nblocks * sizeof(int));
    blocklens = (int *)malloc((size_t)nblocks * sizeof(int));
    if (!dots || !dpcost || !dpprev || !segs || !blocklens) {
        free(dots); free(dpcost); free(dpprev); free(segs); free(blocklens);
        dots = NULL; dpcost = NULL; dpprev = NULL; segs = NULL;
        blocklens = NULL;
        return 0;
    }
    memset(dpprev, 0, (size_t)nblocks * sizeof(int));
    cache_start = -1;
    cache_end = -1;

    if (nblocks < 2) {
        blocklens[0] = 0x3fffffff;
        free(dots); free(dpcost); free(dpprev); free(segs);
        dots = NULL; dpcost = NULL; dpprev = NULL; segs = NULL;
        return 1;
    }

    /* stage 0: per block windowed dot products (rows 1..nblocks-1) */
    for (n = 1; n < nblocks; n++) {
        for (k = 0; k <= SCHORDER; k++) {
            long double s = 0.0;
            int a;

            for (a = n * 16; a < n * 16 + 16; a++)
                s += (long double)smp[a] * smp[a - k];
            dots[n * 9 + k] = (float)s;
        }
    }

    /* stage 1: DP over 16 sample units, blocks of 8..256 units */
    dpcost[0] = 0.0f;
    dpprev[0] = -1;
    for (i = 1; i < nblocks; i++)
        dpcost[i] = 1e32f;    /* bit pattern 0x749dc5ae in the original */

    for (i = 0; i < nblocks; i++) {
        float f = -1e32f;            /* original keeps this cost in a float */
        int limit = nblocks < i + 257 ? nblocks : i + 257;

        for (j = i + 8; j < limit; j++) {
            if ((long double)f + (long double)dpcost[i] < (long double)dpcost[j]) {
                float f17;

                f = (float)(lpc_cost_range(smp, i * 16, j * 16) + 4096.0f);
                f17 = f + dpcost[i];
                if (f17 < dpcost[j]) {
                    dpcost[j] = f17;
                    dpprev[j] = i;
                }
            }
        }
    }

    if (verbose > 1)
        statusprintf("\nbef: ");
    /* backtrack: store boundaries, print block sizes backwards */
    i = nblocks - 1;
    for (;;) {
        int p = dpprev[i];

        if (p >= 0)
            segs[p] = i;
        if (verbose > 1)
            statusprintf("%d,", (i - p) * 16);
        if (p < 1)
            break;
        i = p;
    }

    /* rebuild forward as sample positions */
    i = 0;
    n = 0;
    for (;;) {
        int p = segs[i];

        segs[n++] = i * 16;
        if (p >= nblocks - 1) {
            segs[n] = p * 16;
            break;
        }
        i = p;
    }
    nseg = n;

    /* stage 2: merge adjacent segments (up to 16 per block, blocks at
     * most 65535 samples wide) */
    dpcost[0] = 0.0f;
    dpprev[0] = -1;
    for (i = 1; i <= nseg; i++)
        dpcost[i] = 1e32f;

    for (i = 0; i < nseg; i++) {
        statusprintf("\r%d/%d ", i, nseg);
        for (j = i + 1; j <= (i + 16 < nseg ? i + 16 : nseg); j++) {
            int span = segs[j] - segs[i];
            int c;

            if (span >= 0x10000)
                break;
            lpc_cost_range(smp, segs[i], segs[j]);   /* fills coefs */
            c = rice_est_range(smp, segs[i], segs[j]);
            if ((long double)c + (long double)dpcost[i]
                < (long double)dpcost[j]) {
                dpcost[j] = (float)((long double)c
                                    + (long double)dpcost[i]);
                dpprev[j] = i;
            }
        }
    }

    if (verbose > 1)
        statusprintf("\naft: ");
    i = nseg;
    n = 0;
    for (;;) {
        int p = dpprev[i];

        blocklens[n] = segs[i] - segs[p];
        n++;
        if (verbose > 1)
            statusprintf("%d,", blocklens[n - 1]);
        if (p < 1)
            break;
        i = p;
    }

    for (i = 0; i < n / 2; i++) {
        int t = blocklens[i];

        blocklens[i] = blocklens[n - 1 - i];
        blocklens[n - 1 - i] = t;
    }
    blocklens[n - 1] = 0x3fffffff;

    if (verbose > 1) {
        statusprintf("\n");
        for (i = 0; i < n; i++)
            statusprintf("%d,", blocklens[i]);
        statusprintf("\n");
    }

    free(segs);
    free(dpprev);
    free(dpcost);
    free(dots);
    return n;
}
