#pragma once
#include "JuceIncludes.h"
#include <array>
#include <algorithm>
namespace xtc::ui
{
inline constexpr int maximumCardWidth=820,minimumCardWidth=760,cardColumnGap=12,cardPageMargin=14;
inline juce::Rectangle<int> cardFrame(int width,int maximumWidth=maximumCardWidth*2+cardColumnGap)
{
 const int usable=std::max(0,width-cardPageMargin*2),content=std::min(usable,maximumWidth);
 return {(width-content)/2,cardPageMargin,content,0};
}
template<size_t Count> struct CardLayout
{
 std::array<juce::Rectangle<int>,Count> cards{};
 int contentHeight=cardPageMargin*2,columns=1;
};
// Stable alternating columns, independent stacks; no neighbour-height padding.
// Pure bounded layout shared by preferred height and resized. No data analysis.
template<size_t Count> CardLayout<Count> layoutCards(int width,const std::array<int,Count>& heights)
{
 CardLayout<Count> result;const auto frame=cardFrame(width);
 result.columns=frame.getWidth()>=minimumCardWidth*2+cardColumnGap?2:1;
 const int contentWidth=result.columns==1?std::min(frame.getWidth(),maximumCardWidth):frame.getWidth();
 const int cardWidth=(contentWidth-(result.columns-1)*cardColumnGap)/result.columns;
 const int left=(width-contentWidth)/2;std::array<int,2> bottom{cardPageMargin,cardPageMargin};size_t slot=0;
 for(size_t index=0;index<Count;++index)
 {
  if(heights[index]<=0)continue;
  const int column=(int)(slot++%(size_t)result.columns);
  result.cards[index]={left+column*(cardWidth+cardColumnGap),bottom[(size_t)column],cardWidth,heights[index]};
  bottom[(size_t)column]+=heights[index]+cardColumnGap;
 }
 result.contentHeight=*std::max_element(bottom.begin(),bottom.begin()+result.columns)-cardColumnGap+cardPageMargin;
 if(slot==0)result.contentHeight=cardPageMargin*2;
 return result;
}
}
