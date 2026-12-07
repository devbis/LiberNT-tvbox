/*
 * PROJECT:     LiberNT RK3328 RKVDEC video decoder
 * LICENSE:     GPL-2.0-only (derived from the Linux rkvdec HEVC backend)
 * PURPOSE:     User-mode HEVC (H.265) decoder front-end for the RKVDEC block: Annex-B / SPS / PPS / slice header
 *              parsing, POC, RPS and DPB management, reference lists and the hardware table/register assembly.
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 *              Based on drivers/media/platform/rockchip/rkvdec/rkvdec-hevc.c and rkvdec-hevc-common.c
 *              Copyright (C) 2023 Collabora, Ltd., Sebastian Fricke; Copyright (C) 2019 Collabora, Ltd., Boris
 *              Brezillon; Copyright (C) 2016 Rockchip Electronics Co., Ltd., Jeffy Chen
 *
 * Plain C99. The OS boundary (rkvdec_os), the bit reader, the Annex-B splitter and the bit-field writer are shared with
 * the H.264 front-end (rkvdec_h264.h); the output frame / statistics structures are reused as well.
 *
 * Scope: Main profile, 8-bit, 4:2:0, progressive. The hardware parses the slice headers itself: it is given the
 * complete slice NAL units (with start codes) of a picture plus, per slice, an "rps" record carrying the final
 * reference lists (indexes into the DPB array of the register image), the number of bits of the short/long-term RPS
 * part of the slice header and NumPicTotalCurr, exactly as the Linux V4L2 backend does.
 */

#ifndef RKVDEC_HEVC_H
#define RKVDEC_HEVC_H

#include "rkvdec_h264.h"

