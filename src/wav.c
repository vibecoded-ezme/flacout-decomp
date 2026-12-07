/*
 * wav.c - RIFF/WAVE PCM loader
 */
#include "flacout.h"

#define FMT_PCM 1

int loadwav(const char *fname, int **buf, int *nsamp, int *rate,
            int *bytes, int *chan)
{
    FILE *f;
    unsigned int fsize, id, len;
    unsigned short tag, channels, bits;
    unsigned int samplerate;
    int nbytes;

    *buf = NULL;
    *nsamp = 0;
    *rate = 0;
    *bytes = 0;
    *chan = 0;

    f = fopen(fname, "rb");
    if (f == NULL) {
        statusprintf("loadwav:file not found\n");
        return 0;
    }
    fseek(f, 0, SEEK_END);
    fsize = (unsigned int)ftell(f);
    fseek(f, 0, SEEK_SET);

    fread(&id, 4, 1, f);
    fread(&len, 4, 1, f);
    fread(&len, 4, 1, f);          /* "WAVE", unchecked */
    if (id != 0x46464952) {        /* 'RIFF' */
        statusprintf("loadwav:RIFF header not found\n");
        return 0;
    }

    for (;;) {
        fread(&id, 4, 1, f);
        fread(&len, 4, 1, f);

        if (id == 0x61746164) {    /* 'data' */
            if (*rate != 0 && *bytes != 0 && *chan != 0) {
                *buf = (int *)malloc(len);
                if (*buf == NULL) {
                    statusprintf("loadwav:malloc failed\n");
                    return 0;
                }
                fread(*buf, len, 1, f);
                fclose(f);
                *nsamp = (int)(len / (unsigned int)(*chan * *bytes));
                return (int)fsize;
            }
            statusprintf("loadwav:header missing\n");
            return 0;
        }

        if (id == 0x20746d66) {    /* 'fmt ' */
            fread(&tag, 2, 1, f);
            fread(&channels, 2, 1, f);
            fread(&samplerate, 4, 1, f);
            fseek(f, 4, SEEK_CUR);                 /* nAvgBytesPerSec  */
            fseek(f, 2, SEEK_CUR);                 /* nBlockAlign      */
            fread(&bits, 2, 1, f);
            fseek(f, (int)((len - 15) & ~1u), SEEK_CUR);
            if (tag != FMT_PCM) {
                statusprintf("loadwav:unsupported PCM tag\n");
                return 0;
            }
            *rate = (int)samplerate;
            if (samplerate > 0x9fff6) {
                statusprintf("loadwav:%d unsupported sample rate\n",
                             (int)samplerate);
                return 0;
            }
            *chan = (int)channels;
            if ((int)channels < 1 || (int)channels > 8) {
                statusprintf("loadwav:%d channels unsupported\n",
                             (int)channels);
                return 0;
            }
            nbytes = ((int)bits + 7) >> 3;
            *bytes = nbytes;
            if (nbytes != 1 && nbytes != 2 && nbytes != 4) {
                statusprintf("loadwav:%d bytes per sample unsupported\n",
                             nbytes);
                return 0;
            }
            continue;
        }

        /* unknown chunk */
        if ((int)len < 0 || feof(f)) {
            statusprintf("loadwav:corrupted WAV header\n");
            return 0;
        }
        fseek(f, (int)((len + 1) & ~1u), SEEK_CUR);
    }
}
