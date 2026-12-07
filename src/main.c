/*
 * main.c - FLACOUT: WAV/FLAC to FLAC optimizing encoder
 *
 * Decompilation of the original flacout.exe (by Ken Silverman,
 * http://advsys.net/ken, build "Jul  3 2014").
 *
 * Usage:
 *   flacout [In:{WAV,FLAC}] (Out:FLAC) (options...)
 */
#include "flacout.h"
#include <time.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/select.h>
#include <termios.h>

#define setmode(fd, mode)   ((void)0)   /* O_BINARY is a no-op on Linux */

static void usage(void)
{
    statusprintf(
      "FLACOUT [In:{WAV,FLAC}] (Out:FLAC) (options...)                     %s\n",
      "Jul  3 2014");
    statusprintf("by Ken Silverman (http://advsys.net/ken)\n");
    statusprintf(" /b#    Select block size (suggest:576,1152,2048,4096,4608);"
                 " 0=vary size (def.)\n");
    statusprintf(" /kt    Keep file time\n");
    statusprintf(" /sub   Compress using FLAC subset (lax mode is default)\n");
    statusprintf(" /force Write file even if bigger.\n");
    statusprintf(" /v,q   Verbose/Quiet mode (use '-' as filename to specify"
                 " stdout)\n");
    statusprintf(" /y     Assume Yes at the 'overwrite file?' prompt\n");
}

/* --------------------------------------------------------------- */
/* console helpers: single key input like MSVC _getch() / _kbhit()  */
/* --------------------------------------------------------------- */

static int kbd_raw = 0;
static struct termios kbd_saved;

static void kbd_setup(void)
{
    struct termios t;

    if (kbd_raw || !isatty(0))
        return;
    tcgetattr(0, &kbd_saved);
    t = kbd_saved;
    t.c_lflag &= ~(ICANON | ECHO);
    t.c_cc[VMIN] = 1;
    t.c_cc[VTIME] = 0;
    tcsetattr(0, TCSANOW, &t);
    kbd_raw = 1;
}

static void kbd_restore(void)
{
    if (kbd_raw) {
        tcsetattr(0, TCSANOW, &kbd_saved);
        kbd_raw = 0;
    }
}

static int kbd_getch(void)
{
    unsigned char c;

    kbd_setup();
    if (read(0, &c, 1) != 1)
        return 0;
    return c;
}

static int kbd_kbhit(void)
{
    fd_set fds;
    struct timeval tv = { 0, 0 };

    if (!isatty(0))
        return 0;
    FD_ZERO(&fds);
    FD_SET(0, &fds);
    return select(1, &fds, NULL, NULL, &tv) > 0;
}

/* --------------------------------------------------------------- */

static int str_ieq(const char *a, const char *b)
{
    while (*a && *b) {
        int ca = *a++, cb = *b++;

        if (ca >= 'A' && ca <= 'Z')
            ca += 32;
        if (cb >= 'A' && cb <= 'Z')
            cb += 32;
        if (ca != cb)
            return 0;
    }
    return *a == 0 && *b == 0;
}

/* --------------------------------------------------------------- */

