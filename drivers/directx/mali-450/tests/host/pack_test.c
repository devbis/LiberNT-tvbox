/*
 * PROJECT:     LiberNT Mali-450 user-mode support
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Host test for the M450_SUBMIT packer
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include <stdio.h>
#include "../../umd/m450_pack.h"

#include "ntddk.h"
#include "../../mali450_abi.h"

static M450PACK_MAP
Map(uint64_t Va, uint64_t Off, uint64_t Size, uint64_t Bo, uint32_t Flags)
{
    M450PACK_MAP M = { 0, Flags, Va, Off, Size, Bo };
    return M;
}

int
main(void)
{
    static uint8_t Buf[8192];
    M450_SUBMIT *S = (M450_SUBMIT *)Buf;
    M450PACK_GP_JOB Gp;
    M450PACK_PP_JOB Pp;
    M450PACK_MAP Maps[3];

    memset(&Gp, 0, sizeof(Gp));
    memset(&Pp, 0, sizeof(Pp));
    Maps[0] = Map(0x1000, 0, 0x2000, 0x4000, 3);
    Maps[1] = Map(0x10000, 0x1000, 0x1000, 0x4000, 1);

    Gp.RunVs = 1;
    Gp.Regs[M450PACK_GP_VS_START] = 0x1000;
    Gp.Regs[M450PACK_GP_VS_END] = 0x1100;
    assert(m450pack_gp(Buf, sizeof(Buf), &Gp, Maps, 2) == M450PACK_OK);
    assert(S->Magic == M450_SUBMIT_MAGIC && S->Size == m450pack_size(2) && S->MappingCount == 2);
    assert(S->Job.Kind == M450_KIND_GP && S->Job.Flags == M450_GP_FLAG_VS && S->Job.GpFrame[1] == 0x1100);
    assert(S->Mappings[1].Offset == 0x1000 && S->Mappings[0].Flags == 3);

    assert(m450pack_gp(Buf, m450pack_size(2) - 1, &Gp, Maps, 2) == M450PACK_ERR_SPACE);
    assert(m450pack_gp(Buf, sizeof(Buf), &Gp, Maps, 0) == M450PACK_ERR_PARAM);
    assert(m450pack_gp(Buf, sizeof(Buf), &Gp, Maps, 65) == M450PACK_ERR_PARAM);
    Gp.Regs[M450PACK_GP_VS_END] = 0x1000;
    assert(m450pack_gp(Buf, sizeof(Buf), &Gp, Maps, 2) == M450PACK_ERR_PARAM);
    Gp.RunVs = 0;
    assert(m450pack_gp(Buf, sizeof(Buf), &Gp, Maps, 2) == M450PACK_ERR_PARAM);

    Pp.PpCount = 2;
    Pp.Frame[5] = 0xabcd;
    Pp.Wb[1][3] = 0x77;
    Pp.PlbuArray[1] = 0x1234;
    Pp.Stack[1] = 0x5678;
    assert(m450pack_pp(Buf, sizeof(Buf), 2, &Pp, Maps, 2) == M450PACK_OK);
    assert(S->Job.Kind == M450_KIND_PP && S->Job.PpCount == 2 && S->Job.PpFrame[5] == 0xabcd &&
           S->Job.PpWb[1][3] == 0x77 && S->Job.PpPlbuArray[1] == 0x1234 && S->Job.PpStack[1] == 0x5678);
    assert(m450pack_pp(Buf, sizeof(Buf), 1, &Pp, Maps, 2) == M450PACK_ERR_PARAM);

    Maps[2] = Map(0x1800 & ~0xfffull, 0, 0x1000, 0x1000, 1);
    assert(m450pack_pp(Buf, sizeof(Buf), 2, &Pp, Maps, 3) == M450PACK_ERR_OVERLAP);
    Maps[2] = Map(0x20001, 0, 0x1000, 0x1000, 1);
    assert(m450pack_pp(Buf, sizeof(Buf), 2, &Pp, Maps, 3) == M450PACK_ERR_PARAM);
    Maps[2] = Map(0x20000, 0, 0x1000, 0x1000, 2);
    assert(m450pack_pp(Buf, sizeof(Buf), 2, &Pp, Maps, 3) == M450PACK_ERR_PARAM);
    Maps[2] = Map(0x20000, 0x1000, 0x1000, 0x1000, 1);
    assert(m450pack_pp(Buf, sizeof(Buf), 2, &Pp, Maps, 3) == M450PACK_ERR_RANGE);
    Maps[2] = Map(0xFFFFF000ull, 0, 0x1000, 0x1000, 1);
    assert(m450pack_pp(Buf, sizeof(Buf), 2, &Pp, Maps, 3) == M450PACK_ERR_RANGE);

    puts("OK");
    return 0;
}
