#include "tg3ds/ui/touch_scroll.hpp"
#include <cassert>
#include <iostream>
using namespace tg3ds::ui;
int main(){
 using K=TouchScroll::Kind;TouchContext c{1,2,0,1,0};TouchScroll s;
 auto event=[&](bool down,bool held,int x,int y,bool eligible=true,bool key=false){return s.update(down,held,key,x,y,eligible,c);};
 assert(event(true,true,50,50).kind==K::Wait);assert(event(false,true,53,55).kind==K::Wait);
 auto tap=event(false,false,0,0);assert(tap.kind==K::Tap&&tap.x==50&&tap.y==50);
 event(true,true,50,100);auto drag=event(false,true,50,80);assert(drag.kind==K::Drag&&drag.delta==20);
 drag=event(false,true,50,65);assert(drag.delta==15);assert(event(false,false,0,0).kind==K::Wait);
 event(true,true,50,100);assert(event(false,true,70,100).kind==K::Drag);assert(event(false,false,0,0).kind==K::Wait);
 event(true,true,50,100);++c.peer;assert(event(false,true,50,80).kind==K::Wait);assert(event(false,false,0,0).kind==K::Wait);
 event(true,true,50,100);assert(event(false,true,50,100,true,true).kind==K::Pass);assert(event(false,false,0,0).kind==K::Wait);
 assert(event(true,true,50,100,false).kind==K::Pass);assert(event(false,false,0,0).kind==K::Pass);
 // Momentum: a release that was still moving keeps scrolling, then settles.
 auto throw_up=[&]{event(true,true,50,200);for(int y=190;y>=150;y-=10)event(false,true,50,y);};
 throw_up();assert(event(false,false,0,0).kind==K::Wait);
 int total=0,frames=0;
 for(;;){auto f=event(false,false,0,0);if(f.kind==K::Pass)break;if(f.kind==K::Drag)total+=f.delta;assert(++frames<400);}
 // Four 10 px frames settle the estimate at 10 px/frame; 0.93 per frame spends
 // that over about 45 frames. Bounds, not a golden number: the feel is tuned.
 assert(total>60&&total<200&&frames>20&&frames<120);
 assert(event(false,false,0,0).kind==K::Pass);
 // The first touch during a fling only stops it - it must not also activate.
 throw_up();event(false,false,0,0);assert(event(false,false,0,0).kind==K::Drag);
 assert(event(true,true,50,150).kind==K::Wait);
 assert(event(false,false,0,0).kind==K::Wait);
 assert(event(false,false,0,0).kind==K::Pass);
 // A physical key during a fling stops it and is handled normally.
 throw_up();event(false,false,0,0);assert(event(false,false,0,0).kind==K::Drag);
 assert(event(false,false,0,0,true,true).kind==K::Pass);
 assert(event(false,false,0,0).kind==K::Pass);
 // A finger that was already crawling on release is a deliberate stop.
 event(true,true,50,200);event(false,true,50,191);
 for(int y=190;y>=187;--y)event(false,true,50,y);
 assert(event(false,false,0,0).kind==K::Wait);
 assert(event(false,false,0,0).kind==K::Pass);
 std::cout<<"touch: jitter, delayed tap, vertical/horizontal drag, context cancellation, physical-key cancellation, excluded controls, fling decay, fling interruption passed\n";
}
