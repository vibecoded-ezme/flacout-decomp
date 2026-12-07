/*
 * flacenc.c - FLAC subframe encoder and cost estimation
 *
 * This is the heart of the exhaustive search encoder.  For every channel
 * of every block the original computes the exact bit cost of all subframe
 * types (constant, verbatim, fixed order 1..4, LPC order 1..32 with
 * 1..15 coefficient bits) and then emits the winner.
 *
 * NOTE ON FLOATING POINT: the original was built with MSVC and evaluates
 * everything on the x87 stack with 80 bit intermediates, rounding to
 * 32 bit only when a value is stored to memory.  To keep the search
 * results bit identical, the LPC math here mirrors that evaluation order
 * using `long double` (which is 80 bit extended on x86 Linux).
 */
#include "flacout.h"
#include <math.h>

/* sample planes copied here as floats for LPC analysis (index 0 unused
 * in the original buffers: coefficients live at 1..order) */
static float lpcwork[65536];
static float lpcwork2[65536];

/* ---------------------------------------------------------------- */
/* Cholesky solve of a symmetric positive definite system.           */
/* A is n x n row major; only the upper triangle is referenced (the  */
/* original stores the transpose of L there).  Returns -1 when the   */
/* matrix is not positive definite.                                  */
/* ---------------------------------------------------------------- */
int cholesky_solve(float *A, float *x, const float *b, int n)
{
    int i, j, k;
    long double s, v, d;

    for (i = 0; i < n; i++) {
        s = 0.0;
        for (k = 0; k < i; k++) {
            float t = A[k * n + i];
            s += (long double)t * t;
        }
        if (!(s < (long double)A[i * n + i]))
            return -1;
        d = (long double)A[i * n + i] - s;
        A[i * n + i] = (float)(1.0L / sqrtl(d));
        for (j = i + 1; j < n; j++) {
            v = (long double)A[i * n + j];
            for (k = 0; k < i; k++)
                v -= (long double)A[k * n + i] * (long double)A[k * n + j];
            A[i * n + j] = (float)(v * (long double)A[i * n + i]);
        }
    }

    for (i = 0; i < n; i++) {
        v = (long double)b[i];
        for (j = 0; j < i; j++)
            v -= (long double)x[j] * (long double)A[j * n + i];
        x[i] = (float)(v * (long double)A[i * n + i]);
    }
    for (i = n - 1; i >= 0; i--) {
        v = (long double)x[i];
        for (j = i + 1; j < n; j++)
            v -= (long double)x[j] * (long double)A[i * n + j];
        x[i] = (float)(v * (long double)A[i * n + i]);
    }
    return 0;
}

/*
 * Least squares LPC analysis.  smp points at nsamp floats, out receives
 * the coefficients at indices 1..order (index 0 is unused, matching the
 * original's 1 based coefficient arrays).
 */
void lpc_analyze(const float *smp, int nsamp, float *out, int order)
{
    float A[32 * 32];
    float V[33];
    int i, j, k;

    /* windowed correlations: V[k] = sum smp[t]*smp[t-k], t=order..nsamp-1 */
    for (k = 0; k <= order; k++) {
        long double s = 0.0;
        for (i = order; i < nsamp; i++)
            s += (long double)smp[i] * smp[i - k];
        V[k] = (float)s;
    }

    /* normal equations matrix, upper triangle */
    for (j = 0; j < order; j++) {
        long double v = (long double)smp[order - 1 - j] * smp[order - 1]
                      + (long double)V[j];
        v -= (long double)smp[nsamp - 1] * smp[nsamp - 1 - j];
        A[j] = (float)v;
    }
    for (i = 1; i < order; i++) {
        for (j = i; j < order; j++) {
            long double v = (long double)smp[order - 1 - i] * smp[order - 1 - j]
                          + (long double)A[(i - 1) * order + j - 1];
            v -= (long double)smp[nsamp - 1 - i] * smp[nsamp - 1 - j];
            A[i * order + j] = (float)v;
        }
    }

    cholesky_solve(A, out + 1, V + 1, order);
}

