/*
 * ps3recomp - cellSail HLE
 *
 * The high-level movie player. PAMF movies (H.264 or MPEG-2 with ATRAC3plus)
 * are played by sail_media; MP4 and AVI are not, such a stream ends at once.
 *
 * All pointers are guest addresses. Objects the title provides (player,
 * adapters, futures) are opaque to it and are kept on our side by address.
 */

#ifndef PS3RECOMP_CELL_SAIL_H
#define PS3RECOMP_CELL_SAIL_H

#include "ps3emu/ps3types.h"
#include "ps3emu/error_codes.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CELL_SAIL_ERROR_INVALID_ARG           0x80610701
#define CELL_SAIL_ERROR_INVALID_STATE         0x80610702
#define CELL_SAIL_ERROR_UNSUPPORTED_STREAM    0x80610703
#define CELL_SAIL_ERROR_INDEX_OUT_OF_RANGE    0x80610704
#define CELL_SAIL_ERROR_EMPTY                 0x80610705
#define CELL_SAIL_ERROR_FULLED                0x80610706
#define CELL_SAIL_ERROR_USING                 0x80610707
#define CELL_SAIL_ERROR_NOT_AVAILABLE         0x80610708
#define CELL_SAIL_ERROR_CANCEL                0x80610709
#define CELL_SAIL_ERROR_MEMORY                0x806107F0
#define CELL_SAIL_ERROR_INVALID_FD            0x806107F1
#define CELL_SAIL_ERROR_FATAL                 0x806107FF

#define CELL_SAIL_PLAYER_MAX    4

/* States as the title sees them in event 3 (CELL_SAIL_EVENT_PLAYER_STATE_CHANGED). */
#define CELL_SAIL_PLAYER_STATE_INITIALIZED        0
#define CELL_SAIL_PLAYER_STATE_BOOT_TRANSITION    1
#define CELL_SAIL_PLAYER_STATE_CLOSED             2
#define CELL_SAIL_PLAYER_STATE_OPEN_TRANSITION    3
#define CELL_SAIL_PLAYER_STATE_OPENED             4
#define CELL_SAIL_PLAYER_STATE_START_TRANSITION   5
#define CELL_SAIL_PLAYER_STATE_RUNNING            6
#define CELL_SAIL_PLAYER_STATE_STOP_TRANSITION    7
#define CELL_SAIL_PLAYER_STATE_CLOSE_TRANSITION   8

#define CELL_SAIL_STREAM_PAMF   0
#define CELL_SAIL_STREAM_MP4    1
#define CELL_SAIL_STREAM_AVI    2

/* Guest storage: the two callback descriptors followed by the argument. */
typedef struct CellSailMemAllocatorFuncs {
    u32 pAlloc;
    u32 pFree;
} CellSailMemAllocatorFuncs;

typedef struct CellSailMemAllocator {
    CellSailMemAllocatorFuncs callbacks;
    u32 pArg;
} CellSailMemAllocator;

/* Named pFuncs (not "callbacks") so the import-bridge generator's naming
 * heuristic (gen_imports.py param_marshal) treats this as a real guest
 * struct pointer needing host-pointer translation, not a raw callback value. */
s32 cellSailMemAllocatorInitialize(CellSailMemAllocator* allocator,
                                   CellSailMemAllocatorFuncs* pFuncs, void* pArg);

s32 cellSailFutureInitialize(u32 pSelf);
s32 cellSailFutureFinalize(u32 pSelf);
s32 cellSailFutureSet(u32 pSelf, s32 result);
s32 cellSailFutureGet(u32 pSelf, u64 timeout, u32 pResult);

s32 cellSailPlayerInitialize2(u32 pSelf, u32 pAllocator, u32 pCallback,
                              u32 pUserParam, u32 pAttribute, u32 pResource);
s32 cellSailPlayerFinalize(u32 pSelf);
s32 cellSailPlayerDestroy(u32 pSelf);
s32 cellSailPlayerSetParameter(u32 pSelf, s32 type, u64 param0, u64 param1);
s32 cellSailPlayerReplaceEventHandler(u32 pSelf, u32 pCallback, u32 pArg, u32 ppOldCallback, u32 ppOldArg);
s32 cellSailPlayerSetSoundAdapter(u32 pSelf, u32 index, u32 pAdapter);
s32 cellSailPlayerSetGraphicsAdapter(u32 pSelf, u32 index, u32 pAdapter);

