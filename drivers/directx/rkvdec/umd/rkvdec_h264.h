/*
 * PROJECT:     LiberNT RK3328 RKVDEC video decoder
 * LICENSE:     GPL-2.0-only (derived from the Linux rkvdec H.264 backend and the V4L2 H.264 helpers)
 * PURPOSE:     User-mode H.264 decoder front-end for the RKVDEC block: Annex-B / SPS / PPS / slice header parsing,
 *              POC and DPB management, reference list initialisation and the hardware table/register assembly.
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 *              Based on drivers/media/platform/rockchip/rkvdec/rkvdec-h264*.c and drivers/media/v4l2-core/v4l2-h264.c
 *              Copyright (C) 2019 Collabora, Ltd., Boris Brezillon; Copyright (C) 2016 Rockchip Electronics Co., Ltd.
 *
 * Plain C99. Everything that touches the operating system (device buffers, cache maintenance and the decode ioctl)
 * goes through the rkvdec_os vtable, so the parsing and table code builds and is unit-tested on any host.
 */

#ifndef RKVDEC_H264_H
#define RKVDEC_H264_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RKH_MAX_SPS         32
#define RKH_MAX_PPS         256
#define RKH_NUM_DPB         16      /* V4L2_H264_NUM_DPB_ENTRIES */
#define RKH_REF_LIST_LEN    32
#define RKH_MAX_FRAMES      (RKH_NUM_DPB + 2)
#define RKH_REG_DWORDS      109     /* struct rkvdec_regs of the RK3328 variant, 0x1B4 bytes */
#define RKH_MAX_MMCO        72

/* Result codes. The text of the last error is available through rkh_dec_error(). */
#define RKH_OK              0
#define RKH_ERR_SYNTAX      (-1)    /* malformed stream */
#define RKH_ERR_UNSUPPORTED (-2)    /* valid stream using a feature this decoder or the hardware lacks */
#define RKH_ERR_NOMEM       (-3)
#define RKH_ERR_HW          (-4)    /* decode ioctl failed, timed out or the block reported an error */
#define RKH_ERR_STATE       (-5)    /* missing parameter set, DPB overflow, ... */

/* ------------------------------------------------------------------------------------------------------------- */
/* OS layer                                                                                                      */
/* ------------------------------------------------------------------------------------------------------------- */

typedef struct rkvdec_buf
{
    uint32_t Id;                /* driver handle */
    size_t Size;
    uint32_t Phys;              /* physical address, below 4 GiB */
    uint8_t *Virt;
    int Cached;                 /* set by the OS layer: cacheable mapping, Sync needed */
} rkvdec_buf;

#define RKVDEC_SYNC_TO_DEVICE   1   /* CPU wrote, device will read (clean) */
#define RKVDEC_SYNC_FROM_DEVICE 2   /* device wrote, CPU will read (invalidate) */

typedef struct rkvdec_decode_result
{
    uint32_t IntStatus;
    uint32_t ElapsedUs;
    uint32_t TimedOut;
} rkvdec_decode_result;

typedef struct rkvdec_os
{
    void *Ctx;
    /* Physically contiguous buffer below 4 GiB mapped into this process; zero filled. Returns 0 on success. */
    int (*Alloc)(void *Ctx, size_t Size, int Cached, rkvdec_buf *Buf);
    void (*Free)(void *Ctx, rkvdec_buf *Buf);
    /* Cache maintenance for a cached buffer (no-op for uncached buffers). */
    int (*Sync)(void *Ctx, const rkvdec_buf *Buf, size_t Offset, size_t Length, int Direction);
    /* Submit one register image and wait for completion. Returns 0 only if the block signalled "ready". */
    int (*Decode)(void *Ctx, const uint32_t *Regs, unsigned NumRegs, unsigned TimeoutMs, rkvdec_decode_result *Result);
} rkvdec_os;

/* ------------------------------------------------------------------------------------------------------------- */
/* Bit reader, NAL splitting                                                                                     */
/* ------------------------------------------------------------------------------------------------------------- */

typedef struct rkh_bits
{
    const uint8_t *Buf;         /* RBSP, emulation prevention bytes already removed */
    size_t Size;
    size_t Pos;                 /* in bits */
    int Err;                    /* set when reading past the end */
} rkh_bits;

void rkh_bits_init(rkh_bits *B, const uint8_t *Buf, size_t Size);
uint32_t rkh_u(rkh_bits *B, unsigned N);        /* N <= 32 */
uint32_t rkh_ue(rkh_bits *B);
int32_t rkh_se(rkh_bits *B);
int rkh_more_rbsp_data(const rkh_bits *B);

