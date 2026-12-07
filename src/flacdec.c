/*
 * flacdec.c - FLAC input support: flacgethead() + flacrender()
 *
 * Reads a FLAC stream and renders decoded PCM samples.  This mirrors the
 * behaviour of the decoder that was compiled into the original flacout.exe:
 *  - STREAMINFO supplies rate / channels / bps / total samples
 *  - frame and subframe headers, partitioned Rice residuals (with raw
 *    escapes), constant / verbatim / fixed / LPC subframes
 *  - stereo de-correlation for left-side, right-side and mid-side
 * The decoded samples are written to the caller's buffer as interleaved
 * little endian PCM of the requested byte width (8 bit output is stored
 * unsigned, i.e. xor 0x80).
 */
#include "flacout.h"

static FILE *flacfp;
static int flac_maxblk;
static int flac_chan;
static int flac_bps;
static int flac_total;
static int flac_bytes;

/* ---------------------------------------------------------------- */
/* buffered MSB first bit reader                                     */
/* ---------------------------------------------------------------- */

static unsigned int bitcache;    /* up to 32 buffered bits, MSB first */
static int bitavail;             /* number of valid bits in bitcache  */

static void bitinit(void)
{
    bitcache = 0;
    bitavail = 0;
}

/* make sure at least n bits (0 <= n <= 32) are available */
static int bitfill(int n)
{
    while (bitavail < n) {
        int c = fgetc(flacfp);
        if (c < 0)
            return -1;
        bitcache |= (unsigned int)c << (24 - bitavail);
        bitavail += 8;
    }
    return 0;
}

static unsigned int getbits(int n)
{
    unsigned int v;

    if (n <= 0)
        return 0;
    if (bitfill(n) < 0)
        return 0;
    v = bitcache >> (32 - n);
    bitcache <<= n;
    bitavail -= n;
    return v;
}

/* read n bits and sign extend (two's complement value of width n) */
static int getbits_signed(int n)
{
    unsigned int v = getbits(n);

    if (n <= 0)
        return 0;
    if (n < 32 && (v & (1u << (n - 1))))
        v |= ~((1u << n) - 1);
    return (int)v;
}

/* unary: count zeros up to and including the stop bit */
static int getunary(void)
{
    int n = 0;

    for (;;) {
        if (bitfill(1) < 0)
            return n;
        if (bitcache & 0x80000000u) {
            bitcache <<= 1;
            bitavail -= 1;
            return n;
        }
        bitcache <<= 1;
        bitavail -= 1;
        n++;
    }
}

/* ---------------------------------------------------------------- */

int flacgethead(const char *fname, int *rate, int *bytes, int *chan,
                int *fsize)
{
    unsigned int v, w;
    unsigned char buf[34];
    int last;

    flacfp = fopen(fname, "rb");
    if (flacfp == NULL)
        return -1;

    fseek(flacfp, 0, SEEK_END);
    if (fsize != NULL)
        *fsize = (int)ftell(flacfp);
    fseek(flacfp, 0, SEEK_SET);

    if (fread(&v, 4, 1, flacfp) != 1) {
        fclose(flacfp);
        return -1;
    }
    if (be32swap(v) != 0x664c6143) {       /* 'fLaC' */
        fclose(flacfp);
        return -1;
    }

    do {
        if (fread(&v, 4, 1, flacfp) != 1) {
            fclose(flacfp);
            return -1;
        }
        v = be32swap(v);
        last = (int)v < 0;
        if ((v & 0x7f000000u) == 0) {      /* STREAMINFO */
            fread(buf, 0x22, 1, flacfp);
            flac_maxblk = (buf[2] << 8) | buf[3];
            w = ((unsigned int)buf[10] << 24) | ((unsigned int)buf[11] << 16)
              | ((unsigned int)buf[12] << 8) | (unsigned int)buf[13];
            flac_chan = (int)((w >> 9) & 7) + 1;
            flac_bps = (int)((w >> 4) & 0x1f) + 1;
            flac_total = (int)(((unsigned int)buf[14] << 24)
                             | ((unsigned int)buf[15] << 16)
                             | ((unsigned int)buf[16] << 8)
                             | (unsigned int)buf[17]);
            if (rate != NULL)
                *rate = (int)(w >> 12);
        } else {
            fseek(flacfp, (int)(v & 0xffffff), SEEK_CUR);
        }
    } while (!last);

    flac_bytes = (flac_bps + 7) >> 3;
    if (bytes != NULL)
        *bytes = flac_bytes;
    if (chan != NULL)
        *chan = flac_chan;
    return flac_total;
}

