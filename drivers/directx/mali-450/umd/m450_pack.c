/*
 * PROJECT:     LiberNT Mali-450 user-mode support
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Builds and validates M450_SUBMIT command buffers; no OS dependencies
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include <string.h>

#ifdef M450PACK_HOST_TEST
#include "../tests/host/ntddk.h"
#else
#include <windef.h>
#endif
#include "../mali450_abi.h"
#include "m450_pack.h"

_Static_assert(M450PACK_GP_REG_COUNT == M450_GP_FRAME_REG_COUNT, "GP frame size");
_Static_assert(M450PACK_PP_FRAME_REGS == M450_PP_FRAME_REG_COUNT, "PP frame size");
_Static_assert(M450PACK_PP_WB_UNITS == M450_PP_WB_COUNT, "PP WB units");
_Static_assert(M450PACK_PP_WB_REGS == M450_PP_WB_REG_COUNT, "PP WB regs");
_Static_assert(M450PACK_MAX_PP == M450_MAX_PP, "PP limit");
_Static_assert(M450PACK_MAX_MAPPINGS == M450_MAX_MAPPINGS, "mapping limit");
_Static_assert(M450PACK_MAP_READ == M450_MAP_READ && M450PACK_MAP_WRITE == M450_MAP_WRITE, "map flags");

size_t
m450pack_size(uint32_t MapCount)
{
    return offsetof(M450_SUBMIT, Mappings) + (size_t)MapCount * sizeof(M450_SUBMIT_MAPPING);
}

static int
M450PackMaps(M450_SUBMIT *Submit, const M450PACK_MAP *Maps, uint32_t MapCount)
{
    uint32_t Index;
    uint32_t Other;

    for (Index = 0; Index < MapCount; ++Index)
    {
        const M450PACK_MAP *Map = &Maps[Index];

        if ((Map->Flags & ~(uint32_t)M450_MAP_ALL) != 0 || !(Map->Flags & M450_MAP_READ) || Map->Size == 0 ||
            ((Map->GpuVa | Map->Offset | Map->Size) & (M450PACK_PAGE_SIZE - 1)) != 0)
        {
            return M450PACK_ERR_PARAM;
        }
        if (Map->GpuVa >= M450_GPU_VA_LIMIT || Map->Size > M450_GPU_VA_LIMIT - Map->GpuVa ||
            Map->Offset > Map->BoSize || Map->Size > Map->BoSize - Map->Offset)
        {
            return M450PACK_ERR_RANGE;
        }
        for (Other = 0; Other < Index; ++Other)
        {
            if (Map->GpuVa < Maps[Other].GpuVa + Maps[Other].Size && Maps[Other].GpuVa < Map->GpuVa + Map->Size)
                return M450PACK_ERR_OVERLAP;
        }
        Submit->Mappings[Index].AllocationIndex = Map->AllocationIndex;
        Submit->Mappings[Index].Flags = Map->Flags;
        Submit->Mappings[Index].GpuVa = Map->GpuVa;
        Submit->Mappings[Index].Offset = Map->Offset;
        Submit->Mappings[Index].Size = Map->Size;
    }
    return M450PACK_OK;
}

static int
M450PackBegin(void *Buffer, size_t Capacity, const M450PACK_MAP *Maps, uint32_t MapCount, M450_SUBMIT **SubmitOut)
{
    M450_SUBMIT *Submit = Buffer;
    size_t Length;

    if (Buffer == NULL || Maps == NULL || MapCount == 0 || MapCount > M450PACK_MAX_MAPPINGS)
        return M450PACK_ERR_PARAM;
    Length = m450pack_size(MapCount);
    if (Capacity < Length)
        return M450PACK_ERR_SPACE;
    memset(Submit, 0, Length);
    Submit->Magic = M450_SUBMIT_MAGIC;
    Submit->Version = M450_SUBMIT_VERSION;
    Submit->Size = (ULONG)Length;
    Submit->MappingCount = MapCount;
    *SubmitOut = Submit;
    return M450PACK_OK;
}

int
m450pack_gp(void *Buffer, size_t Capacity, const M450PACK_GP_JOB *Job, const M450PACK_MAP *Maps, uint32_t MapCount)
{
    M450_SUBMIT *Submit;
    int Status;

    if (Job == NULL || (!Job->RunVs && !Job->RunPlbu))
        return M450PACK_ERR_PARAM;
    if ((Job->RunVs && Job->Regs[M450PACK_GP_VS_END] <= Job->Regs[M450PACK_GP_VS_START]) ||
        (Job->RunPlbu && Job->Regs[M450PACK_GP_PLBU_END] <= Job->Regs[M450PACK_GP_PLBU_START]))
    {
        return M450PACK_ERR_PARAM;
    }
    Status = M450PackBegin(Buffer, Capacity, Maps, MapCount, &Submit);
    if (Status != M450PACK_OK)
        return Status;
    Submit->Job.Kind = M450_KIND_GP;
    Submit->Job.Flags = (Job->RunVs ? M450_GP_FLAG_VS : 0) | (Job->RunPlbu ? M450_GP_FLAG_PLBU : 0);
    memcpy(Submit->Job.GpFrame, Job->Regs, sizeof(Submit->Job.GpFrame));
    return M450PackMaps(Submit, Maps, MapCount);
}

int
m450pack_pp(void *Buffer, size_t Capacity, uint32_t MaxPp, const M450PACK_PP_JOB *Job, const M450PACK_MAP *Maps, uint32_t MapCount)
{
    M450_SUBMIT *Submit;
    int Status;

    if (Job == NULL || MaxPp == 0 || MaxPp > M450PACK_MAX_PP || Job->PpCount == 0 || Job->PpCount > MaxPp)
        return M450PACK_ERR_PARAM;
    Status = M450PackBegin(Buffer, Capacity, Maps, MapCount, &Submit);
    if (Status != M450PACK_OK)
        return Status;
    Submit->Job.Kind = M450_KIND_PP;
    Submit->Job.PpCount = Job->PpCount;
    memcpy(Submit->Job.PpFrame, Job->Frame, sizeof(Submit->Job.PpFrame));
    memcpy(Submit->Job.PpWb, Job->Wb, sizeof(Submit->Job.PpWb));
    memcpy(Submit->Job.PpPlbuArray, Job->PlbuArray, sizeof(Submit->Job.PpPlbuArray));
    memcpy(Submit->Job.PpStack, Job->Stack, sizeof(Submit->Job.PpStack));
    return M450PackMaps(Submit, Maps, MapCount);
}

int
m450pack_flip(void *Buffer, size_t Capacity, const M450PACK_FLIP_JOB *Job, const M450PACK_MAP *Maps, uint32_t MapCount)
{
    M450_SUBMIT *Submit;
    int Status;

    if (Job == NULL || MapCount != 1)
        return M450PACK_ERR_PARAM;
    if (!Job->Restore && (Job->Pitch == 0 || Job->Width == 0 || Job->Height == 0 || Job->Pitch < Job->Width * 4u ||
                          Maps[0].Size < (uint64_t)Job->Pitch * Job->Height))
    {
        return M450PACK_ERR_PARAM;
    }
    Status = M450PackBegin(Buffer, Capacity, Maps, MapCount, &Submit);
    if (Status != M450PACK_OK)
        return Status;
    Submit->Job.Kind = M450_KIND_FLIP;
    Submit->Job.Flags = (Job->Restore ? M450_FLIP_FLAG_RESTORE : 0) | (Job->Overlay ? M450_FLIP_FLAG_OVERLAY : 0);
    Submit->Job.GpFrame[3] = Job->X;
    Submit->Job.GpFrame[4] = Job->Y;
    Submit->Job.GpFrame[0] = Job->Pitch;
    Submit->Job.GpFrame[1] = Job->Width;
    Submit->Job.GpFrame[2] = Job->Height;
    return M450PackMaps(Submit, Maps, MapCount);
}
