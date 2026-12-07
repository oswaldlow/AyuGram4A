#include <3ds.h>
#include "tg3ds/platform/notifications.hpp"
#include "tg3ds/ui/preferences.hpp"
#include <algorithm>
#include <cassert>
#include <cstdlib>
#include <iostream>
#include <vector>

namespace {
std::uint64_t milliseconds=0;
bool sleep_allowed=true, fail_mcu=false, fail_ptm=false, fail_shell=false, fail_alloc=false;
u8 shell_state=1;
int mcu_refs=0,ptm_refs=0, allocations=0,queue_calls=0,clear_calls=0,sleep_calls=0;
std::vector<InfoLedPattern> patterns;
ndspWaveBuf* queued=nullptr;
void check_channel(int channel){assert(channel==1);}
void advance(unsigned ms){milliseconds+=ms;}
}
std::int64_t svcGetSystemTick(){return static_cast<std::int64_t>((milliseconds*SYSCLOCK_ARM11+999)/1000);}
bool aptIsSleepAllowed(){return sleep_allowed;}
void aptSetSleepAllowed(bool allow){sleep_allowed=allow;++sleep_calls;}
Result mcuHwcInit(){if(fail_mcu)return -1;++mcu_refs;return 0;}
void mcuHwcExit(){assert(mcu_refs>0);--mcu_refs;}
Result ptmuInit(){if(fail_ptm)return -1;++ptm_refs;return 0;}
void ptmuExit(){assert(ptm_refs>0);--ptm_refs;}
Result PTMU_GetShellState(u8* out){if(fail_shell)return -1;*out=shell_state;return 0;}
Result MCUHWC_SetInfoLedPattern(const InfoLedPattern* p){patterns.push_back(*p);return 0;}
void* linearAlloc(std::size_t size){if(fail_alloc)return nullptr;assert(size<=8192);++allocations;return std::malloc(size);}
void linearFree(void* p){assert(allocations>0);--allocations;std::free(p);}
void DSP_FlushDataCache(const void*,u32 size){assert(size<=8192);}
void ndspChnReset(int ch){check_channel(ch);}
void ndspChnSetInterp(int ch,int){check_channel(ch);}
void ndspChnSetRate(int ch,float rate){check_channel(ch);assert(rate==16000);}
void ndspChnSetFormat(int ch,int fmt){check_channel(ch);assert(fmt==NDSP_FORMAT_MONO_PCM16);}
void ndspChnSetMix(int ch,const float* m){check_channel(ch);assert(m[0]>0&&m[0]<=1&&m[1]==m[0]);}
void ndspChnWaveBufClear(int ch){check_channel(ch);++clear_calls;if(queued)queued->status=NDSP_WBUF_FREE;queued=nullptr;}
void ndspChnWaveBufAdd(int ch,ndspWaveBuf* w){check_channel(ch);assert(w->nsamples==2880&&w->data_pcm16[0]==0&&w->data_pcm16[w->nsamples-1]==0);assert(std::any_of(w->data_pcm16,w->data_pcm16+w->nsamples,[](auto sample){return sample!=0;}));w->status=NDSP_WBUF_QUEUED;queued=w;++queue_calls;}
void ndspChnSetPaused(int ch,bool paused){check_channel(ch);assert(!paused);}

void test_platform(){
 using namespace tg3ds::platform;
 shutdown_notifications();notify_incoming();init_notifications(true);init_notifications(true);
 assert(mcu_refs==1&&ptm_refs==1&&allocations==1);
 configure_notifications(false,false,false);notify_incoming();assert(patterns.empty()&&queue_calls==0&&sleep_allowed);
 configure_notifications(true,true,true);assert(!sleep_allowed&&!notifications_sleep_allowed()&&notifications_shell_known());notify_incoming();assert(queue_calls==1&&patterns.size()==1);
 assert(patterns.back().loopDelay==255&&patterns.back().bluePattern[11]>0&&patterns.back().bluePattern[31]==0);
 notify_incoming();assert(queue_calls==1&&patterns.size()==1);
 advance(250);shell_state=0;pump_notifications();assert(notifications_shell_closed());
 advance(250);fail_shell=true;pump_notifications();assert(!notifications_shell_closed());fail_shell=false;
 advance(1800);pump_notifications();assert(patterns.size()==2&&patterns.back().bluePattern[11]==0);
 queued->status=NDSP_WBUF_DONE;notify_incoming();assert(queue_calls==2&&patterns.size()==3);
 configure_notifications(false,false,false);assert(sleep_allowed&&patterns.size()==4&&queued==nullptr);
 const int cleared=clear_calls, sleeps=sleep_calls;configure_notifications(false,false,false);assert(clear_calls==cleared&&sleep_calls==sleeps);
 shutdown_notifications();shutdown_notifications();assert(allocations==0&&mcu_refs==0&&ptm_refs==0&&sleep_allowed);
 // Without PTM the lid cannot be observed, so rendering never pauses - but
 // the APT lid policy is independent of PTM and pocket mode still holds the
 // console awake, which is the part the user asked for.
 fail_mcu=true;fail_ptm=true;init_notifications(false);configure_notifications(true,true,true);notify_incoming();assert(!sleep_allowed&&!notifications_shell_known()&&allocations==0&&patterns.size()==4&&queue_calls==2);shutdown_notifications();assert(mcu_refs==0&&ptm_refs==0&&sleep_allowed);
 fail_mcu=false;fail_ptm=false;fail_alloc=true;sleep_allowed=false;init_notifications(true);configure_notifications(true,false,false);notify_incoming();shutdown_notifications();assert(!sleep_allowed&&allocations==0&&mcu_refs==0&&ptm_refs==0);
}
void append(std::vector<std::uint8_t>& out,std::uint32_t n){for(int i=0;i<4;++i)out.push_back(static_cast<std::uint8_t>(n>>(i*8)));}
void checksum(std::vector<std::uint8_t>& bytes){std::uint32_t hash=0x811c9dc5;for(auto b:bytes){hash^=b;hash*=0x01000193;}append(bytes,hash);}
void test_preferences(){
 using namespace tg3ds::ui;
 UiPreferences current;assert(!current.pocket_mode&&!current.notification_sound&&!current.notification_led);
 current.pocket_mode=true;current.notification_sound=true;current.notification_led=true;current.text_size=TextSizePreference::Large;
 auto bytes=serialize_preferences(current);UiPreferences restored;assert(parse_preferences(bytes,restored)&&restored.pocket_mode&&restored.notification_sound&&restored.notification_led&&restored.text_size==TextSizePreference::Large);
 // Exact v1 field ordering, no pocket bit. Existing choices survive migration.
 std::vector<std::uint8_t> old={'T','G','3','D','S','P','R','1'};for(auto n:{1U,1U,2U,1U,1U,2U,0U})append(old,n);checksum(old);
 assert(parse_preferences(old,restored)&&!restored.pocket_mode&&restored.notification_sound&&restored.notification_led&&restored.theme==ThemePreference::Light&&restored.text_size==TextSizePreference::Large&&restored.history_retention==2);
 bytes[36]=2;bytes.resize(bytes.size()-4);checksum(bytes);assert(!parse_preferences(bytes,restored)&&!restored.pocket_mode);
 old[8]=2;old.resize(old.size()-4);checksum(old);assert(!parse_preferences(old,restored));
}
int main(){test_platform();test_preferences();std::cout<<"notifications: DSP isolation, bounded chime, LED lifecycle, pocket policy, service failure, v1/v2 preferences passed\n";}
