#pragma once
#include <cmath>
#include <cstdlib>
#include <cstdint>
namespace tg3ds::ui {
struct TouchContext {
    std::int64_t account=0,peer=0;
    int topic=0,view=0,section=0;
    bool operator==(const TouchContext& b) const {return account==b.account&&peer==b.peer&&topic==b.topic&&view==b.view&&section==b.section;}
};
// A captured touch activates only on release; dragging never becomes a tap.
//
// Lifting the finger used to stop the list dead, which is how a 2011 touch
// panel behaved and not how anyone reads a chat now. A drag keeps a smoothed
// per-frame velocity, and a release that was still moving hands it to a fling
// that decays over roughly half a second. The fling emits the same Drag
// results as the finger did, so every caller scrolls the way it already does.
// Anything that would make the motion wrong cancels it outright: a new touch
// (the universal "stop here" gesture), a physical key, or a change of view.
class TouchScroll {
public:
    enum class Kind { Pass, Wait, Tap, Drag };
    struct Result {Kind kind=Kind::Pass;int x=0,y=0,delta=0;};
    Result update(bool pressed,bool held,bool other_key,int x,int y,bool eligible,TouchContext context) {
        if(active_) {
            if(!(context==context_)||other_key)cancelled_=true;
            if(pressed||held) {
                if(cancelled_)return {other_key?Kind::Pass:Kind::Wait};
                const bool crossed=std::abs(x-start_x_)>=8||std::abs(y-start_y_)>=8;
                if(!dragged_&&crossed){dragged_=true;last_y_=start_y_;velocity_=0.0f;}
                if(dragged_) {
                    const int delta=last_y_-y;last_y_=y;last_x_=x;
                    // Half of the previous estimate keeps a single stuttered
                    // sample from deciding the throw, while still following a
                    // finger that changes direction.
                    velocity_=velocity_*0.5f+static_cast<float>(delta)*0.5f;
                    return {Kind::Drag,x,y,delta};
                }
                return {Kind::Wait};
            }
            active_=false;
            if(stopped_fling_){stopped_fling_=false;return {Kind::Wait};}
            if(!cancelled_&&!dragged_)return {Kind::Tap,start_x_,start_y_};
            if(!cancelled_&&std::fabs(velocity_)>=kFlingStart) {
                if(velocity_>kFlingMax)velocity_=kFlingMax;
                if(velocity_<-kFlingMax)velocity_=-kFlingMax;
                flinging_=true;fling_carry_=0.0f;
                return {Kind::Wait};
            }
            velocity_=0.0f;
            return {other_key?Kind::Pass:Kind::Wait};
        }
        if(flinging_) {
            // A finger back on the glass is how every touch UI says "stop",
            // so cancel before the press is read as the start of a new drag.
            // That first touch only stops it: releasing must not also open
            // whatever happened to be under the finger.
            if(pressed){stop_fling();stopped_fling_=true;}
            else if(other_key||!(context==context_))stop_fling();
            else {
                velocity_*=kFlingDecay;
                fling_carry_+=velocity_;
                // Sub-pixel frames must not be rounded away, or a slow tail
                // scrolls at a fraction of the speed it should.
                const int delta=static_cast<int>(fling_carry_);
                fling_carry_-=static_cast<float>(delta);
                if(std::fabs(velocity_)<kFlingStop)stop_fling();
                if(delta!=0)return {Kind::Drag,last_x_,last_y_,delta};
                if(flinging_)return {Kind::Wait};
            }
        }
        if(pressed&&eligible&&!other_key){active_=true;dragged_=cancelled_=false;start_x_=x;start_y_=last_y_=y;last_x_=x;context_=context;return {Kind::Wait};}
        return {};
    }
    // The caller knows when the list has nothing left to scroll; a fling that
    // keeps running against a stop is invisible work and eats the next touch.
    void stop_fling(){flinging_=false;velocity_=0.0f;fling_carry_=0.0f;}
    bool flinging() const {return flinging_;}
private:
    // Pixels per frame at 60 Hz: below the start threshold a release reads as
    // a deliberate stop, and the decay spends a throw over about half a second.
    static constexpr float kFlingStart=2.0f;
    static constexpr float kFlingStop=0.35f;
    static constexpr float kFlingMax=40.0f;
    static constexpr float kFlingDecay=0.93f;
    bool active_=false,dragged_=false,cancelled_=false,flinging_=false;
    bool stopped_fling_=false;
    int start_x_=0,start_y_=0,last_x_=0,last_y_=0;
    float velocity_=0.0f,fling_carry_=0.0f;
    TouchContext context_;
};
}
