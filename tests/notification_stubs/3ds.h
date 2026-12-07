#pragma once
#include <cstddef>
#include <cstdint>
using u8=std::uint8_t;
using u32=std::uint32_t;
using Result=std::int32_t;
constexpr std::uint64_t SYSCLOCK_ARM11=268123480;
#define R_SUCCEEDED(result) ((result)>=0)
constexpr int NDSP_WBUF_FREE=0, NDSP_WBUF_QUEUED=1, NDSP_WBUF_DONE=3;
constexpr int NDSP_INTERP_LINEAR=1, NDSP_FORMAT_MONO_PCM16=2;
struct ndspWaveBuf { std::int16_t* data_pcm16=nullptr;u32 nsamples=0;int status=NDSP_WBUF_FREE; };
struct InfoLedPattern {u8 delay=0,smoothing=0,loopDelay=0,blinkSpeed=0;u8 redPattern[32]{},greenPattern[32]{},bluePattern[32]{};};
std::int64_t svcGetSystemTick();
bool aptIsSleepAllowed();
void aptSetSleepAllowed(bool);
Result mcuHwcInit();
void mcuHwcExit();
Result ptmuInit();
void ptmuExit();
Result PTMU_GetShellState(u8*);
Result MCUHWC_SetInfoLedPattern(const InfoLedPattern*);
void* linearAlloc(std::size_t);
void linearFree(void*);
void DSP_FlushDataCache(const void*,u32);
void ndspChnReset(int);
void ndspChnSetInterp(int,int);
void ndspChnSetRate(int,float);
void ndspChnSetFormat(int,int);
void ndspChnSetMix(int,const float*);
void ndspChnWaveBufClear(int);
void ndspChnWaveBufAdd(int,ndspWaveBuf*);
void ndspChnSetPaused(int,bool);