/*
 * Decode up to nsamp samples per channel.  Returns the number of samples
 * decoded per channel or -1 on error.  buf receives interleaved PCM of
 * width `bytes`, `chan` channels.
 */
int flacrender(int *buf, int nsamp, int bytes, int chan)
{
    static int plane[8][MAXBLKSAMP];
    int done = 0;

    if (nsamp > flac_total)
        nsamp = flac_total;

    bitinit();

    while (done < nsamp) {
        unsigned int hdr;
        int blk, bps, chans, assign, bpscode, bscode, srcode;
        int c, i, j, blkout;
        int sidechan;

        if (bitfill(14) < 0)
            break;
        hdr = getbits(14);
        if (hdr != 0x3ffe) {               /* sync 11111111111110 */
            fclose(flacfp);
            return -1;
        }
        getbits(1);                        /* reserved              */
        getbits(1);                        /* blocking strategy     */
        bscode = (int)getbits(4);
        srcode = (int)getbits(4);
        assign = (int)getbits(4);
        bpscode = (int)getbits(3);
        getbits(1);                        /* pad                   */

        if (assign == 0)
            chans = flac_chan;
        else
            chans = assign + 1;
        if (chans > 8)
            chans = 8;

        /* block size */
        switch (bscode) {
        case 0:
            blk = flac_maxblk;
            break;
        case 1:
            blk = 192;
            break;
        case 2: case 3: case 4: case 5:
            blk = 576 << (bscode - 2);
            break;
        case 6:
            blk = (int)getbits(8) + 1;
            break;
        case 7:
            blk = (int)getbits(16) + 1;
            break;
        default:
            blk = 256 << (bscode - 8);
            break;
        }
        if (blk > MAXBLKSAMP)
            blk = MAXBLKSAMP;

        /* sample rate (values are not needed after flacgethead) */
        switch (srcode) {
        case 12:
            getbits(8);
            break;
        case 13: case 14:
            getbits(16);
            break;
        default:
            break;
        }

        /* bits per sample */
        switch (bpscode) {
        case 0: bps = flac_bps; break;
        case 1: bps = 8; break;
        case 2: bps = 12; break;
        case 4: bps = 16; break;
        case 5: bps = 20; break;
        case 6: bps = 24; break;
        case 7: bps = 32; break;
        default:
            fclose(flacfp);
            return -1;
        }

        blkout = blk;
        if (blkout > nsamp - done)
            blkout = nsamp - done;

        for (c = 0; c < chans; c++) {
            int *out = plane[c];
            int type, wasted, order, shift, sbps;
            int coef[32];
            int hdrbyte;

            /* the side channel of a stereo pair uses one extra bit */
            sidechan = (c == 0) ? (assign == 9) : ((assign & 0xd) == 8);
            sbps = bps + (sidechan ? 1 : 0);

            hdrbyte = (int)getbits(8);
            if (hdrbyte & 0x80) {
                fclose(flacfp);
                return -1;
            }
            type = (hdrbyte >> 1) & 0x3f;
            wasted = hdrbyte & 1;

            if (wasted) {
                int z = getunary();
                wasted = z + 1;
                sbps -= wasted;
            }

            if (type == 0) {               /* constant */
                int v = getbits_signed(sbps);
                for (i = 0; i < blk; i++)
                    out[i] = v;
            } else if (type == 1) {        /* verbatim */
                for (i = 0; i < blk; i++)
                    out[i] = getbits_signed(sbps);
            } else {
                if (type < 0x20) {         /* fixed predictor */
                    order = type & 7;
                    switch (order) {
                    case 0: break;
                    case 1: coef[0] = 1; break;
                    case 2: coef[0] = 2; coef[1] = -1; break;
                    case 3: coef[0] = 3; coef[1] = -3; coef[2] = 1; break;
                    case 4: coef[0] = 4; coef[1] = -6;
                            coef[2] = 4; coef[3] = -1; break;
                    default:
                        fclose(flacfp);
                        return -1;
                    }
                    shift = 0;
                } else {                   /* LPC */
                    int prec;
                    order = (type & 0x1f) + 1;
                    prec = (int)getbits(4) + 1;
                    shift = getbits_signed(5);
                    if (prec == 16) {
                        fclose(flacfp);
                        return -1;
                    }
                    for (i = 0; i < order; i++)
                        coef[i] = getbits_signed(prec);
                }
                for (i = 0; i < order && i < blk; i++)
                    out[i] = getbits_signed(sbps);

                /* partitioned Rice residuals */
                {
                    int rh = (int)getbits(6);
                    int method = rh >> 4;      /* 0 = rice4, 1 = rice5 */
                    int porder = rh & 0xf;
                    int npart = 1 << porder;
                    int esc = method ? 31 : 15;
                    int pbits = method ? 5 : 4;
                    int pos = order;
                    int p;

                    for (p = 0; p < npart; p++) {
                        int count = (blk >> porder) - (p == 0 ? order : 0);
                        int k;

                        if (count <= 0) {
                            pos += count > 0 ? count : 0;
                            continue;
                        }
                        k = (int)getbits(pbits);
                        if (k == esc) {
                            int rawbits = (int)getbits(5);
                            for (j = 0; j < count; j++)
                                out[pos++] = rawbits ?
                                    getbits_signed(rawbits) : 0;
                        } else {
                            for (j = 0; j < count; j++) {
                                int u = getunary() << k;
                                if (k)
                                    u |= (int)getbits(k);
                                out[pos++] = (u >> 1) ^ -(u & 1);
                            }
                        }
                    }
                }

                /* prediction */
                for (i = order; i < blk; i++) {
                    long long sum = 0;
                    for (j = 0; j < order; j++)
                        sum += (long long)coef[j] * out[i - 1 - j];
                    if (shift >= 0)
                        out[i] += (int)(sum >> shift);
                    else
                        out[i] += (int)(sum << -shift);
                }
            }

            if (wasted) {
                for (i = 0; i < blk; i++)
                    out[i] <<= wasted;
            }
        }

        /* stereo de-correlation */
        if (assign == 8) {
            for (i = 0; i < blk; i++)
                plane[1][i] = plane[0][i] - plane[1][i];
        } else if (assign == 9) {
            for (i = 0; i < blk; i++)
                plane[0][i] = plane[0][i] + plane[1][i];
        } else if (assign == 10) {
            for (i = 0; i < blk; i++) {
                int side = plane[1][i];
                int mid = plane[0][i];
                int t = (side & 1) + mid * 2;
                plane[0][i] = (t + side) >> 1;
                plane[1][i] = (t - side) >> 1;
            }
        }

        /* pack output */
        {
            int n = blkout;
            unsigned char *d = (unsigned char *)buf;

            for (i = 0; i < n; i++) {
                for (c = 0; c < chan; c++) {
                    int s = (c < chans) ? plane[c][i] : 0;

                    switch (bytes) {
                    case 1:
                        *d++ = (unsigned char)((s & 0xff) ^ 0x80);
                        break;
                    case 2:
                        *d++ = (unsigned char)(s & 0xff);
                        *d++ = (unsigned char)((s >> 8) & 0xff);
                        break;
                    case 3:
                        *d++ = (unsigned char)(s & 0xff);
                        *d++ = (unsigned char)((s >> 8) & 0xff);
                        *d++ = (unsigned char)((s >> 16) & 0xff);
                        break;
                    default:
                        *d++ = (unsigned char)(s & 0xff);
                        *d++ = (unsigned char)((s >> 8) & 0xff);
                        *d++ = (unsigned char)((s >> 16) & 0xff);
                        *d++ = (unsigned char)((s >> 24) & 0xff);
                        break;
                    }
                }
            }
        }

        /* skip frame CRC */
        getbits(16);

        done += blkout;
    }

    fclose(flacfp);
    return done;
}