typedef struct rkh_nal
{
    const uint8_t *Data;        /* first byte of the NAL header */
    size_t Size;                /* bytes including header, without start code and trailing zeros */
    int Type;
    int RefIdc;
} rkh_nal;

/* Finds the next NAL unit of an Annex-B stream at or after *Pos; advances *Pos behind it. Returns 1 or 0 at end. */
int rkh_nal_next(const uint8_t *Buf, size_t Size, size_t *Pos, rkh_nal *Nal);
/* Copies Src to Dst removing emulation prevention bytes (00 00 03). Dst needs Size bytes. Returns the new length. */
size_t rkh_unescape(const uint8_t *Src, size_t Size, uint8_t *Dst);

/* ------------------------------------------------------------------------------------------------------------- */
/* Parameter sets and slice header                                                                               */
/* ------------------------------------------------------------------------------------------------------------- */

typedef struct rkh_sps
{
    int Valid;
    uint8_t ProfileIdc;
    uint8_t ConstraintSetFlags;     /* bit n = constraint_setN_flag */
    uint8_t LevelIdc;
    uint8_t SpsId;
    uint8_t ChromaFormatIdc;
    uint8_t SeparateColourPlane;
    uint8_t BitDepthLumaMinus8;
    uint8_t BitDepthChromaMinus8;
    uint8_t QpprimeYZeroTransformBypass;
    uint8_t ScalingMatrixPresent;
    /* Resolved with the fall-back rules; 4x4 order: Intra Y/Cb/Cr, Inter Y/Cb/Cr; 8x8 order: Intra Y, Inter Y,
     * Intra Cb, Inter Cb, Intra Cr, Inter Cr. Raster order inside each list (inverse scan applied). */
    uint8_t Scaling4x4[6][16];
    uint8_t Scaling8x8[6][64];
    uint8_t Log2MaxFrameNumMinus4;
    uint8_t PicOrderCntType;
    uint8_t Log2MaxPicOrderCntLsbMinus4;
    uint8_t DeltaPicOrderAlwaysZero;
    int32_t OffsetForNonRefPic;
    int32_t OffsetForTopToBottomField;
    uint8_t NumRefFramesInPocCycle;
    int32_t OffsetForRefFrame[255];
    uint8_t MaxNumRefFrames;
    uint8_t GapsInFrameNumAllowed;
    uint16_t PicWidthInMbsMinus1;
    uint16_t PicHeightInMapUnitsMinus1;
    uint8_t FrameMbsOnly;
    uint8_t MbAdaptiveFrameField;
    uint8_t Direct8x8Inference;
    uint8_t FrameCropping;
    uint16_t CropLeft, CropRight, CropTop, CropBottom;      /* in frame_crop units, as coded */
    uint8_t VuiPresent;
    uint8_t BitstreamRestriction;
    uint8_t NumReorderFrames;
    uint8_t MaxDecFrameBuffering;
} rkh_sps;

typedef struct rkh_pps
{
    int Valid;
    uint8_t PpsId;
    uint8_t SpsId;
    uint8_t EntropyCodingMode;
    uint8_t BottomFieldPicOrderInFramePresent;
    uint8_t NumSliceGroupsMinus1;
    uint8_t NumRefIdxL0DefaultActiveMinus1;
    uint8_t NumRefIdxL1DefaultActiveMinus1;
    uint8_t WeightedPred;
    uint8_t WeightedBipredIdc;
    int8_t PicInitQpMinus26;
    int8_t PicInitQsMinus26;
    int8_t ChromaQpIndexOffset;
    uint8_t DeblockingFilterControlPresent;
    uint8_t ConstrainedIntraPred;
    uint8_t RedundantPicCntPresent;
    uint8_t Transform8x8Mode;
    int8_t SecondChromaQpIndexOffset;
    uint8_t ScalingMatrixPresent;   /* pic_scaling_matrix_present_flag */
    /* Raw scaling list state as parsed; resolved against the SPS when a picture is decoded. */
    uint16_t ListPresent;           /* bit i: pic_scaling_list_present_flag[i] */
    uint16_t ListUseDefault;        /* bit i: useDefaultScalingMatrixFlag */
    uint8_t List4x4[6][16];         /* raster order */
    uint8_t List8x8[6][64];
} rkh_pps;

