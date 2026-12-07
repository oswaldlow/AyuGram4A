#include "tg3ds/ui/render.hpp"
#include <cassert>
#include <cmath>
#include <iostream>
unsigned audit_triangles=0,audit_rects=0;
std::vector<std::array<float,7>> test_triangles;
int main(){
 constexpr float pi=3.14159265358979323846f,half=pi/2.0f;
 for(float x:{0.0f,0.4f,111.2f})for(float w:{3.0f,18.0f,66.0f,400.0f})for(float h:{8.0f,42.0f,100.0f})for(float radius:{0.5f,1.5f,7.0f,12.0f}){
 test_triangles.clear();audit_rects=0;const float y=35.6f,z=.4f;
 tg3ds::ui::render::rounded(x,y,w,h,radius,0,z);const auto r=std::max(0.0f,std::min(radius,std::min(w,h)/2));
 if(r<.75f){assert(test_triangles.empty()&&audit_rects==1);continue;}
 assert(test_triangles.size()==32&&audit_rects==3);const float centers[][3]={{x+r,y+r,pi},{x+w-r,y+r,pi+half},{x+w-r,y+h-r,0},{x+r,y+h-r,half}};
 unsigned n=0;for(const auto& c:centers)for(int i=0;i<8;++i){const float a=c[2]+half*i/8,b=c[2]+half*(i+1)/8;const std::array<float,7> expected={c[0],c[1],c[0]+r*std::cos(a),c[1]+r*std::sin(a),c[0]+r*std::cos(b),c[1]+r*std::sin(b),z};assert(test_triangles[n++]==expected);}
 }
 std::cout<<"render geometry: exact original float vertices/order/count at fractional coordinates, clamped radii and varied sizes passed\n";
}
