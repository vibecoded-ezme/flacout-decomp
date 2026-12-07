/* small harness to compare the port's functions with the original */
#include "../src/flacout.h"
#include <stdlib.h>

#define SCHORD 8
extern float sched_coefs[9];
extern long double lpc_cost_range(const float *smp, int start, int end);

int main(int argc, char **argv)
{
    static int smp[65536];
    int n, mode, order, lpcbits, shift, bps;

    n = (int)fread(smp, 4, 65536, stdin);

    if (argc >= 2 && strcmp(argv[1], "est") == 0) {
        mode = atoi(argv[2]); order = atoi(argv[3]); lpcbits = atoi(argv[4]);
        shift = atoi(argv[5]); bps = atoi(argv[6]);
        printf("est = %d\n", est_subframe_bits(smp, n, mode, order,
                                              lpcbits, shift, bps));
    } else if (argc >= 2 && strcmp(argv[1], "lpc") == 0) {
        float buf[65536], co[64];
        int i;

        order = atoi(argv[2]);
        for (i = 0; i < n; i++)
            buf[i] = (float)smp[i];
        lpc_analyze(buf, n, co, order);
        printf("coefs:");
        for (i = 1; i <= order; i++)
            printf(" %.9g", co[i]);
        printf("\n");
    } else if (argc >= 2 && strcmp(argv[1], "blockcost") == 0) {
        float buf[65536];
        int i, start, end;

        start = atoi(argv[2]); end = atoi(argv[3]);
        for (i = 0; i < n; i++)
            buf[i] = (float)smp[i];
        printf("cost = %.9g\n", (double)lpc_cost_range(buf, start, end));
        printf("coefs:");
        for (i = 1; i <= SCHORD; i++)
            printf(" %.9g", sched_coefs[i]);
        printf("\n");
    }
    return 0;
}
