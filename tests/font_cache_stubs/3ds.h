#pragma once
#include <cstdint>
using u16=std::uint16_t;
inline std::uint64_t osGetTime(){return 100;}
using u32=std::uint32_t;
enum CFG_Region {CFG_REGION_JPN,CFG_REGION_USA,CFG_REGION_CHN,CFG_REGION_KOR,CFG_REGION_TWN};
