/*
 * PROJECT:     LiberNT Mali-450 user-mode support
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Console test: the clear job of probe/m450selftest, but through D3DKMT, dxgkrnl and the miniport
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include <windows.h>
#include <stdio.h>
#include <string.h>
#include "m450kmt.h"
#include "../probe/selftest_data.h"

/* One buffer holds every region; the maps put each region at the virtual address the job data expects. */
#define OFF_PLB_STREAM  0x00000u
#define OFF_PLB         0x01000u
#define OFF_PLBU_CMD    0x03000u
#define OFF_PP_STREAM   0x04000u
#define OFF_RSW         0x05000u
#define OFF_FB          0x06000u
#define OFF_HEAP        0x0A000u
#define BO_SIZE         (OFF_HEAP + HEAP_SIZE)

static void
Region(M450KMT_MAP *Map, const M450KMT_BO *Bo, uint64_t Va, uint64_t Off, uint64_t Size)
{
    Map->Bo = Bo;
    Map->Flags = M450PACK_MAP_READ | M450PACK_MAP_WRITE;
    Map->GpuVa = Va;
    Map->Offset = Off;
    Map->Size = Size;
}

int
main(void)
{
    M450KMT_DEVICE *Dev;
    M450KMT_INFO Info;
    M450KMT_BO Bo;
    M450KMT_MAP Maps[7];
    M450PACK_GP_JOB Gp;
    M450PACK_PP_JOB Pp;
    M450KMT_STATUS Status;
    uint8_t *Cpu;
    uint32_t *P;
    uint32_t X, Y, I, Match = 0, Pristine = 0, First;

    Status = m450kmt_open(&Dev);
    printf("m450kmt_open: 0x%08x\n", (unsigned)Status);
    if (!M450KMT_OK(Status))
        return 1;
    m450kmt_info(Dev, &Info);
    printf("GP %08x PP %08x x%u L2 %08x\n", Info.GpVersion, Info.PpVersion, Info.PpCount, Info.L2Size);

    Status = m450kmt_bo_create(Dev, BO_SIZE, &Bo);
    printf("bo_create(%u KiB): 0x%08x\n", BO_SIZE / 1024, (unsigned)Status);
    if (!M450KMT_OK(Status))
        return 2;
    Status = m450kmt_bo_map(Dev, &Bo, (void **)&Cpu);
    printf("bo_map: 0x%08x cpu %p\n", (unsigned)Status, Cpu);
    if (!M450KMT_OK(Status))
        return 3;

    memset(Cpu, 0, BO_SIZE);
    P = (uint32_t *)(Cpu + OFF_PLB_STREAM);
    for (I = 0; I < SELFTEST_TILED_W * SELFTEST_TILED_H; I++)
        P[I] = VA_PLB + I * PLB_BLK_SIZE;
    memcpy(Cpu + OFF_PLBU_CMD, SelfTestPlbuCmd, sizeof(SelfTestPlbuCmd));
    P = (uint32_t *)(Cpu + OFF_PP_STREAM);
    I = 0;
    for (Y = 0; Y < SELFTEST_TILED_H; Y++)
    {
        for (X = 0; X < SELFTEST_TILED_W; X++)
        {
            uint32_t PlbVa = VA_PLB + (Y * SELFTEST_TILED_W + X) * PLB_BLK_SIZE;

            P[I++] = 0;
            P[I++] = 0xB8000000u | X | (Y << 8);
            P[I++] = 0xE0000002u | ((PlbVa >> 3) & ~0xE0000003u);
            P[I++] = 0xB0000000u;
        }
    }
    P[I++] = 0;
    P[I++] = 0xBC000000u;
    P[I++] = 0;
    P[I++] = 0;
    P = (uint32_t *)(Cpu + OFF_FB);
    for (I = 0; I < 0x4000 / 4; I++)
        P[I] = 0xDEADBEEFu;

    Region(&Maps[0], &Bo, VA_PLB_STREAM, OFF_PLB_STREAM, 0x1000);
    Region(&Maps[1], &Bo, VA_PLB, OFF_PLB, 0x2000);
    Region(&Maps[2], &Bo, VA_PLBU_CMD, OFF_PLBU_CMD, 0x1000);
    Region(&Maps[3], &Bo, VA_PP_STREAM, OFF_PP_STREAM, 0x1000);
    Region(&Maps[4], &Bo, VA_RSW, OFF_RSW, 0x1000);
    Region(&Maps[5], &Bo, VA_FB, OFF_FB, 0x4000);
    Region(&Maps[6], &Bo, VA_HEAP, OFF_HEAP, HEAP_SIZE);

    memset(&Gp, 0, sizeof(Gp));
    for (I = 0; I < M450PACK_GP_REG_COUNT; I++)
        Gp.Regs[I] = SelfTestGpFrame[I];
    Gp.RunVs = 0;
    Gp.RunPlbu = 1;
    Status = m450kmt_submit_gp(Dev, &Gp, Maps, 7, NULL);
    printf("submit_gp: 0x%08x\n", (unsigned)Status);
    if (!M450KMT_OK(Status))
        return 4;

    memset(&Pp, 0, sizeof(Pp));
    Pp.PpCount = 1;
    for (I = 0; I < M450PACK_PP_FRAME_REGS; I++)
        Pp.Frame[I] = SelfTestPpFrame[I];
    for (I = 0; I < M450PACK_PP_WB_REGS; I++)
        Pp.Wb[0][I] = SelfTestPpWb0[I];
    Pp.PlbuArray[0] = VA_PP_STREAM;
    Status = m450kmt_submit_pp(Dev, &Pp, Maps, 7, NULL);
    printf("submit_pp: 0x%08x\n", (unsigned)Status);
    if (!M450KMT_OK(Status))
        return 5;

    Status = m450kmt_wait_idle(Dev);
    printf("wait_idle: 0x%08x\n", (unsigned)Status);
    if (!M450KMT_OK(Status))
        return 6;

    P = (uint32_t *)(Cpu + OFF_FB);
    First = P[0];
    for (I = 0; I < SELFTEST_W * SELFTEST_H; I++)
    {
        if (P[I] == First)
            Match++;
        if (P[I] == 0xDEADBEEFu)
            Pristine++;
    }
    printf("fb[0] %08x fb[63] %08x fb[4095] %08x; %u of %u pixels equal fb[0], %u untouched\n", P[0], P[63], P[4095],
           Match, SELFTEST_W * SELFTEST_H, Pristine);
    printf("RESULT: %s\n", (Match == SELFTEST_W * SELFTEST_H && First == 0xFF3399CCu) ? "PASS" : "FAIL");

    (void)m450kmt_bo_unmap(Dev, &Bo);
    (void)m450kmt_bo_destroy(Dev, &Bo);
    m450kmt_close(Dev);
    return 0;
}
