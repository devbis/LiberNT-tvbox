/*
 * PROJECT:     LiberNT Mali-450 user-mode support
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Reads or changes the GPU clock (aclk_gpu_pre) at run time; the setting is lost at reboot
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 *
 *   m450clk.exe                 prints CLKSEL_CON44
 *   m450clk.exe <mux> <div>     mux 0 cpll 594, 1 gpll 576, 2 hdmiphy, 3 usb480m (480); rate = source / (div + 1)
 */

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "m450kmt.h"

int
main(int argc, char **argv)
{
    M450KMT_DEVICE *Dev;
    M450KMT_STATUS Status;
    uint32_t Before = 0, After = 0;

    setvbuf(stdout, NULL, _IONBF, 0);
    Status = m450kmt_open(&Dev);
    if (!M450KMT_OK(Status))
    {
        printf("open failed 0x%08x\n", (unsigned)Status);
        return 1;
    }
    if (argc >= 2 && strcmp(argv[1], "cpll") == 0)
    {
        uint32_t Con0 = 0;

        Status = m450kmt_cpll_scale(Dev, &Con0);
        printf("cpll scale: status 0x%08x, CPLL CON0 %08x\n", (unsigned)Status, Con0);
        return 0;
    }
    if (argc >= 2 && argv[1][0] == 's')
    {
        uint64_t S[8];

        Status = m450kmt_job_stats(Dev, S);
        if (S[0] == 0)
            S[0] = 1;
        printf("status 0x%08x freq %llu Hz\n", (unsigned)Status, (unsigned long long)S[0]);
        printf("gp: %llu jobs, %.3f ms total (%.3f ms/job)\n", (unsigned long long)S[2], S[1] * 1000.0 / S[0],
               S[2] ? S[1] * 1000.0 / S[0] / S[2] : 0.0);
        printf("pp: %llu jobs, %.3f ms total (%.3f ms/job)\n", (unsigned long long)S[4], S[3] * 1000.0 / S[0],
               S[4] ? S[3] * 1000.0 / S[0] / S[4] : 0.0);
        printf("flips %llu; idle gaps %.3f ms over %llu samples (%.3f ms each)\n", (unsigned long long)S[5], S[6] * 1000.0 / S[0],
               (unsigned long long)S[7], S[7] ? S[6] * 1000.0 / S[0] / S[7] : 0.0);
        return 0;
    }
    if (argc >= 3 && (argv[1][0] == 'r' || argv[1][0] == 'v' || argv[1][0] == 'p'))
    {
        int I;

        for (I = 2; I < argc; I++)
        {
            uint32_t Offset = (uint32_t)strtoul(argv[I], NULL, 0), Value = 0;

            Status = m450kmt_peek(Dev, argv[1][0] == 'p' ? 2 : (argv[1][0] == 'v' ? 1 : 0), Offset, &Value);
            printf("%s[0x%03x] = %08x (status 0x%08x)\n", argv[1][0] == 'p' ? "pwm" : (argv[1][0] == 'v' ? "vop" : "cru"), Offset, Value, (unsigned)Status);
        }
        return 0;
    }
    if (argc < 3)
        Status = m450kmt_set_clock(Dev, 0xFFFFFFFFu, 0xFFFFFFFFu, &Before, &After);   /* invalid div: only reports */
    else
        Status = m450kmt_set_clock(Dev, (uint32_t)strtoul(argv[1], NULL, 0), (uint32_t)strtoul(argv[2], NULL, 0), &Before, &After);
    printf("status 0x%08x, clksel44 %08x -> %08x (mux %u div %u)\n", (unsigned)Status, Before, After, (After >> 6) & 3, After & 0x1F);
    return 0;
}