#define RKH_SLICE_P     0
#define RKH_SLICE_B     1
#define RKH_SLICE_I     2
#define RKH_SLICE_SP    3
#define RKH_SLICE_SI    4

typedef struct rkh_mmco
{
    uint8_t Op;
    uint32_t A;                 /* difference_of_pic_nums_minus1 / long_term_pic_num / max_long_term_frame_idx_plus1 */
    uint32_t B;                 /* long_term_frame_idx (op 3) */
} rkh_mmco;

typedef struct rkh_slice_header
{
    uint8_t NalRefIdc;
    uint8_t NalUnitType;
    uint8_t Idr;
    uint32_t FirstMbInSlice;
    uint8_t SliceType;          /* RKH_SLICE_* */
    uint8_t PpsId;
    uint8_t ColourPlaneId;
    uint32_t FrameNum;
    uint8_t FieldPic;
    uint8_t BottomField;
    uint32_t IdrPicId;
    uint32_t PicOrderCntLsb;
    int32_t DeltaPicOrderCntBottom;
    int32_t DeltaPicOrderCnt[2];
    uint32_t RedundantPicCnt;
    uint8_t DirectSpatialMvPred;
    uint8_t NumRefIdxActiveOverride;
    uint8_t NumRefIdxL0ActiveMinus1;
    uint8_t NumRefIdxL1ActiveMinus1;
    uint8_t RefPicListModificationFlag[2];
    uint16_t NumRefPicListMods[2];
    uint8_t HasPredWeightTable;
    uint8_t LumaLog2WeightDenom;
    uint8_t ChromaLog2WeightDenom;
    uint8_t NoOutputOfPriorPics;
    uint8_t LongTermReferenceFlag;
    uint8_t AdaptiveRefPicMarkingMode;
    uint8_t NumMmco;
    rkh_mmco Mmco[RKH_MAX_MMCO];
    uint8_t CabacInitIdc;
    int32_t SliceQpDelta;
    uint8_t SpForSwitch;
    int32_t SliceQsDelta;
    uint8_t DisableDeblockingFilterIdc;
    int8_t SliceAlphaC0OffsetDiv2;
    int8_t SliceBetaOffsetDiv2;
} rkh_slice_header;

int rkh_parse_sps(const uint8_t *Nal, size_t Size, rkh_sps *Sps);
/* Sps array is used for chroma_format_idc (scaling list count); may be NULL. */
int rkh_parse_pps(const uint8_t *Nal, size_t Size, const rkh_sps *SpsArray, rkh_pps *Pps);
int rkh_parse_slice_header(const uint8_t *Nal, size_t Size, const rkh_sps *SpsArray, const rkh_pps *PpsArray,
                           rkh_slice_header *Sh);
/* Scaling lists in effect for a picture: PPS lists resolved against the SPS (fall-back rule B). Returns 1 if any
 * scaling matrix (SPS or PPS) is signalled, 0 for flat. */
int rkh_resolve_scaling(const rkh_sps *Sps, const rkh_pps *Pps, uint8_t Out4x4[6][16], uint8_t Out8x8[6][64]);

/* Picture size helpers. */
unsigned rkh_sps_width_mbs(const rkh_sps *Sps);
unsigned rkh_sps_height_mbs(const rkh_sps *Sps);          /* frame height in macroblocks (frame_mbs_only: map units) */
void rkh_sps_crop_rect(const rkh_sps *Sps, unsigned *X, unsigned *Y, unsigned *W, unsigned *H);

/* ------------------------------------------------------------------------------------------------------------- */
/* V4L2-style control structures consumed by the Linux backend logic (re-declared locally)                       */
/* ------------------------------------------------------------------------------------------------------------- */

#define RKH_DPB_FLAG_VALID      0x01
#define RKH_DPB_FLAG_ACTIVE     0x02
#define RKH_DPB_FLAG_LONG_TERM  0x04
#define RKH_DPB_FLAG_FIELD      0x08

#define RKH_TOP_FIELD_REF       0x1
#define RKH_BOTTOM_FIELD_REF    0x2
#define RKH_FRAME_REF           0x3

typedef struct rkh_dpb_entry
{
    uint16_t FrameNum;          /* long term: long_term_frame_idx */
    uint16_t PicNum;
    uint8_t Fields;
    int32_t TopFieldOrderCnt;
    int32_t BottomFieldOrderCnt;
    uint32_t Flags;
} rkh_dpb_entry;