#ifdef __cplusplus
extern "C" {
#endif

#define RKHV_MAX_SPS        16
#define RKHV_MAX_PPS        64          /* the hardware indexes its 64 parameter packets by pps id */
#define RKHV_MAX_ST_RPS     65
#define RKHV_MAX_LT_SPS     32
#define RKHV_MAX_REFS       15          /* DPB entries the register image can address */
#define RKHV_MAX_FRAMES     19
#define RKHV_MAX_SLICES     600         /* RKV_RPS_LEN */
#define RKHV_MAX_TILE_COLS  20
#define RKHV_MAX_TILE_ROWS  22

#define RKHV_CABAC_TABLE_SIZE   27456
#define RKHV_SCALING_SIZE       1360
#define RKHV_PS_DWORDS          20      /* 80 byte sps/pps packet */
#define RKHV_RPS_DWORDS         8       /* 32 byte rps packet */
#define RKHV_ERROR_INFO_SIZE    (256 * 144 * 4)
#define RKHV_UNSUPPORTED_LEN    80

/* NAL unit types */
#define RKHV_NAL_TRAIL_N        0
#define RKHV_NAL_RADL_N         6
#define RKHV_NAL_RADL_R         7
#define RKHV_NAL_RASL_N         8
#define RKHV_NAL_RASL_R         9
#define RKHV_NAL_BLA_W_LP       16
#define RKHV_NAL_BLA_N_LP       18
#define RKHV_NAL_IDR_W_RADL     19
#define RKHV_NAL_IDR_N_LP       20
#define RKHV_NAL_CRA            21
#define RKHV_NAL_VPS            32
#define RKHV_NAL_SPS            33
#define RKHV_NAL_PPS            34
#define RKHV_NAL_AUD            35
#define RKHV_NAL_EOS            36
#define RKHV_NAL_EOB            37

#define RKHV_SLICE_B            0
#define RKHV_SLICE_P            1
#define RKHV_SLICE_I            2

/* ------------------------------------------------------------------------------------------------------------- */
/* Parameter sets and slice header                                                                               */
/* ------------------------------------------------------------------------------------------------------------- */

typedef struct rkhv_nal
{
    const uint8_t *Data;        /* first byte of the 2 byte NAL header */
    size_t Size;
    int Type;
    int LayerId;
    int TemporalId;
} rkhv_nal;

/* Next NAL unit of an Annex-B stream (same splitting as rkh_nal_next, HEVC header fields). Returns 1 or 0 at end. */
int rkhv_nal_next(const uint8_t *Buf, size_t Size, size_t *Pos, rkhv_nal *Nal);

typedef struct rkhv_st_rps
{
    uint8_t NumNegative;
    uint8_t NumPositive;
    uint8_t NumDeltaPocs;
    int32_t DeltaPocS0[16];     /* negative values, closest first */
    int32_t DeltaPocS1[16];
    uint8_t UsedS0[16];
    uint8_t UsedS1[16];
} rkhv_st_rps;

/* Scaling lists in the V4L2 layout: every list in raster order (index y * size + x); 16x16 and 32x32 use the 8x8
 * lists plus a DC value. L32 holds matrixId 0 and 3. */
typedef struct rkhv_scaling
{
    uint8_t L4[6][16];
    uint8_t L8[6][64];
    uint8_t L16[6][64];
    uint8_t L32[2][64];
    uint8_t Dc16[6];
    uint8_t Dc32[2];
} rkhv_scaling;

typedef struct rkhv_sps
{
    int Valid;
    uint8_t VpsId;
    uint8_t SpsId;
    uint8_t MaxSubLayersMinus1;
    uint8_t ProfileIdc;
    uint8_t LevelIdc;
    uint8_t ChromaFormatIdc;
    uint8_t SeparateColourPlane;
    uint32_t Width, Height;                 /* pic_{width,height}_in_luma_samples */
    uint32_t CropLeft, CropRight, CropTop, CropBottom;      /* luma samples */
    uint8_t BitDepthLumaMinus8, BitDepthChromaMinus8;
    uint8_t Log2MaxPocLsb;                  /* log2_max_pic_order_cnt_lsb_minus4 + 4 */
    uint8_t MaxDecPicBufferingMinus1;       /* values of the highest sub-layer */
    uint8_t MaxNumReorderPics;
    uint32_t MaxLatencyIncreasePlus1;
    uint8_t Log2MinCbSize;                  /* minus3 + 3 */
    uint8_t Log2DiffMaxMinCbSize;
    uint8_t Log2MinTbSize;                  /* minus2 + 2 */
    uint8_t Log2DiffMaxMinTbSize;
    uint8_t MaxTransformHierarchyDepthInter, MaxTransformHierarchyDepthIntra;
    uint8_t ScalingListEnabled;
    uint8_t ScalingListDataPresent;
    rkhv_scaling Scaling;                   /* valid when ScalingListEnabled (default lists if no data) */
    uint8_t AmpEnabled;
    uint8_t SampleAdaptiveOffset;
    uint8_t PcmEnabled;
    uint8_t PcmBitDepthLumaMinus1, PcmBitDepthChromaMinus1;
    uint8_t Log2MinPcmCbSizeMinus3, Log2DiffMaxMinPcmCbSize;
    uint8_t PcmLoopFilterDisabled;
    uint8_t NumShortTermRefPicSets;
    rkhv_st_rps StRps[RKHV_MAX_ST_RPS];
    uint8_t LongTermRefPicsPresent;
    uint8_t NumLongTermRefPicsSps;
    uint16_t LtRefPicPocLsbSps[RKHV_MAX_LT_SPS];
    uint8_t UsedByCurrPicLtSps[RKHV_MAX_LT_SPS];
    uint8_t TemporalMvpEnabled;
    uint8_t StrongIntraSmoothing;
    uint8_t VuiPresent;
    char Unsupported[RKHV_UNSUPPORTED_LEN]; /* non-empty: valid stream using a tool this decoder rejects */
    /* derived */
    uint32_t CtbLog2, CtbSize, PicWidthInCtbs, PicHeightInCtbs;
} rkhv_sps;

typedef struct rkhv_pps
{
    int Valid;
    uint8_t PpsId;
    uint8_t SpsId;
    uint8_t DependentSliceSegmentsEnabled;
    uint8_t OutputFlagPresent;
    uint8_t NumExtraSliceHeaderBits;
    uint8_t SignDataHidingEnabled;
    uint8_t CabacInitPresent;
    uint8_t NumRefIdxL0DefaultActiveMinus1, NumRefIdxL1DefaultActiveMinus1;
    int8_t InitQpMinus26;
    uint8_t ConstrainedIntraPred;
    uint8_t TransformSkipEnabled;
    uint8_t CuQpDeltaEnabled;
    uint8_t DiffCuQpDeltaDepth;
    int8_t CbQpOffset, CrQpOffset;
    uint8_t SliceChromaQpOffsetsPresent;
    uint8_t WeightedPred, WeightedBipred;
    uint8_t TransquantBypassEnabled;
    uint8_t TilesEnabled;
    uint8_t EntropyCodingSyncEnabled;
    uint8_t NumTileColumnsMinus1, NumTileRowsMinus1;
    uint8_t UniformSpacing;
    uint16_t ColumnWidthMinus1[RKHV_MAX_TILE_COLS];     /* as coded (non-uniform only) */
    uint16_t RowHeightMinus1[RKHV_MAX_TILE_ROWS];
    uint8_t LoopFilterAcrossTilesEnabled;
    uint8_t LoopFilterAcrossSlicesEnabled;
    uint8_t DeblockingFilterControlPresent;
    uint8_t DeblockingFilterOverrideEnabled;
    uint8_t DeblockingFilterDisabled;
    int8_t BetaOffsetDiv2, TcOffsetDiv2;
    uint8_t ScalingListDataPresent;
    rkhv_scaling Scaling;
    uint8_t ListsModificationPresent;
    uint8_t Log2ParallelMergeLevelMinus2;
    uint8_t SliceSegmentHeaderExtensionPresent;
    char Unsupported[RKHV_UNSUPPORTED_LEN];
} rkhv_pps;

typedef struct rkhv_slice_header
{
    uint8_t NalType;
    uint8_t TemporalId;
    uint8_t FirstSliceSegmentInPic;
    uint8_t NoOutputOfPriorPics;
    uint8_t PpsId;
    uint8_t DependentSliceSegment;
    uint32_t SliceSegmentAddress;
    uint8_t SliceType;                      /* RKHV_SLICE_* */
    uint8_t PicOutputFlag;
    uint8_t ColourPlaneId;
    uint32_t PicOrderCntLsb;
    uint8_t ShortTermRefPicSetSpsFlag;
    uint8_t ShortTermRefPicSetIdx;
    rkhv_st_rps StRps;                      /* the set in effect (explicit or taken from the SPS) */
    uint16_t ShortTermRefPicSetSize;        /* bits of the st part after short_term_ref_pic_set_sps_flag (explicit set or idx) */
    uint16_t LongTermRefPicSetSize;         /* bits of the long-term part (num_long_term_sps .. last entry) */
    uint8_t NumLongTerm;                    /* num_long_term_sps + num_long_term_pics */
    int32_t LtPocLsb[32];                   /* PocLsbLt */
    uint8_t LtUsedByCurr[32];
    uint8_t LtDeltaPocMsbPresent[32];
    uint32_t LtDeltaPocMsbCycle[32];        /* DeltaPocMsbCycleLt (accumulated as in 7-52) */
    uint8_t SliceTemporalMvpEnabled;
    uint8_t SaoLuma, SaoChroma;
    uint8_t NumRefIdxActive[2];             /* final values (not minus1) */
    uint8_t RefPicListModificationFlag[2];
    uint8_t ListEntry[2][16];
    uint8_t NumPicTotalCurr;
    uint8_t MvdL1Zero;
    uint8_t CabacInit;
    uint8_t CollocatedFromL0;
    uint8_t CollocatedRefIdx;
    uint8_t LumaLog2WeightDenom;
    int8_t ChromaLog2WeightDenom;
    uint8_t FiveMinusMaxNumMergeCand;
    int8_t SliceQpDelta;
    int8_t CbQpOffset, CrQpOffset;
    uint8_t DeblockingFilterOverride;
    uint8_t DeblockingFilterDisabled;
    int8_t BetaOffsetDiv2, TcOffsetDiv2;
    uint8_t LoopFilterAcrossSlicesEnabled;
    uint32_t NumEntryPoints;
    size_t DataOffset;                      /* byte offset of slice_segment_data in the unescaped NAL unit (2 byte header
                                               included) */
} rkhv_slice_header;

/* Nal points at the NAL header (2 bytes). */
int rkhv_parse_sps(const uint8_t *Nal, size_t Size, rkhv_sps *Sps);
int rkhv_parse_pps(const uint8_t *Nal, size_t Size, rkhv_pps *Pps);
/* Prev is the previous independent slice segment header of the picture (inherited by dependent segments), may be NULL
 * for the first segment. */
int rkhv_parse_slice_header(const uint8_t *Nal, size_t Size, const rkhv_sps *SpsArray, const rkhv_pps *PpsArray,
                            const rkhv_slice_header *Prev, rkhv_slice_header *Sh);

/* Default scaling lists (Table 7-5/7-6) in the raster layout of rkhv_scaling. */
void rkhv_default_scaling(rkhv_scaling *S);
/* Coded-order -> raster index for an NxN (4 or 8) up-right diagonal scan. */
unsigned rkhv_diag_scan_pos(unsigned Size, unsigned I);

/* Tile geometry in CTBs (uniform spacing resolved). Returns the number of columns and rows. */
void rkhv_tile_layout(const rkhv_sps *Sps, const rkhv_pps *Pps, uint16_t ColWidth[RKHV_MAX_TILE_COLS],
                      uint16_t RowHeight[RKHV_MAX_TILE_ROWS]);

/* ------------------------------------------------------------------------------------------------------------- */
/* Hardware tables (Linux struct rkvdec_hevc_priv_tbl) and register image                                        */
/* ------------------------------------------------------------------------------------------------------------- */

typedef struct rkhv_hw_scaling
{
    uint8_t Factor0[1248];
    uint8_t Factor1[96];
    uint8_t Dc[12];
    uint8_t Reserved[4];
} rkhv_hw_scaling;

typedef struct rkhv_priv_tbl
{
    uint8_t CabacTable[RKHV_CABAC_TABLE_SIZE];
    rkhv_hw_scaling ScalingList;
    uint32_t ParamSet[RKHV_MAX_PPS][RKHV_PS_DWORDS];
    uint32_t Rps[RKHV_MAX_SLICES][RKHV_RPS_DWORDS];
    uint8_t Pad[4096 - ((RKHV_CABAC_TABLE_SIZE + RKHV_SCALING_SIZE + RKHV_MAX_PPS * 80 + RKHV_MAX_SLICES * 32) % 4096)];
    uint8_t ErrInfo[RKHV_ERROR_INFO_SIZE];  /* not part of the Linux layout; keeps the error-info address valid */
} rkhv_priv_tbl;

extern const uint8_t rkvdec_hevc_cabac_table[RKHV_CABAC_TABLE_SIZE];

/* One entry of the register image's DPB array (the V4L2 v4l2_hevc_dpb_entry subset the backend uses). */
typedef struct rkhv_dpb_entry
{
    int32_t Poc;
    int LongTerm;
    int HasBuffer;
    uint32_t Phys;              /* picture address when HasBuffer */
} rkhv_dpb_entry;

/* What the backend gets per slice segment (the V4L2 slice params subset). */
typedef struct rkhv_slice_params
{
    uint8_t SliceType;
    uint8_t NumRefIdxL0Active, NumRefIdxL1Active;       /* counts */
    uint8_t RefIdxL0[16], RefIdxL1[16];                 /* indexes into the DPB array */
    int32_t SlicePicOrderCnt;
    uint16_t ShortTermRefPicSetSize, LongTermRefPicSetSize;
} rkhv_slice_params;

typedef struct rkhv_decode_params
{
    int Idr;
    uint8_t NumActiveDpbEntries;
    uint8_t NumPocStCurrBefore, NumPocStCurrAfter, NumPocLtCurr;
    rkhv_dpb_entry Dpb[RKHV_MAX_REFS];
} rkhv_decode_params;

void rkhv_assemble_hw_pps(rkhv_priv_tbl *Tbl, uint32_t TblPhys, const rkhv_sps *Sps, const rkhv_pps *Pps);
void rkhv_assemble_hw_scaling_list(const rkhv_scaling *In, rkhv_hw_scaling *Out);
void rkhv_assemble_hw_rps(rkhv_priv_tbl *Tbl, const rkhv_sps *Sps, const rkhv_decode_params *Dp,
                          const rkhv_slice_params *Slices, unsigned NumSlices);

typedef struct rkhv_frame_geom
{
    unsigned HorStride;         /* bytes: width aligned to 64 */
    unsigned VerStride;         /* lines: height aligned to 64 */
    unsigned YVirStride;
    unsigned YuvVirStride;
    unsigned FrameBytes;        /* picture + colmv area appended after it */
} rkhv_frame_geom;

void rkhv_frame_geometry(const rkhv_sps *Sps, rkhv_frame_geom *G);

typedef struct rkhv_config
{
    uint32_t StreamPhys;
    uint32_t StreamLen;         /* payload bytes; the register gets round_up(len, 16) + 64 */
    uint32_t TblPhys;
    uint32_t DstPhys;
    unsigned NumSlices;
    int32_t CurPoc;
    rkhv_frame_geom Geom;
} rkhv_config;

void rkhv_config_registers(uint32_t Regs[RKH_REG_DWORDS], const rkhv_decode_params *Dp, const rkhv_config *Cfg);

/* ------------------------------------------------------------------------------------------------------------- */
/* Decoder                                                                                                       */
/* ------------------------------------------------------------------------------------------------------------- */

typedef struct rkhv_dec rkhv_dec;

rkhv_dec *rkhv_dec_create(const rkvdec_os *Os, int Cached);
void rkhv_dec_destroy(rkhv_dec *Dec);
const char *rkhv_dec_error(const rkhv_dec *Dec);
const rkh_stats *rkhv_dec_stats(const rkhv_dec *Dec);
void rkhv_dec_set_max_pictures(rkhv_dec *Dec, unsigned Max);
void rkhv_dec_set_trace(rkhv_dec *Dec, void (*Trace)(void *User, const char *Msg), void *User);
/* Hook invoked with the final register image and tables of each picture before it is submitted. */
void rkhv_dec_set_reg_hook(rkhv_dec *Dec, void (*Hook)(void *User, const uint32_t *Regs, const rkhv_priv_tbl *Tbl),
                           void *User);

/* Same usage as the H.264 decoder: complete NAL units in, frames out in display order through Cb. */
int rkhv_dec_decode(rkhv_dec *Dec, const uint8_t *Data, size_t Size, rkh_output_cb Cb, void *User);
int rkhv_dec_flush(rkhv_dec *Dec, rkh_output_cb Cb, void *User);

#ifdef __cplusplus
}
#endif

#endif
