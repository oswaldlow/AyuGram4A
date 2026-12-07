// Sporegram host preview — a stand-in for libnx's <switch.h>.
//
// Only what switch/ui/*.cpp actually touches. Put this directory first on the
// include path and every `#include <switch.h>` in the interface resolves here,
// so the real sources compile unmodified on a Linux host. Button bits are the
// real libnx values (services/hid.h): the shell's input code is exercised with
// exactly the masks the console produces.
//
// Functions are declared here and defined in switch_stubs.cpp — no-ops that
// report failure where a service would be unavailable, so the UI takes the
// same "service did not answer" paths it takes on a console without them.

#pragma once

#include <cstddef>
#include <cstdint>

typedef std::uint8_t u8;
typedef std::uint16_t u16;
typedef std::uint32_t u32;
typedef std::uint64_t u64;
typedef std::int8_t s8;
typedef std::int16_t s16;
typedef std::int32_t s32;
typedef std::int64_t s64;
typedef u32 Result;

#ifndef BIT
#define BIT(n) (1U << (n))
#endif
#ifndef BITL
#define BITL(n) (1UL << (n))
#endif

#define R_SUCCEEDED(res) ((res) == 0)
#define R_FAILED(res) ((res) != 0)
#define SPOREGRAM_HOST_UNAVAILABLE 0xFFFFu

// ── hid ─────────────────────────────────────────────────────────────────────
typedef enum : u64 {
    HidNpadButton_A             = BITL(0),
    HidNpadButton_B             = BITL(1),
    HidNpadButton_X             = BITL(2),
    HidNpadButton_Y             = BITL(3),
    HidNpadButton_StickL        = BITL(4),
    HidNpadButton_StickR        = BITL(5),
    HidNpadButton_L             = BITL(6),
    HidNpadButton_R             = BITL(7),
    HidNpadButton_ZL            = BITL(8),
    HidNpadButton_ZR            = BITL(9),
    HidNpadButton_Plus          = BITL(10),
    HidNpadButton_Minus         = BITL(11),
    HidNpadButton_Left          = BITL(12),
    HidNpadButton_Up            = BITL(13),
    HidNpadButton_Right         = BITL(14),
    HidNpadButton_Down          = BITL(15),
    HidNpadButton_StickLLeft    = BITL(16),
    HidNpadButton_StickLUp      = BITL(17),
    HidNpadButton_StickLRight   = BITL(18),
    HidNpadButton_StickLDown    = BITL(19),
    HidNpadButton_StickRLeft    = BITL(20),
    HidNpadButton_StickRUp      = BITL(21),
    HidNpadButton_StickRRight   = BITL(22),
    HidNpadButton_StickRDown    = BITL(23),
    HidNpadButton_LeftSL        = BITL(24),
    HidNpadButton_LeftSR        = BITL(25),
    HidNpadButton_RightSL       = BITL(26),
    HidNpadButton_RightSR       = BITL(27),
    HidNpadButton_Palma         = BITL(28),
    HidNpadButton_Verification  = BITL(29),
    HidNpadButton_HandheldLeftB = BITL(30),
    HidNpadButton_LagonCLeft    = BITL(31),
    HidNpadButton_LagonCUp      = BITL(32),
    HidNpadButton_LagonCRight   = BITL(33),
    HidNpadButton_LagonCDown    = BITL(34),

    HidNpadButton_AnyLeft  = HidNpadButton_Left | HidNpadButton_StickLLeft | HidNpadButton_StickRLeft,
    HidNpadButton_AnyUp    = HidNpadButton_Up | HidNpadButton_StickLUp | HidNpadButton_StickRUp,
    HidNpadButton_AnyRight = HidNpadButton_Right | HidNpadButton_StickLRight | HidNpadButton_StickRRight,
    HidNpadButton_AnyDown  = HidNpadButton_Down | HidNpadButton_StickLDown | HidNpadButton_StickRDown,
    HidNpadButton_AnySL    = HidNpadButton_LeftSL | HidNpadButton_RightSL,
    HidNpadButton_AnySR    = HidNpadButton_LeftSR | HidNpadButton_RightSR,
} HidNpadButton;

// ── arm counter ─────────────────────────────────────────────────────────────
// 19.2 MHz like the console, derived from the host's monotonic clock.
u64 armGetSystemTick(void);
static inline u64 armGetSystemTickFreq(void) { return 19200000ULL; }
static inline u64 armTicksToNs(u64 tick) { return (tick * 625) / 12; }
static inline u64 armNsToTicks(u64 ns) { return (ns * 12) / 625; }

// ── pl (shared font) ────────────────────────────────────────────────────────
typedef enum {
    PlServiceType_User = 0,
    PlServiceType_System = 1,
} PlServiceType;

typedef enum {
    PlSharedFontType_Standard = 0,
    PlSharedFontType_ChineseSimplified = 1,
    PlSharedFontType_ExtChineseSimplified = 2,
    PlSharedFontType_ChineseTraditional = 3,
    PlSharedFontType_KO = 4,
    PlSharedFontType_NintendoExt = 5,
    PlSharedFontType_Total,
} PlSharedFontType;