typedef struct rkh_decode_params
{
    rkh_dpb_entry Dpb[RKH_NUM_DPB];
    uint16_t FrameNum;
    int32_t TopFieldOrderCnt;
    int32_t BottomFieldOrderCnt;
    uint32_t FieldPic;
    uint32_t BottomField;
} rkh_decode_params;

typedef struct rkh_reference
{
    uint8_t Fields;
    uint8_t Index;
} rkh_reference;

typedef struct rkh_reflist_builder
{
    struct
    {
        int32_t TopFieldOrderCnt;
        int32_t BottomFieldOrderCnt;
        int FrameNum;
        unsigned Longterm : 1;
    } Refs[RKH_NUM_DPB];
    int32_t CurPicOrderCount;
    uint8_t CurPicFields;
    rkh_reference UnorderedReflist[RKH_REF_LIST_LEN];
    uint8_t NumValid;
} rkh_reflist_builder;

typedef struct rkh_reflists
{
    rkh_reference P[RKH_REF_LIST_LEN];
    rkh_reference B0[RKH_REF_LIST_LEN];
    rkh_reference B1[RKH_REF_LIST_LEN];
} rkh_reflists;

/* Port of v4l2_h264_init_reflist_builder / v4l2_h264_build_p_ref_list / v4l2_h264_build_b_ref_lists. These produce
 * the *initial* lists; ref_pic_list_modification is applied by the hardware (it parses the slice headers itself). */
void rkh_init_reflist_builder(rkh_reflist_builder *B, const rkh_decode_params *Params, const rkh_sps *Sps);
void rkh_build_p_ref_list(const rkh_reflist_builder *B, rkh_reference *List);
void rkh_build_b_ref_lists(const rkh_reflist_builder *B, rkh_reference *B0, rkh_reference *B1);

/* ------------------------------------------------------------------------------------------------------------- */
/* Hardware tables (Linux struct rkvdec_h264_priv_tbl) and register image                                       */
/* ------------------------------------------------------------------------------------------------------------- */

#define RKH_ERROR_INFO_SIZE     (256 * 144 * 4)
#define RKH_RPS_WORDS           32              /* ALIGN(288 + 3 * 7 * 32, 128) / 32 */

typedef struct rkh_hw_scaling_list
{
    uint8_t List4x4[6][16];
    uint8_t List8x8[6][64];
    uint8_t Padding[128];
} rkh_hw_scaling_list;

typedef struct rkh_priv_tbl
{
    int8_t CabacTable[4][464][2];
    rkh_hw_scaling_list ScalingList;
    uint32_t Rps[RKH_RPS_WORDS];
    uint32_t ParamSet[256][8];
    uint8_t ErrInfo[RKH_ERROR_INFO_SIZE];
} rkh_priv_tbl;

extern const signed char rkvdec_h264_cabac_table[4][464][2];

/* Dword indexes into the register image (byte offset / 4), see rkvdec_abi.h. */
enum
{
    RKH_REG_ID = 0, RKH_REG_INTERRUPT = 1, RKH_REG_SYSCTRL = 2, RKH_REG_PICPAR = 3, RKH_REG_STRM_RLC_BASE = 4,
    RKH_REG_STREAM_LEN = 5, RKH_REG_CABACTBL_BASE = 6, RKH_REG_DECOUT_BASE = 7, RKH_REG_Y_VIRSTRIDE = 8,
    RKH_REG_YUV_VIRSTRIDE = 9, RKH_REG_REF0_14_BASE = 10, RKH_REG_REF0_14_POC = 25, RKH_REG_CUR_POC = 40,
    RKH_REG_RLCWRITE_BASE = 41, RKH_REG_PPS_BASE = 42, RKH_REG_RPS_BASE = 43, RKH_REG_REF15_BASE = 48,
    RKH_REG_REF15_29_POC = 49, RKH_REG_REF30_POC = 72, RKH_REG_REF31_POC = 73, RKH_REG_CUR_POC1 = 74,
    RKH_REG_ERRORINFO_BASE = 75, RKH_REG_COLMV_CUR_BASE = 78, RKH_REG_SCANLIST_ADDR = 95
};

/* Sets a field of Len bits at bit Offset (LSB first) in a little-endian dword array (Linux rkvdec_set_bw_field). */
void rkh_set_bw_field(uint32_t *Buf, unsigned Offset, unsigned Len, uint32_t Value);
uint32_t rkh_get_bw_field(const uint32_t *Buf, unsigned Offset, unsigned Len);

