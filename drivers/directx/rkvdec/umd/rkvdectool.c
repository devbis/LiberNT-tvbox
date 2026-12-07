/*
 * PROJECT:     LiberNT RK3328 RKVDEC video decoder
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Smoke test for \\.\RkVdec: info, buffer allocation and mapping, and rejection of a bad decode.
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include <windows.h>
#include <winioctl.h>
#include <stdio.h>
#include <string.h>
#include "../rkvdec_abi.h"

static int
Ioctl(HANDLE Dev, DWORD Code, void *In, DWORD InLen, void *Out, DWORD OutLen, DWORD *Ret)
{
    DWORD Got = 0;
    BOOL Ok = DeviceIoControl(Dev, Code, In, InLen, Out, OutLen, &Got, NULL);

    if (Ret)
        *Ret = Got;
    return Ok ? 0 : (int)GetLastError();
}

int
main(void)
{
    HANDLE Dev = CreateFileA(RKVDEC_USER_PATH, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    RKVDEC_INFO Info;
    RKVDEC_ALLOC_IN AIn;
    RKVDEC_ALLOC_OUT AOut, COut;
    RKVDEC_FREE_IN FIn;
    RKVDEC_DECODE_IN Dec;
    RKVDEC_DECODE_OUT DOut;
    volatile unsigned char *P;
    int Err;

    setvbuf(stdout, NULL, _IONBF, 0);
    if (Dev == INVALID_HANDLE_VALUE)
    {
        printf("cannot open %s: %lu\n", RKVDEC_USER_PATH, GetLastError());
        return 1;
    }
    Err = Ioctl(Dev, IOCTL_RKVDEC_GET_INFO, NULL, 0, &Info, sizeof(Info), NULL);
    printf("info: err %d id %08lx interrupt %08lx decodes %lu errors %lu\n", Err, Info.HwId, Info.Interrupt,
           Info.DecodeCount, Info.ErrorCount);

    AIn.Size = 1 << 20;
    AIn.Flags = 0;
    Err = Ioctl(Dev, IOCTL_RKVDEC_ALLOC, &AIn, sizeof(AIn), &AOut, sizeof(AOut), NULL);
    printf("alloc uncached 1 MiB: err %d id %lu size %lu phys %I64x user %I64x\n", Err, AOut.Id, AOut.Size,
           AOut.PhysicalAddress, AOut.UserAddress);
    if (Err == 0)
    {
        P = (volatile unsigned char *)(ULONG_PTR)AOut.UserAddress;
        P[0] = 0x5A;
        P[AOut.Size - 1] = 0xA5;
        printf("  write/read: %02x %02x (phys below 4G: %s)\n", P[0], P[AOut.Size - 1],
               AOut.PhysicalAddress < 0x100000000ULL ? "yes" : "NO");
    }
    AIn.Flags = RKVDEC_ALLOC_CACHED;
    Err = Ioctl(Dev, IOCTL_RKVDEC_ALLOC, &AIn, sizeof(AIn), &COut, sizeof(COut), NULL);
    printf("alloc cached 1 MiB: err %d id %lu phys %I64x user %I64x\n", Err, COut.Id, COut.PhysicalAddress,
           COut.UserAddress);
    if (Err == 0)
    {
        RKVDEC_SYNC_IN Sync = { COut.Id, 0, 0, RKVDEC_SYNC_TO_DEVICE };

        memset((void *)(ULONG_PTR)COut.UserAddress, 0x33, 4096);
        printf("  sync to device: err %d\n", Ioctl(Dev, IOCTL_RKVDEC_SYNC, &Sync, sizeof(Sync), NULL, 0, NULL));
    }

    /* A decode with all-zero registers and a bogus address must be rejected before it touches the hardware. */
    memset(&Dec, 0, sizeof(Dec));
    Dec.NumRegs = RKVDEC_REG_DWORDS;
    Dec.Regs[RKVDEC_R_SYSCTRL / 4] = (unsigned long)RKVDEC_MODE_H264 << 20;
    Dec.Regs[RKVDEC_R_DECOUT_BASE / 4] = 0x1000;
    Err = Ioctl(Dev, IOCTL_RKVDEC_DECODE, &Dec, sizeof(Dec), &DOut, sizeof(DOut), NULL);
    printf("bad decode: err %d (expect 487 ERROR_INVALID_ADDRESS)\n", Err);

    FIn.Id = AOut.Id;
    printf("free: err %d\n", Ioctl(Dev, IOCTL_RKVDEC_FREE, &FIn, sizeof(FIn), NULL, 0, NULL));
    Err = Ioctl(Dev, IOCTL_RKVDEC_GET_INFO, NULL, 0, &Info, sizeof(Info), NULL);
    printf("info: err %d id %08lx decodes %lu errors %lu\n", Err, Info.HwId, Info.DecodeCount, Info.ErrorCount);
    CloseHandle(Dev);
    return 0;
}