/* ---------------------------------------------------------------- */
/* residual cost estimation                                          */
/* ---------------------------------------------------------------- */

/* absolute value of a folded residual: u = (r<<1) ^ (r>>31) */
static inline unsigned int foldresid(int r)
{
    return ((unsigned int)r << 1) ^ (unsigned int)(r >> 31);
}

/*
 * Exact bit cost of one Rice partition (including the 4/5 bit Rice
 * parameter) using the best parameter for the partition.  coefs[] is the
 * 0 based (oldest first) coefficient array.  Writes the best parameter
 * to *bestk.  smp points at the first residual of the partition; pred
 * for residual smp[t] uses smp[t-order..t-1].
 */
static int rice_partition_cost(const int *smp, int count, const int *coefs,
                               int order, int shift, int *bestk)
{
    int bucket[16];
    unsigned int maxu = 0;
    int i, t;

    for (i = 0; i < 15; i++)
        bucket[i] = count * (i + 1) + 4;

    for (t = 0; t < count; t++) {
        int pred = 0, r;
        unsigned int u;

        for (i = 0; i < order; i++)
            pred += coefs[i] * smp[t - order + i];
        r = smp[t] - (pred >> shift);
        u = foldresid(r);
        if (maxu <= u)
            maxu = u;
        for (i = 0; i < 15; i++) {
            bucket[i] += (int)u;
            if (bucket[i] < 0)
                bucket[i] = 0x7fffffff;
            u >>= 1;
            if (u == 0)
                break;
        }
    }

    {
        int bits;
        unsigned int m = maxu >> 1;

        if (m == 0)
            bits = 1;
        else {
            bits = 31;
            while ((m >> bits) == 0)
                bits--;
            bits += 2;
        }
        bucket[15] = bits * count + 9;
    }

    {
        int best = 15;

        for (i = 14; i >= 0; i--)
            if (bucket[i] < bucket[best])
                best = i;
        *bestk = best;
        return bucket[best];
    }
}

/*
 * Cost of the residual section for a whole subframe using the given
 * partition order (6 bit header + all partitions).
 */
static int rice_block_cost(const int *smp, int start, int nsamp,
                           const int *coefs, int order, int shift,
                           int porder)
{
    int partsize = nsamp >> porder;
    int npart = 1 << porder;
    int total = 6;
    int p, k, end = 0;

    if (partsize <= order)
        return 0x7fffffff;

    for (p = 0; p < npart; p++) {
        int count;

        end += partsize;
        if (nsamp <= end)
            end = nsamp;
        count = end - start;
        total += rice_partition_cost(smp + start, count, coefs, order,
                                     shift, &k);
        if (nsamp <= end)
            break;
        start = end;
    }
    return total;
}

/* find the best partition order and return the cost of the residual
 * section for it (used when searching) */
static int best_rice_cost(const int *smp, int start, int nsamp,
                          const int *coefs, int order, int shift,
                          int *bestporder)
{
    int best = 0x7fffffff, bestp = 0;
    int p;

    for (p = 0; p < 15; p++) {
        int c;

        if ((nsamp & ((1 << p) - 1)) != 0)
            break;
        if (subset && p == 9)
            break;
        c = rice_block_cost(smp, start, nsamp, coefs, order, shift, p);
        if (c < best) {
            best = c;
            bestp = p;
        }
    }
    *bestporder = bestp;
    return best;
}

/* ---------------------------------------------------------------- */
/* subframe bit cost estimation (mode 0=const 1=verbatim 2=fixed 3=lpc) */
/* ---------------------------------------------------------------- */

static const int fixedcoefs[4][4] = {
    { 1, 0, 0, 0 },
    { -1, 2, 0, 0 },
    { 1, -3, 3, 0 },
    { -1, 4, -6, 4 },
};

