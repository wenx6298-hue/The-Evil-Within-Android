#pragma once

#include <stddef.h>
#include <stdint.h>

// Win64 data read directly by EvilWithin.exe. All addresses are guest VAs.
typedef struct {
    uint32_t Width, Height, Frames, FrameNum, LastFrameNum;
    uint32_t FrameRate, FrameRateDiv, ReadError, OpenFlags, BinkType;
    uint32_t Size, FrameSize, SndSize, FrameChangePercent, NumTracks;
    uint8_t reserved_03c[0xe0-0x3c];
    uint64_t ActiveFrameBuffers;
    uint8_t reserved_0e8[0x608-0xe8];
    uint64_t InternalFrameBuffers;
} BinkGuest;

typedef struct {
    uint32_t Allocate, pad0;
    uint64_t Buffer;
    uint32_t BufferPitch, pad1;
} BinkPlaneGuest;

typedef struct {
    BinkPlaneGuest Y, cR, cB, A;
} BinkFrameSetGuest;

typedef struct {
    uint32_t TotalFrames, YABufferWidth, YABufferHeight;
    uint32_t cRcBBufferWidth, cRcBBufferHeight, FrameNum;
    BinkFrameSetGuest Frames[2];
} BinkFrameBuffersGuest;

typedef struct {
    uint32_t FrameNum, FrameRate, FrameRateDiv, Frames, FramesTime;
    uint32_t FramesVideoDecompTime, FramesAudioDecompTime, FramesReadTime;
    uint32_t FramesIdleTime, FramesThreadReadTime, FramesThreadVideoDecompTime;
    uint32_t ReadBufferSize, ReadBufferUsed, ReadBufferPending;
} BinkRealtimeGuest;

#define BINK_OFFSET(type, field, offset) \
    _Static_assert(offsetof(type, field) == (offset), #type "." #field)
_Static_assert(sizeof(BinkGuest) == 0x610, "HBINK");
BINK_OFFSET(BinkGuest, Width, 0x00);
BINK_OFFSET(BinkGuest, Height, 0x04);
BINK_OFFSET(BinkGuest, Frames, 0x08);
BINK_OFFSET(BinkGuest, FrameNum, 0x0c);
BINK_OFFSET(BinkGuest, LastFrameNum, 0x10);
BINK_OFFSET(BinkGuest, FrameRate, 0x14);
BINK_OFFSET(BinkGuest, FrameRateDiv, 0x18);
BINK_OFFSET(BinkGuest, ReadError, 0x1c);
BINK_OFFSET(BinkGuest, OpenFlags, 0x20);
BINK_OFFSET(BinkGuest, BinkType, 0x24);
BINK_OFFSET(BinkGuest, Size, 0x28);
BINK_OFFSET(BinkGuest, FrameSize, 0x2c);
BINK_OFFSET(BinkGuest, SndSize, 0x30);
BINK_OFFSET(BinkGuest, FrameChangePercent, 0x34);
BINK_OFFSET(BinkGuest, NumTracks, 0x38);
BINK_OFFSET(BinkGuest, ActiveFrameBuffers, 0xe0);
BINK_OFFSET(BinkGuest, InternalFrameBuffers, 0x608);
_Static_assert(sizeof(BinkPlaneGuest) == 0x18, "BINKPLANE");
BINK_OFFSET(BinkPlaneGuest, Buffer, 0x08);
BINK_OFFSET(BinkPlaneGuest, BufferPitch, 0x10);
_Static_assert(sizeof(BinkFrameSetGuest) == 0x60, "BINKFRAMESET");
BINK_OFFSET(BinkFrameSetGuest, cR, 0x18);
BINK_OFFSET(BinkFrameSetGuest, cB, 0x30);
BINK_OFFSET(BinkFrameSetGuest, A, 0x48);
_Static_assert(sizeof(BinkFrameBuffersGuest) == 0xd8, "BINKFRAMEBUFFERS");
BINK_OFFSET(BinkFrameBuffersGuest, FrameNum, 0x14);
BINK_OFFSET(BinkFrameBuffersGuest, Frames, 0x18);
_Static_assert(sizeof(BinkRealtimeGuest) == 0x38, "BINKREALTIME");
BINK_OFFSET(BinkRealtimeGuest, ReadBufferSize, 0x2c);
BINK_OFFSET(BinkRealtimeGuest, ReadBufferUsed, 0x30);
#undef BINK_OFFSET