/* Run state shared by the assemble functions (the Linux struct rkvdec_h264_run). */
typedef struct rkh_run
{
    const rkh_decode_params *Params;
    const rkh_sps *Sps;
    const rkh_pps *Pps;
    uint8_t Scaling4x4[6][16];
    uint8_t Scaling8x8[6][64];
    int ScalingPresent;
    uint8_t RefBufValid[RKH_NUM_DPB];   /* ref_buf[i] != NULL */
    uint32_t RefAddr[RKH_NUM_DPB];      /* physical address of the reference picture, if valid */
} rkh_run;

void rkh_assemble_hw_pps(rkh_priv_tbl *Tbl, uint32_t TblPhys, const rkh_run *Run, const rkh_pps *Pps);
void rkh_assemble_hw_scaling_list(const rkh_run *Run, rkh_hw_scaling_list *List);
void rkh_assemble_hw_rps(const rkh_reflist_builder *Builder, const rkh_run *Run, const rkh_reflists *Lists,
                         uint32_t *Rps);

typedef struct rkh_frame_geom
{
    unsigned HorStride;         /* bytes, multiple of 16 */
    unsigned VerStride;         /* lines, multiple of 16 */
    unsigned YVirStride;        /* HorStride * VerStride */
    unsigned YuvVirStride;      /* picture bytes: luma + chroma */
    unsigned FrameBytes;        /* picture + colmv area (128 bytes per macroblock) */
} rkh_frame_geom;

void rkh_frame_geometry(const rkh_sps *Sps, rkh_frame_geom *G);

typedef struct rkh_config
{
    uint32_t StreamPhys;
    uint32_t StreamLen;
    uint32_t TblPhys;
    uint32_t DstPhys;
    rkh_frame_geom Geom;
} rkh_config;

void rkh_config_registers(uint32_t Regs[RKH_REG_DWORDS], const rkh_run *Run, const rkh_config *Cfg);

/* ------------------------------------------------------------------------------------------------------------- */
/* Decoder                                                                                                       */
/* ------------------------------------------------------------------------------------------------------------- */

typedef struct rkh_out_frame
{
    const uint8_t *Data;        /* NV12 picture: HorStride x VerStride luma followed by interleaved CbCr */
    unsigned HorStride;
    unsigned VerStride;
    unsigned CropX, CropY, Width, Height;   /* visible rectangle (luma samples) */
    int Monochrome;             /* 4:0:0: the chroma plane is not written by the hardware; synthesise 128 */
    int32_t Poc;
    unsigned DecodeIndex;       /* decoding order number of the picture */
    unsigned OutputIndex;
    char SliceType;             /* 'I', 'P' or 'B' (type of the first slice) */
    int IsRef;
    uint32_t HwUs;              /* ElapsedUs of the decode ioctl */
} rkh_out_frame;

typedef int (*rkh_output_cb)(void *User, const rkh_out_frame *Frame);

typedef struct rkh_stats
{
    unsigned Pictures;
    unsigned Output;
    uint64_t HwUsTotal;
} rkh_stats;

typedef struct rkh_dec rkh_dec;

/* Cached = 1 uses cacheable mappings plus Sync calls, 0 uses uncached mappings. */
rkh_dec *rkh_dec_create(const rkvdec_os *Os, int Cached);
void rkh_dec_destroy(rkh_dec *Dec);
const char *rkh_dec_error(const rkh_dec *Dec);
const rkh_stats *rkh_dec_stats(const rkh_dec *Dec);
/* Stop after this many decoded pictures (0 = no limit). */
void rkh_dec_set_max_pictures(rkh_dec *Dec, unsigned Max);
/* Optional trace sink for diagnostics (may be NULL). */
void rkh_dec_set_trace(rkh_dec *Dec, void (*Trace)(void *User, const char *Msg), void *User);
/* Optional hook invoked with the final register image of each picture, before it is submitted. */
void rkh_dec_set_reg_hook(rkh_dec *Dec, void (*Hook)(void *User, const uint32_t *Regs, const rkh_priv_tbl *Tbl),
                          void *User);

/* Decodes an Annex-B buffer holding complete NAL units; frames come out through Cb in display order. Call
 * repeatedly for consecutive chunks, then rkh_dec_flush(). Returns RKH_OK or the first error. */
int rkh_dec_decode(rkh_dec *Dec, const uint8_t *Data, size_t Size, rkh_output_cb Cb, void *User);
int rkh_dec_flush(rkh_dec *Dec, rkh_output_cb Cb, void *User);

#ifdef __cplusplus
}
#endif

#endif