typedef struct {
    u32 type;
    u32 offset;
    u32 size;
    void* address;
} PlFontData;

Result plInitialize(PlServiceType service_type);
void plExit(void);
Result plGetSharedFontByType(PlFontData* font, PlSharedFontType type);

// ── psm ─────────────────────────────────────────────────────────────────────
Result psmInitialize(void);
void psmExit(void);
Result psmGetBatteryChargePercentage(u32* out);

// ── swkbd ───────────────────────────────────────────────────────────────────
typedef enum {
    SwkbdType_Normal = 0,
    SwkbdType_NumPad = 1,
    SwkbdType_QWERTY = 2,
    SwkbdType_Unknown3 = 3,
    SwkbdType_Latin = 4,
    SwkbdType_ZhHans = 5,
    SwkbdType_ZhHant = 6,
    SwkbdType_Korean = 7,
    SwkbdType_All = 8,
    SwkbdType_Unknown9 = 9,
} SwkbdType;

typedef struct {
    int type;
    u32 string_len_max;
} SwkbdConfig;

Result swkbdCreate(SwkbdConfig* c, s32 max_dictwords);
void swkbdClose(SwkbdConfig* c);
void swkbdConfigMakePresetDefault(SwkbdConfig* c);
void swkbdConfigMakePresetPassword(SwkbdConfig* c);
void swkbdConfigSetHeaderText(SwkbdConfig* c, const char* str);
void swkbdConfigSetGuideText(SwkbdConfig* c, const char* str);
void swkbdConfigSetInitialText(SwkbdConfig* c, const char* str);
static inline void swkbdConfigSetType(SwkbdConfig* c, SwkbdType type) { c->type = type; }
static inline void swkbdConfigSetStringLenMax(SwkbdConfig* c, u32 n) { c->string_len_max = n; }
Result swkbdShow(SwkbdConfig* c, char* out_string, std::size_t out_string_size);

// ── audin ───────────────────────────────────────────────────────────────────
typedef enum {
    PcmFormat_Invalid = 0,
    PcmFormat_Int8 = 1,
    PcmFormat_Int16 = 2,
    PcmFormat_Int24 = 3,
    PcmFormat_Int32 = 4,
    PcmFormat_Float = 5,
    PcmFormat_Adpcm = 6,
} PcmFormat;

typedef struct AudioInBuffer AudioInBuffer;
struct AudioInBuffer {
    AudioInBuffer* next;
    void* buffer;
    u64 buffer_size;
    u64 data_size;
    u64 data_offset;
};

Result audinInitialize(void);
void audinExit(void);
Result audinStartAudioIn(void);
Result audinStopAudioIn(void);
Result audinAppendAudioInBuffer(AudioInBuffer* buffer);
Result audinGetReleasedAudioInBuffer(AudioInBuffer** buffer, u32* count);
Result audinWaitCaptureFinish(AudioInBuffer** released, u32* count, u64 timeout);
u32 audinGetSampleRate(void);
u32 audinGetChannelCount(void);
PcmFormat audinGetPcmFormat(void);

// ── caps / ns / nacp (album game names) ─────────────────────────────────────
typedef enum {
    CapsAlbumStorage_Nand = 0,
    CapsAlbumStorage_Sd = 1,
} CapsAlbumStorage;

typedef struct {
    u16 year;
    u8 month, day, hour, minute, second, id;
} CapsAlbumFileDateTime;

typedef struct {
    u64 application_id;
    CapsAlbumFileDateTime datetime;
    u8 storage, content, unknown_12, unknown_13;
    u8 pad_x14[0x4];
} CapsAlbumFileId;

typedef struct {
    u64 size;
    CapsAlbumFileId file_id;
} CapsAlbumEntry;

Result capsaInitialize(void);
void capsaExit(void);
Result capsaGetAlbumFileCount(CapsAlbumStorage storage, u64* count);
Result capsaGetAlbumFileList(CapsAlbumStorage storage, u64* out,
                             CapsAlbumEntry* entries, u64 count);

typedef struct {
    char name[0x200];
    char author[0x100];
} NacpLanguageEntry;

typedef struct {
    NacpLanguageEntry lang[16];
    u8 rest[0x4000 - 16 * 0x300];
} NacpStruct;

typedef struct {
    NacpStruct nacp;
    u8 icon[0x20000];
} NsApplicationControlData;

typedef enum {
    NsApplicationControlSource_CacheOnly = 0,
    NsApplicationControlSource_Storage = 1,
    NsApplicationControlSource_StorageOnly = 2,
} NsApplicationControlSource;

Result nsInitialize(void);
void nsExit(void);
Result nsGetApplicationControlData(NsApplicationControlSource source,
                                   u64 application_id,
                                   NsApplicationControlData* buffer,
                                   std::size_t size, u64* actual_size);
Result nacpGetLanguageEntry(NacpStruct* nacp, NacpLanguageEntry** entry);

// ── misc used by entry points / platform code ───────────────────────────────
bool appletMainLoop(void);
Result romfsInit(void);
Result romfsExit(void);
