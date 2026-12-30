/*
 * ps3recomp - cellPamf HLE
 *
 * Reads the header of a PAMF file (PlayStation movie: an MPEG program stream
 * with H.264 or MPEG-2 video and ATRAC3plus, LPCM or AC3 audio). The file
 * layout is in pamf_ps.h.
 */

#ifndef PS3RECOMP_CELL_PAMF_H
#define PS3RECOMP_CELL_PAMF_H

#include "ps3emu/ps3types.h"
#include "ps3emu/error_codes.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CELL_PAMF_ERROR_STREAM_NOT_FOUND     0x80610501
#define CELL_PAMF_ERROR_INVALID_PAMF         0x80610502
#define CELL_PAMF_ERROR_INVALID_ARG          0x80610503
#define CELL_PAMF_ERROR_UNKNOWN_TYPE         0x80610504
#define CELL_PAMF_ERROR_UNSUPPORTED_VERSION  0x80610505
#define CELL_PAMF_ERROR_UNKNOWN_STREAM       0x80610506
#define CELL_PAMF_ERROR_EP_NOT_FOUND         0x80610507
#define CELL_PAMF_ERROR_NOT_AVAILABLE        0x80610508

#define CELL_PAMF_STREAM_TYPE_AVC            0
#define CELL_PAMF_STREAM_TYPE_M2V            1
#define CELL_PAMF_STREAM_TYPE_ATRAC3PLUS     2
#define CELL_PAMF_STREAM_TYPE_PAMF_LPCM      3
#define CELL_PAMF_STREAM_TYPE_AC3            4
#define CELL_PAMF_STREAM_TYPE_USER_DATA      5
#define CELL_PAMF_STREAM_TYPE_VIDEO          20   /* any video, for lookups */
#define CELL_PAMF_STREAM_TYPE_AUDIO          21   /* any audio */

/* Guest storage: 0x80 bytes, opaque to the title. */
typedef struct CellPamfReader { u8 opaque[0x80]; } CellPamfReader;

/* Guest layouts, for reference; big-endian in guest memory. */
typedef struct CellPamfAvcInfo {
    u8  profileIdc, levelIdc, frameMbsOnlyFlag, videoSignalInfoFlag;
    u8  frameRateInfo, aspectRatioIdc;
    u16 sarWidth, sarHeight;
    u16 horizontalSize, verticalSize;
    u16 frameCropLeftOffset, frameCropRightOffset;
    u16 frameCropTopOffset, frameCropBottomOffset;
    u8  videoFormat, videoFullRangeFlag, colourPrimaries;
    u8  transferCharacteristics, matrixCoefficients;
    u8  entropyCodingModeFlag, deblockingFilterFlag, minNumSlicePerPictureIdc;
    u8  nfwIdc, maxMeanBitrate;
} CellPamfAvcInfo;                      /* 0x20 */

typedef struct CellPamfM2vInfo {
    u8  profileAndLevelIndication, progressiveSequence, videoSignalInfoFlag;
    u8  frameRateInfo, aspectRatioIdc, pad;
    u16 sarWidth, sarHeight;
    u16 horizontalSize, verticalSize;
    u16 horizontalSizeValue, verticalSizeValue;
    u8  videoFormat, videoFullRangeFlag, colourPrimaries;
    u8  transferCharacteristics, matrixCoefficients, pad2;
} CellPamfM2vInfo;                      /* 0x18 */

/* The three audio ones are 8 bytes each. */
typedef struct CellPamfAtrac3plusInfo { u32 samplingFrequency; u8 numberOfChannels; } CellPamfAtrac3plusInfo;
typedef struct CellPamfAc3Info        { u32 samplingFrequency; u8 numberOfChannels; } CellPamfAc3Info;
typedef struct CellPamfLpcmInfo {
    u32 samplingFrequency;
    u8  numberOfChannels;
    u16 bitsPerSample;
} CellPamfLpcmInfo;

typedef struct CellPamfEp {             /* 0x18 */
    u32 indexN, nThRefPictureOffset, ptsUpper, ptsLower;
    u64 rpnOffset;
} CellPamfEp;

s32 cellPamfVerify(const void* pamfAddr, u64 fileSize);
s32 cellPamfGetHeaderSize(const void* pamfAddr, u64 fileSize, u64* size);
s32 cellPamfGetHeaderSize2(const void* pamfAddr, u64 fileSize, u32 attribute, u64* size);
s32 cellPamfGetStreamOffsetAndSize(const void* pamfAddr, u64 fileSize, u64* offset, u64* size);

s32 cellPamfReaderInitialize(CellPamfReader* reader, const void* pamfAddr,
                             u64 fileSize, u32 attribute);
s32 cellPamfReaderGetPresentationStartTime(CellPamfReader* reader, u64* startTime);
s32 cellPamfReaderGetPresentationEndTime(CellPamfReader* reader, u64* endTime);
u32 cellPamfReaderGetMuxRateBound(CellPamfReader* reader);

s32 cellPamfReaderGetNumberOfStreams(CellPamfReader* reader);
s32 cellPamfReaderGetNumberOfSpecificStreams(CellPamfReader* reader, u8 streamType);
s32 cellPamfReaderSetStreamWithIndex(CellPamfReader* reader, u8 streamIndex);
s32 cellPamfReaderSetStreamWithTypeAndIndex(CellPamfReader* reader, u8 streamType, u8 index);
s32 cellPamfReaderSetStreamWithTypeAndChannel(CellPamfReader* reader, u8 streamType, u8 channel);
s32 cellPamfReaderGetStreamIndex(CellPamfReader* reader);
s32 cellPamfReaderGetStreamTypeAndChannel(CellPamfReader* reader, u8* type, u8* channel);
s32 cellPamfReaderGetEsFilterId(CellPamfReader* reader, void* esFilterId);
s32 cellPamfReaderGetStreamInfo(CellPamfReader* reader, void* info, u32 infoSize);
s32 cellPamfStreamTypeToEsFilterId(u8 streamType, u8 channel, void* esFilterId);

u32 cellPamfReaderGetNumberOfEp(CellPamfReader* reader);
s32 cellPamfReaderGetEpWithIndex(CellPamfReader* reader, u32 epIndex, CellPamfEp* ep);

#ifdef __cplusplus
}
#endif

#endif /* PS3RECOMP_CELL_PAMF_H */