s32 cellSailPlayerBoot(u32 pSelf, u64 userParam);
s32 cellSailPlayerOpenStream(u32 pSelf, u64 userParam);
s32 cellSailPlayerCloseStream(u32 pSelf, u64 userParam);
s32 cellSailPlayerStart(u32 pSelf, u32 pCommand, u64 userParam);
s32 cellSailPlayerStop(u32 pSelf, u64 userParam);
s32 cellSailPlayerNext(u32 pSelf, u32 pCommand, u64 userParam);
s32 cellSailPlayerCancel(u32 pSelf);
s32 cellSailPlayerSetPaused(u32 pSelf, u32 paused);
s32 cellSailPlayerIsPaused(u32 pSelf);
s32 cellSailPlayerSetRepeatMode(u32 pSelf, s32 repeatMode, u32 pCommand);
s32 cellSailPlayerGetRepeatMode(u32 pSelf, u32 pCommand);

s32 cellSailPlayerCreateDescriptor(u32 pSelf, s32 streamType, u32 pMediaInfo, u32 pUri, u32 ppDesc);
s32 cellSailPlayerDestroyDescriptor(u32 pSelf, u32 pDesc);
s32 cellSailPlayerAddDescriptor(u32 pSelf, u32 pDesc);
s32 cellSailPlayerRemoveDescriptor(u32 pSelf, u32 ppDesc);   /* takes off the last one */
s32 cellSailPlayerGetDescriptorCount(u32 pSelf);
u32 cellSailPlayerGetCurrentDescriptor(u32 pSelf);

s32 cellSailDescriptorCreateDatabase(u32 pDesc, u32 pDatabase, u32 size, u64 arg);
s32 cellSailDescriptorDestroyDatabase(u32 pDesc, u32 pDatabase);
s32 cellSailDescriptorGetStreamType(u32 pDesc);
u32 cellSailDescriptorGetUri(u32 pDesc);
s32 cellSailDescriptorSetAutoSelection(u32 pDesc, u32 enable);
s32 cellSailDescriptorGetCapabilities(u32 pDesc, u32 p0, u32 p1, u32 p2, u32 p3);

s32 cellSailSoundAdapterInitialize(u32 pSelf, u32 pCallbacks, u32 pArg);
s32 cellSailSoundAdapterFinalize(u32 pSelf);
s32 cellSailSoundAdapterSetPreferredFormat(u32 pSelf, u32 pFormat);
s32 cellSailSoundAdapterGetFormat(u32 pSelf, u32 pFormat);
s32 cellSailSoundAdapterGetFrame(u32 pSelf, u32 samples, u32 pInfo);
s32 cellSailSoundAdapterUpdateAvSync(u32 pSelf, u32 tag, u64 time);
s32 cellSailSoundAdapterPtsToTimePosition(u32 pSelf, u64 pts, u32 pTime);

s32 cellSailGraphicsAdapterInitialize(u32 pSelf, u32 pCallbacks, u32 pArg);
s32 cellSailGraphicsAdapterFinalize(u32 pSelf);
s32 cellSailGraphicsAdapterSetPreferredFormat(u32 pSelf, u32 pFormat);
s32 cellSailGraphicsAdapterGetFormat(u32 pSelf, u32 pFormat);
s32 cellSailGraphicsAdapterGetFrame(u32 pSelf, u32 pInfo);
s32 cellSailGraphicsAdapterUpdateAvSync(u32 pSelf, u32 tag, u64 time);

/* Not supported: these fail. */
s32 cellSailMp4MovieGetMovieInfo(u32 pSelf, u32 pInfo);
s32 cellSailMp4MovieGetTrackByTypeAndIndex(u32 pSelf, u32 type, u32 index, u32 pTrack);
s32 cellSailMp4TrackGetTrackInfo(u32 pSelf, u32 pInfo);
s32 cellSailAviMovieGetMovieInfo(u32 pSelf, u32 pInfo);
s32 cellSailAviMovieGetHeader(u32 pSelf, u32 pHeader);

#ifdef __cplusplus
}
#endif

#endif /* PS3RECOMP_CELL_SAIL_H */