int est_subframe_bits(const int *smp, int nsamp, int mode, int order,
                      int lpcbits, int shift, int bps)
{
    int coefs[32];
    int qlpshift = 0;
    int bits = shift + 8;
    int i, rc;

    if (nsamp <= order)
        return 0x7fffffff;

    if (mode == 0)
        return (bits - shift) + bps;
    if (mode == 1)
        return (bps - shift) * nsamp + bits;

    if (mode == 3) {
        float maxc = 0.0f;
        int lo, hi, p;
        float *co = lpcwork2;

        for (i = 0; i < nsamp; i++)
            lpcwork[i] = (float)smp[i];
        lpc_analyze(lpcwork, nsamp, co, order);

        bits += (bps - shift) * order + 9 + order * lpcbits;

        for (i = order; i >= 1; i--) {
            float a = co[i] < 0 ? -co[i] : co[i];
            if (a > maxc)
                maxc = a;
        }

        {
            float target = (float)(1 << (lpcbits - 1));
            p = 15;
            for (;;) {
                long double prod = (long double)(float)(1 << p) * maxc;
                if (prod < (long double)target)
                    break;
                if (--p <= 0)
                    break;
            }
        }
        qlpshift = p;

        lo = -(1 << (lpcbits - 1));
        hi = (1 << (lpcbits - 1)) - 1;
        for (i = 0; i < order; i++) {
            long double prod = (long double)(float)(1 << qlpshift)
                             * co[order - i];
            int v = (int)prod;             /* truncate toward zero */
            if (v <= lo)
                v = lo;
            else if (v >= hi)
                v = hi;
            coefs[i] = v;
        }
    } else {
        order = order < 4 ? order : 4;
        for (i = 0; i < order; i++)
            coefs[i] = fixedcoefs[order - 1][i];
        bits += (bps - shift) * order;
    }

    rc = best_rice_cost(smp, order, nsamp, coefs, order,
                        mode == 3 ? qlpshift : 0, &i);
    if (rc == 0x7fffffff)
        return 0x7fffffff;
    return rc + bits;
}

/* ---------------------------------------------------------------- */
/* bitstream output                                                  */
/* ---------------------------------------------------------------- */

/* one Rice partition (k == 15 means raw escape) */
static void write_partition(const int *smp, int count, const int *coefs,
                            int order, int shift, int k)
{
    int t, i;

    putbits((unsigned int)k, 4);
    if (k != 15) {
        for (t = 0; t < count; t++) {
            int pred = 0, r;
            unsigned int u;

            for (i = 0; i < order; i++)
                pred += coefs[i] * smp[t - order + i];
            r = smp[t] - (pred >> shift);
            u = foldresid(r);
            while ((int)u >= (1 << k)) {
                putbits(0, 1);
                u -= 1 << k;
            }
            putbits(1, 1);
            putbits(u & ((1u << k) - 1), k);
        }
    } else {
        int maxval = 0;
        int bits;

        for (t = 0; t < count; t++) {
            int pred = 0, r, m;

            for (i = 0; i < order; i++)
                pred += coefs[i] * smp[t - order + i];
            r = smp[t] - (pred >> shift);
            m = (r >= 0) ? r : ~r;
            if (maxval <= m)
                maxval = m;
        }
        if (maxval != 0) {
            bits = 31;
            while ((maxval >> bits) == 0)
                bits--;
            bits += 2;
        } else {
            bits = 1;
        }
        putbits((unsigned int)bits, 5);
        for (t = 0; t < count; t++) {
            int pred = 0, r;

            for (i = 0; i < order; i++)
                pred += coefs[i] * smp[t - order + i];
            r = smp[t] - (pred >> shift);
            putbits((unsigned int)r & ((1u << bits) - 1), bits);
        }
    }
}