int main(int argc, char **argv)
{
    char inname[260], outname[260], tmpname[260];
    unsigned char frame[1024];
    unsigned char *sbuf = NULL;
    int in_idx = -1, out_idx = -1;
    int in_stdin = 0, out_stdout = 0;
    int blocksize = 0;         /* 0 = variable block sizes */
    int force = 0, assyeyes = 0, existed = 0;
    int nsamp, rate, bytes, chan;
    int insize, displaysize;
    int done, i, j, n, outsize;
    int have_time = 0;
    struct timespec sav_atim, sav_mtim;
    long long t0 = 0, t1 = 0, freq = 0;

    statusfp = stderr;

    if (argc < 2) {
        usage();
        exit(1);
    }

    for (i = 1; i < argc; i++) {
        const char *a = argv[i];

        if (a[0] == '-' || a[0] == '/') {
            if (a[1] == 0) {
                if (in_idx < 0) {
                    in_idx = i;
                    in_stdin = 1;
                } else if (out_idx < 0) {
                    out_idx = i;
                    out_stdout = 1;
                } else {
                    statusprintf(
                        "Too many filenames specified on cmdline\n");
                    usage();
                    exit(1);
                }
            } else {
                if (str_ieq(a + 1, "FORCE")) {
                    force = 1;
                } else if (str_ieq(a + 1, "SUB")) {
                    subset = 1;
                } else if (str_ieq(a + 1, "KT")) {
                    keeptime = 1;
                }
                if (a[1] == '?') {
                    usage();
                    exit(1);
                }
                if (a[1] == 'B' || a[1] == 'b') {
                    int v = atoi(a + 2);

                    if (v < 0xffff) {
                        v = atoi(a + 2);
                        if (v > 0 && v < 16)
                            v = 16;
                        blocksize = v;
                    } else {
                        blocksize = 0xffff;
                    }
                }
                if (a[1] == 'V' || a[1] == 'v')
                    verbose = 2;
                if (a[1] == 'Q' || a[1] == 'q')
                    verbose = 0;
                if (a[1] == 'Y' || a[1] == 'y')
                    assyeyes = 1;
            }
        } else if (in_idx < 0) {
            in_idx = i;
        } else if (out_idx < 0) {
            out_idx = i;
        } else {
            statusprintf("Too many filenames specified on cmdline\n");
            usage();
            exit(1);
        }
    }

    if (out_stdout == 0)
        statusfp = stdout;

    if (in_idx < 0) {
        statusprintf("Must specify a source or target audio file\n");
        usage();
        exit(1);
    }

    if (in_stdin == 0) {
        strcpy(inname, argv[in_idx]);
    } else {
        strcpy(inname, "(stdin)");
        setmode(0, 0x8000);
    }

    if (out_idx < 0) {
        if (in_stdin) {
            strcpy(outname, "stdin.png");
        } else {
            int len, lower;

            strcpy(outname, inname);
            len = (int)strlen(inname);
            existed = 1;
            lower = 0;
            for (j = 0; outname[j]; j++) {
                int c = (unsigned char)outname[j];

                if (c >= 'A' && c <= 'Z')
                    lower = 0;
                if (c >= 'a' && c <= 'z')
                    lower = 1;
            }
            if (len >= 5 && str_ieq(outname + len - 5, ".FLAC")) {
                assyeyes = 1;
                goto name_done;
            }
            if (len >= 4 && str_ieq(outname + len - 4, ".WAV")) {
                out_idx = 0;
                strcpy(outname + len - 4, lower ? ".flac" : ".FLAC");
                goto exists_check;
            }
            if (len + 5 >= 0x104)
                goto name_done;
            out_idx = 0;
            strcpy(outname + len, lower ? ".flac" : ".FLAC");
            goto exists_check;
        }
    } else {
        if (out_stdout) {
            strcpy(outname, "(stdout)");
            setmode(1, 0x8000);
        } else {
            int len, lower;

            strcpy(outname, argv[out_idx]);
            len = (int)strlen(outname);
            if (len >= 5 && str_ieq(outname + len - 5, ".FLAC"))
                goto name_done;
            if (len + 5 >= 0x104)
                goto name_done;
            lower = 0;
            for (j = 0; outname[j]; j++) {
                int c = (unsigned char)outname[j];

                if (c >= 'A' && c <= 'Z')
                    lower = 0;
                if (c >= 'a' && c <= 'z')
                    lower = 1;
            }
            {
                int len2 = (int)strlen(outname);

                strcpy(outname + len2, lower ? ".flac" : ".FLAC");
            }
        }
    }
name_done:
    if (out_idx >= 0) {
exists_check:
        {
            FILE *f = fopen(outname, "rb");

            if (f != NULL) {
                existed = 1;
                fclose(f);
                if (assyeyes == 0 && out_stdout == 0) {
                    int c;

                    statusprintf("%s already exists. Overwrite? (y/n) ",
                                 outname);
                    for (;;) {
                        c = kbd_getch();
                        if (c == 0x1b || c == 'N' || c == 'n') {
                            statusprintf("n\nOperation cancelled.\n");
                            exit(1);
                        }
                        if (c == 0 || c == 0xe0)
                            c = kbd_getch();
                        if (c == 'Y' || c == 'y')
                            break;
                    }
                    statusprintf("y\n");
                }
            }
        }
    }

    /* ---------------- load the source audio ---------------- */

    if (strlen(inname) < 4 || !str_ieq(inname + strlen(inname) - 4, ".WAV")) {
        insize = 0;
        nsamp = flacgethead(inname, &rate, &bytes, &chan, &insize);
        if (nsamp <= 0) {
            statusprintf("flacgethead failed");
            return 1;
        }
        sbuf = (unsigned char *)malloc((size_t)nsamp * bytes * chan);
        if (sbuf == NULL) {
            statusprintf("malloc failed");
            return 1;
        }
        if (flacrender((int *)sbuf, nsamp, bytes, chan) < 0) {
            statusprintf("flacrender failed");
            return 1;
        }
    } else {
        insize = loadwav(inname, (int **)&sbuf, &nsamp, &rate, &bytes, &chan);
        if (insize == 0) {
            statusprintf("loadwav failed");
            return 1;
        }
    }

    /* ---------------- status output / timers ---------------- */

    {
        FILE *f = fopen(inname, "rb");

        if (f == NULL) {
            displaysize = 0;
        } else {
            fseek(f, 0, SEEK_END);
            displaysize = (int)ftell(f);
            fclose(f);
        }
    }
    if (verbose != 0) {
        statusprintf(" In:%8d bytes            %s\n", displaysize, inname);
        statusprintf("Out:                          %s", outname);
    }

    if (keeptime) {
        struct stat st;

        if (stat(inname, &st) == 0) {
            sav_atim = st.st_atim;
            sav_mtim = st.st_mtim;
            have_time = 1;
        }
    }

    if (verbose != 0) {
        struct timespec ts;

        clock_gettime(CLOCK_MONOTONIC, &ts);
        freq = 1000000000LL;
        t0 = (long long)ts.tv_sec * 1000000000LL + ts.tv_nsec;
    }

    crctableinit();

    if (bytes == 1) {
        for (i = nsamp * chan - 1; i >= 0; i--)
            sbuf[i] ^= 0x80;
    }

    if (blocksize < 1) {
        float *mono = (float *)malloc((size_t)nsamp * sizeof(float));

        if (mono != NULL) {
            const unsigned char *p = sbuf;
            int stride = bytes * chan;

            for (i = 0; i < nsamp; i++, p += stride) {
                switch (bytes) {
                case 1:
                    mono[i] = (float)(int)(signed char)*p;
                    break;
                case 2:
                    mono[i] = (float)(int)(short)(p[0] | (p[1] << 8));
                    break;
                case 3: {
                    int v = ((p[2] << 8 | p[1]) << 8 | p[0]) << 8 >> 8;

                    mono[i] = (float)v;
                    break;
                }
                default:
                    mono[i] = (float)(int)(p[0] | (p[1] << 8) | (p[2] << 16)
                                          | (p[3] << 24));
                    break;
                }
            }
            if (sched_optimize(mono, nsamp) == 0)
                blocksize = 0x1000;
            free(mono);
        }
    }

    /* ---------------- open the output ---------------- */

    if (out_stdout == 0) {
        int fd;

        strcpy(tmpname, "flacout_tmpXXXXXX");
        fd = mkstemp(tmpname);
        if (fd < 0) {
            statusprintf("can't open file for writing");
            return 1;
        }
        outfp = fdopen(fd, "wb");
        if (outfp == NULL) {
            statusprintf("can't open file for writing");
            return 1;
        }
    } else {
        outfp = stdout;
    }

    /* ---------------- STREAMINFO ---------------- */

    fputc('f', outfp);
    fputc('L', outfp);
    fputc('a', outfp);
    fputc('C', outfp);

    {
        unsigned int v = be32swap(0x80000022);

        fwrite(&v, 4, 1, outfp);
    }
    if (blocksize < 1) {
        unsigned int v = be16swap(16);       /* min block size 16 */

        fwrite(&v, 2, 1, outfp);
        v = be16swap(0xffff);
        fwrite(&v, 2, 1, outfp);
    } else {
        unsigned int v = be16swap((unsigned int)blocksize);

        fwrite(&v, 2, 1, outfp);
        v = be16swap((unsigned int)blocksize);
        fwrite(&v, 2, 1, outfp);
    }
    {
        unsigned int v = 0;

        fwrite(&v, 3, 1, outfp);             /* min frame size */
        fwrite(&v, 3, 1, outfp);             /* max frame size */
    }
    {
        unsigned int v = be16swap((unsigned int)rate >> 4);

        fwrite(&v, 2, 1, outfp);
        v = be16swap((unsigned int)((bytes + (chan + rate * 8) * 4) * 0x80
                                    - 0x210));
        fwrite(&v, 2, 1, outfp);
        v = be32swap((unsigned int)nsamp);
        fwrite(&v, 4, 1, outfp);
    }
    {
        MD5_CTX ctx;
        unsigned char digest[16];

        md5_init(&ctx);
        md5_update(&ctx, sbuf, (unsigned int)nsamp * bytes * chan);
        md5_final(&ctx, digest);
        fwrite(digest, 16, 1, outfp);
    }

    if (verbose > 1)
        statusprintf("\n");

    /* ---------------- encode the frames ---------------- */

    blockidx = 0;
    for (done = 0; done < nsamp; done += n) {
        int porder, hdrbits;
        int assignment, nchans_eff;
        struct {
            int cost, mode, order, lpcbits, shift, bps;
        } res[8];
        int chans[8];

        /* block length */
        if (blocksize < 1) {
            n = blocklens[blockidx];
            if (nsamp - done <= n)
                n = nsamp - done;
            blockidx++;
            if (verbose > 1)
                statusprintf("[%d]", n);
        } else {
            n = nsamp - done;
            if (blocksize <= n)
                n = blocksize;
        }
        if (subset != 0) {
            if (rate < 0xbb81) {
                if (0x1200 < n)
                    n = 0x1200;
            } else if (0x3fff < n) {
                n = 0x4000;
            }
        }

        /* frame header */
        frame[1] = (unsigned char)((blocksize < 1 ? 1 : 0) + 0xf8);
        frame[0] = 0xff;
        if (n < 0x801) {
            if (n == 0x800) frame[2] = 0xb0;
            else if (n < 0x241) {
                if (n == 0x240) frame[2] = 0x20;
                else if (n == 0xc0) frame[2] = 0x10;
                else if (n == 0x100) frame[2] = 0x80;
                else if (n == 0x200) frame[2] = 0x90;
                else goto blkcode_ext;
            } else if (n == 0x400) frame[2] = 0xa0;
            else if (n == 0x480) frame[2] = 0x30;
            else goto blkcode_ext;
        } else if (n < 0x2001) {
            if (n == 0x2000) frame[2] = 0xd0;
            else if (n == 0x900) frame[2] = 0x40;
            else if (n == 0x1000) frame[2] = 0xc0;
            else if (n == 0x1200) frame[2] = 0x50;
            else goto blkcode_ext;
        } else {
            if (n == 0x4000) frame[2] = 0xe0;
            else if (n == 0x8000) frame[2] = 0xf0;
            else {
blkcode_ext:
                if (n < 0x101) {
                    frame[2] = 0x60;
                    porder = 8;              /* extra byte count */
                } else {
                    frame[2] = 0x70;
                    porder = 0x10;
                }
                goto blkcode_done;
            }
        }
        porder = 0;
blkcode_done:
        /* sample rate code (subset mode only) */
        hdrbits = 0;
        if (subset != 0) {
            if (rate < 0xac45) {
                if (rate == 0xac44) frame[2] += 9;
                else if (rate < 0x5623) {
                    if (rate == 0x5622) frame[2] += 6;
                    else if (rate == 8000) frame[2] += 4;
                    else if (rate == 16000) frame[2] += 5;
                    else goto rate_ext;
                } else {
                    if (rate == 24000) frame[2] += 7;
                    else if (rate == 32000) frame[2] += 8;
                    else goto rate_ext;
                }
            } else if (rate < 0x17701) {
                if (rate == 96000) frame[2] += 11;
                else if (rate == 48000) frame[2] += 10;
                else if (rate == 0x15888) frame[2] += 1;
                else goto rate_ext;
            } else {
                if (rate == 0x2b110) frame[2] += 2;
                else if (rate == 0x2ee00) frame[2] += 3;
                else {
rate_ext:
                    if (rate % 1000 == 0 && rate < 0x3e419) {
                        hdrbits = 1;
                        frame[2] += 12;
                    } else if (rate < 0x10000) {
                        hdrbits = 2;
                        frame[2] += 13;
                    } else {
                        if (rate % 10 != 0 || 0x9fff6 < rate) {
                            statusprintf(
                                "WARNING:%d samprate not Subset!\n", rate);
                            goto rate_done;
                        }
                        hdrbits = 3;
                        frame[2] += 14;
                    }
                }
            }
        }
rate_done:
        frame[3] = 0;
        if (subset != 0) {
            if (bytes == 1) frame[3] = 2;
            else if (bytes == 2) frame[3] = 8;
            else if (bytes == 3) frame[3] = 0xc;
            else statusprintf("WARNING:%d bits per sample not Subset!\n",
                              bytes * 8);
        }

        /* coded frame / sample number */
        {
            unsigned int fnum = (blocksize < 1)
                              ? (unsigned int)done
                              : (unsigned int)(done / blocksize);

            j = writeutf8(frame + 4, fnum);
        }
        {
            int len = 4 + j;

            if (0xf < porder) {
                frame[len++] = (unsigned char)((n - 1) >> 8);
            }
            if (7 < porder) {
                frame[len++] = (unsigned char)(n - 1);
            }
            if (hdrbits == 1) {
                frame[len++] = (unsigned char)(rate / 1000);
            } else if (hdrbits == 2) {
                frame[len++] = (unsigned char)(rate >> 8);
                frame[len++] = (unsigned char)rate;
            } else if (hdrbits == 3) {
                frame[len++] = (unsigned char)((rate / 10) >> 8);
                frame[len++] = (unsigned char)(rate / 10);
            }

            if (verbose == 1) {
                statusprintf("\rOut: %d/%d (%.1f%%)", done, nsamp,
                             (double)((long double)done * 100.0
                                      / (long double)nsamp));
            } else if (verbose >= 2) {
                statusprintf("\n%d/%d (%.1f%%)", done, nsamp,
                             (double)((long double)done * 100.0
                                      / (long double)nsamp));
            }

            /* ---- extract the channel planes ---- */
            {
                int off = done * bytes * chan;

                for (i = 0; i < chan; i++) {
                    const unsigned char *p = sbuf + off;
                    int stride = bytes * chan;

                    for (j = 0; j < n; j++, p += stride) {
                        int v;

                        switch (bytes) {
                        case 1:
                            v = (int)(signed char)*p;
                            break;
                        case 2:
                            v = (int)(short)(p[0] | (p[1] << 8));
                            break;
                        case 3:
                            v = ((p[2] << 8 | p[1]) << 8 | p[0]) << 8 >> 8;
                            break;
                        default:
                            v = (int)(p[0] | (p[1] << 8) | (p[2] << 16)
                                     | (p[3] << 24));
                            break;
                        }
                        samp[i][j] = v;
                    }
                    off += bytes;
                }
            }

            nchans_eff = chan;
            if (chan == 2) {
                for (j = n - 1; j >= 0; j--) {
                    samp[2][j] = samp[0][j] - samp[1][j];
                    samp[3][j] = (samp[0][j] + samp[1][j]) >> 1;
                }
                nchans_eff = 4;
            }

            /* ---- search the best subframe for every plane ---- */
            for (i = 0; i < nchans_eff; i++) {
                int *s = samp[i];
                unsigned int u;
                int shift, bps, best, bestmode, bestorder, bestlpcbits;
                int bestnl, cnt, o, lb, c;

                u = (unsigned int)s[0];
                cnt = n - 1;
                if (cnt > 0) {
                    j = n - 1;
                    do {
                        u |= (unsigned int)s[j];
                        if (u & 1)
                            break;
                        cnt--;
                        j--;
                    } while (cnt > 0);
                }
                shift = 0;
                if (u != 0) {
                    while ((u >> shift & 1) == 0)
                        shift++;
                    if (shift != 0)
                        for (j = 0; j < n; j++)
                            s[j] >>= shift;
                }

                bps = bytes * 8;
                if (chan == 2 && i == 2)
                    bps++;

                best = est_subframe_bits(s, n, 1, 0, 0, shift, bps);
                if (verbose > 1)
                    statusprintf("\n1,--,--:%5d\n", best);
                bestmode = 1;
                bestorder = 0;
                bestlpcbits = 0;

                /* constant? */
                j = n - 1;
                while (j > 0 && s[j] == s[0])
                    j--;
                if (j == 0) {
                    c = est_subframe_bits(s, n, 0, 0, 0, shift, bps);
                    if (verbose > 1)
                        statusprintf("0,--,--:%5d\n", c);
                    if (c < best) {
                        bestmode = 0;
                        best = c;
                    }
                }

                /* fixed predictors */
                for (o = 1; o < 5; o++) {
                    c = est_subframe_bits(s, n, 2, o, 0, shift, bps);
                    if (verbose > 1)
                        statusprintf("2,%2d,--:%5d\n", o, c);
                    if (c < best) {
                        bestmode = 2;
                        bestorder = o;
                        best = c;
                    }
                }

                /* LPC */
                bestnl = best;   /* best non-LPC cost; the original's verbose
 * display shows LPC estimates relative to this */
                for (o = 1; o < 0x21; o++) {
                    int rowbest = 0x7fffffff, rowbits = 0;

                    if (kbd_kbhit() && kbd_getch() == 0x1b) {
                        if (out_stdout == 0) {
                            fclose(outfp);
                            remove(tmpname);
                        } else {
                            fflush(outfp);
                        }
                        free(sbuf);
                        statusprintf("\nOperation aborted.\n");
                        kbd_restore();
                        return 1;
                    }
                    if (subset != 0 && rate < 0xbb81) {
                        if (o == 0xd)
                            break;
                    }
                    if (verbose > 1)
                        statusprintf("%2d,", o);
                    for (lb = 1; lb < 0x10; lb++) {
                        c = est_subframe_bits(s, n, 3, o, lb, shift, bps);
                        if (verbose > 1) {
                            if (c == 0x7fffffff)
                                statusprintf(" [x] ");
                            else
                                statusprintf("%5d", c - bestnl);
                        }
                        if (c < rowbest) {
                            rowbest = c;
                            rowbits = lb;
                        }
                    }
                    if (verbose > 1)
                        statusprintf("\n");
                    if (rowbest < best) {
                        bestmode = 3;
                        bestorder = o;
                        bestlpcbits = rowbits;
                        best = rowbest;
                    }
                }

                if (verbose > 1)
                    statusprintf(
                        "best: mode:%d order:%d lpcbits:%d, %d bits\n",
                        bestmode, bestorder, bestlpcbits, best);

                res[i].cost = best;
                res[i].mode = bestmode;
                res[i].order = bestorder;
                res[i].lpcbits = bestlpcbits;
                res[i].shift = shift;
                res[i].bps = bps;
            }

            /* ---- choose the channel assignment ---- */
            if (chan != 2) {
                assignment = chan - 1;
                for (i = 0; i < chan; i++)
                    chans[i] = i;
            } else {
                int combo[4], bestc, t;

                combo[0] = res[0].cost + res[1].cost;
                combo[1] = res[0].cost + res[2].cost;
                combo[2] = res[1].cost + res[2].cost;
                combo[3] = res[3].cost + res[2].cost;
                bestc = 0;
                for (t = 3; t > 0; t--)
                    if (combo[t] < combo[bestc])
                        bestc = t;
                switch (bestc) {
                case 0:
                    assignment = 1;
                    chans[0] = 0; chans[1] = 1;
                    break;
                case 1:
                    assignment = 8;
                    chans[0] = 0; chans[1] = 2;
                    break;
                case 2:
                    assignment = 9;
                    chans[0] = 2; chans[1] = 1;
                    break;
                default:
                    assignment = 10;
                    chans[0] = 3; chans[1] = 2;
                    break;
                }
            }

            /* ---- write the header CRC and the subframes ---- */
            frame[3] = (unsigned char)(frame[3] + assignment * 0x10);

            {
                unsigned char crc = 0;

                for (j = 0; j < len; j++)
                    crc = crc8table[frame[j] ^ crc];
                frame[len] = crc;
            }
            fwrite(frame, len + 1, 1, outfp);

            crc16 = 0;
            for (j = 0; j < len + 1; j++)
                crc16 = crc16table[((crc16 >> 8) & 0xff) ^ frame[j]]
                      ^ ((crc16 & 0xff) << 8);

            bitbuf = 0;
            bitcnt = 0;
            for (i = 0; i < chan; i++) {
                int p = chans[i];

                write_subframe(samp[p], n, res[p].mode, res[p].order,
                               res[p].lpcbits, res[p].shift, res[p].bps);
            }
            if (bitcnt != 0) {
                fputc(bitbuf, outfp);
                crc16 = crc16table[((crc16 >> 8) & 0xff)
                                   ^ (bitbuf & 0xff)]
                      ^ ((crc16 & 0xff) << 8);
                bitbuf = 0;
                bitcnt = 0;
            }
            fputc((crc16 >> 8) & 0xff, outfp);
            fputc(crc16 & 0xff, outfp);
        }
    }

    /* ---------------- finish ---------------- */

    outsize = (int)ftell(outfp);
    if (verbose == 1)
        statusprintf("\rOut:%8d bytes           \n", outsize);
    else if (verbose >= 2)
        statusprintf("Out:%8d bytes\n", outsize);

    if (out_stdout == 0)
        fclose(outfp);
    else
        fflush(outfp);

    if (blocklens != NULL) {
        free(blocklens);
        blocklens = NULL;
    }

    if (outsize < insize || force != 0) {
        if (existed != 0)
            remove(outname);
        if (rename(tmpname, outname) != 0) {
            remove(tmpname);
            free(sbuf);
            statusprintf("\nError writing %s!\n", outname);
            kbd_restore();
            return 1;
        }
        statusprintf("Wrote %s\n", outname);
    } else {
        remove(tmpname);
        free(sbuf);
        if (out_idx < 1) {
            statusprintf("Unable to compress further.");
            kbd_restore();
            return 1;
        }
        if (existed != 0)
            remove(outname);
        {
            FILE *inf = fopen(inname, "rb");
            static unsigned char scratch[0x200000];

            outfp = fopen(outname, "wb");
            do {
                n = (int)fread(scratch, 1, sizeof(scratch), inf);
                fwrite(scratch, 1, n, outfp);
            } while (!feof(inf));
            fclose(outfp);
            fclose(inf);
        }
        statusprintf("Unable to compress further. (copying)\n");
    }

    if (keeptime != 0 && have_time != 0) {
        struct timespec times[2];

        times[0] = sav_atim;
        times[1] = sav_mtim;
        utimensat(AT_FDCWD, outname, times, 0);
    }

    if (verbose != 0) {
        struct timespec ts;

        clock_gettime(CLOCK_MONOTONIC, &ts);
        t1 = (long long)ts.tv_sec * 1000000000LL + ts.tv_nsec;
        statusprintf("Took %.3f sec.\n",
                     (double)((long double)(t1 - t0) / (long double)freq));
    }

    free(sbuf);
    kbd_restore();
    return 0;
}
