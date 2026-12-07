#pragma once
#include <cstddef>
#include <cstdint>
using Result = std::int32_t;
using u32 = std::uint32_t;
#define R_FAILED(result) ((result) < 0)
constexpr int MICU_ENCODING_PCM16_SIGNED = 0, MICU_SAMPLE_RATE_16360 = 0;
constexpr int NDSP_WBUF_FREE = 0, NDSP_WBUF_DONE = 3;
constexpr int NDSP_INTERP_LINEAR = 1, NDSP_FORMAT_MONO_PCM16 = 2;
struct ndspWaveBuf {
    std::int16_t* data_pcm16 = nullptr;
    u32 nsamples = 0;
    int status = NDSP_WBUF_FREE;
};
void* linearAlloc(std::size_t);
void linearFree(void*);
Result micInit(void*, u32);
void micExit();
u32 micGetSampleDataSize();
u32 micGetLastSampleOffset();
Result MICU_SetPower(bool);
Result MICU_SetGain(int);
Result MICU_SetClamp(bool);
Result MICU_StartSampling(int, int, u32, u32, bool);
void MICU_StopSampling();
Result ndspInit();
void ndspExit();
void ndspChnReset(int);
void ndspChnSetInterp(int, int);
void ndspChnSetRate(int, float);
void ndspChnSetFormat(int, int);
void ndspChnSetMix(int, const float*);
void ndspChnWaveBufClear(int);
void ndspChnWaveBufAdd(int, ndspWaveBuf*);
void DSP_FlushDataCache(const void*, u32);
