#pragma once
#include "SceneFrames.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
namespace xtc::avr {
// ITU BS.2127 section10 point conversion, scalar adaptation of EBU libear
// conversion.cpp (Apache-2.0); reference/license under third_party/libear-coordinate-reference.
// This is an interoperability geometry, not a claim of Dolby-renderer equivalence.
inline std::array<double,3> roomPolar(const ObjectPoint& p)noexcept {
 const double x=2.*p.x-1.,y=1.-2.*p.y,z=p.z,rad=std::numbers::pi/180.;
 if(std::abs(x)<1e-10&&std::abs(y)<1e-10)return {0,std::abs(z)<1e-10?0:std::copysign(90.,z),std::max(.05,std::abs(z))};
 constexpr std::array<double,6> az{0,30,110,250,330,360};
 constexpr std::array<std::array<double,2>,6> v{{{0,1},{1,1},{1,-1},{-1,-1},{-1,1},{0,1}}};
 for(unsigned i=0;i<5;++i){const auto& a=v[i];const auto& b=v[i+1];const double det=a[0]*b[1]-b[0]*a[1];
  const double ga=(x*b[1]-b[0]*y)/det,gb=(a[0]*y-x*a[1])/det;
  if(ga< -1e-9||gb< -1e-9)continue;
  const double r=ga+gb,t=std::clamp(gb/r,0.,1.);const double left=std::cos(t*std::numbers::pi/2),right=std::sin(t*std::numbers::pi/2);
  const double mid=(az[i]+az[i+1])/2;double angle=mid+std::atan(2*(right/(left+right)-.5)*std::tan((az[i+1]-mid)*rad))/rad;
  if(angle>180)angle-=360;
  const double el=std::atan2(z,r)/rad,absolute=std::abs(el);
  // The room x axis points right; Scene's positive azimuth points left.
  return {-angle,std::copysign(absolute>45?30+(absolute-45)*60/45:absolute*30/45,el),std::max(.05,absolute>45?std::abs(z):r)};
 }
 return {0,0,1};
}
}