/* residual section of a subframe */
static void write_residuals(const int *smp, int start, int nsamp,
                            const int *coefs, int order, int shift,
                            int porder)
{
    int partsize = nsamp >> porder;
    int npart = 1 << porder;
    int p, k, end = 0;

    putbits((unsigned int)porder, 6);      /* method 0 + partition order */
    for (p = 0; p < npart; p++) {
        int count;

        end += partsize;
        if (nsamp <= end)
            end = nsamp;
        count = end - start;
        rice_partition_cost(smp + start, count, coefs, order, shift, &k);
        write_partition(smp + start, count, coefs, order, shift, k);
        if (nsamp <= end)
            break;
        start = end;
    }
}

/*
 * Emit one subframe.  Semantics match the original's write_subframe():
 * mode 0 = constant, 1 = verbatim, 2 = fixed (order = 1..4),
 * 3 = LPC (order = 1..32, lpcbits = 1..15).
 * `shift` is the number of wasted low bits (already removed from smp),
 * `bps` the subframe depth including them.
 */
void write_subframe(const int *smp, int nsamp, int mode, int order,
                    int lpcbits, int shift, int bps)
{
    int typecode, warmup, i;

    switch (mode) {
    case 0:  typecode = 0; break;
    case 1:  typecode = 1; break;
    case 2:  typecode = order + 8; break;
    default: typecode = order + 31; break;
    }

    putbits((unsigned int)((shift != 0) + typecode * 2), 8);
    if (shift != 0) {
        for (i = shift - 1; i > 0; i--)
            putbits(0, 1);
        putbits(1, 1);
    }

    if (mode == 0) {
        putbits((unsigned int)smp[0], bps - shift);
        return;
    }
    if (mode == 1) {
        for (i = 0; i < nsamp; i++)
            putbits((unsigned int)smp[i], bps - shift);
        return;
    }

    warmup = order < nsamp ? order : nsamp;

    if (mode == 3) {
        int coefs[32];
        float maxc = 0.0f;
        int lo, hi, p, porder;
        float *co = lpcwork2;

        for (i = 0; i < nsamp; i++)
            lpcwork[i] = (float)smp[i];
        lpc_analyze(lpcwork, nsamp, co, order);

        for (i = 0; i < warmup; i++)
            putbits((unsigned int)smp[i], bps - shift);

        for (i = order; i >= 1; i--) {
            float a = co[i] < 0 ? -co[i] : co[i];
            if (a > maxc)
                maxc = a;
        }
        {
            float target = (float)(1 << (lpcbits - 1));
            p = 15;
            for (;;) {
                long double prod = (long double)(float)(1 << p) * maxc;
                if (prod < (long double)target)
                    break;
                if (--p <= 0)
                    break;
            }
        }

        putbits((unsigned int)(lpcbits - 1), 4);
        putbits((unsigned int)(p & 0x1f), 5);

        lo = -(1 << (lpcbits - 1));
        hi = (1 << (lpcbits - 1)) - 1;
        for (i = order - 1; i >= 0; i--) {
            long double prod = (long double)(float)(1 << p) * co[order - i];
            int v = (int)prod;
            if (v <= lo)
                v = lo;
            else if (v >= hi)
                v = hi;
            coefs[i] = v;
            putbits((unsigned int)v & ((1u << lpcbits) - 1), lpcbits);
        }

        best_rice_cost(smp, warmup, nsamp, coefs, order, p, &porder);
        write_residuals(smp, warmup, nsamp, coefs, order, p, porder);
    } else {
        int coefs[32];
        int porder;

        for (i = 0; i < order; i++)
            coefs[i] = fixedcoefs[order - 1][i];

        for (i = 0; i < warmup; i++)
            putbits((unsigned int)smp[i], bps - shift);

        best_rice_cost(smp, warmup, nsamp, coefs, order, 0, &porder);
        write_residuals(smp, warmup, nsamp, coefs, order, 0, porder);
    }
}
