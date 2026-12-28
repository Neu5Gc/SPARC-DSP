#include "Mimo/DesignDefaults.h"
#include "MimoDesigner.h"
#include "RoomCorrection/HybridArtifact.h"
#include "UiTheme.h"
#include "ResponsePlotFrame.h"
#include "UxLabKorean.h"
#include <map>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <juce_cryptography/juce_cryptography.h>

namespace xtc
{
namespace
{
void put(juce::var& v,const juce::String& key,const juce::var& x){v.getDynamicObject()->setProperty(juce::Identifier(key),x);}
juce::String number(double x){return juce::String(x,17).trimCharactersAtEnd("0").trimCharactersAtEnd(".");}
juce::String gateLabel(const juce::String& key)
{
    static const std::map<juce::String,juce::String> labels{{"solver",juce::String::fromUTF8("해법 수렴")},{"realized_drive_grid",juce::String::fromUTF8("구현 계수의 구동 그리드")},
        {"numeric",juce::String::fromUTF8("수치 유효성")},{"direct_gain_limits",juce::String::fromUTF8("직접음 게인 한도")},{"direct_acoustic_target",juce::String::fromUTF8("직접음 음향 목표")},
        {"acoustic_target",juce::String::fromUTF8("음향 목표")},{"measured_multipoint_qualification",juce::String::fromUTF8("실측 다중 위치 검증")},{"realized_seat_protection",juce::String::fromUTF8("구현 계수의 위치 보호")}};
    const auto found=labels.find(key);return found==labels.end()?key:found->second;
}
juce::String warningText(const juce::String& raw)
{
    static const std::map<juce::String,juce::String> warnings{
        {"Unqualified timing: results cannot be accepted for physical installation.",juce::String::fromUTF8("타이밍 검증 미완료: 이 결과는 물리 출력에 설치할 수 없습니다.")},
        {"Paired virtual alignment: BRIR L/R and ORIR use the same per-direction shift. Original physical propagation times are not qualified.",juce::String::fromUTF8("가상 기준 정렬: 방향마다 BRIR 양 귀와 ORIR에 같은 이동을 사용합니다. 원래 물리 전파 시간의 검증을 의미하지 않습니다.")},
        {"Single receiver position; multipoint robustness is untested.",juce::String::fromUTF8("수음 위치가 하나입니다. 다중 위치의 견고성은 검증하지 않았습니다.")},
        {"No measured holdout positions; spatial generalization is untested.",juce::String::fromUTF8("실측 홀드아웃 위치가 없습니다. 다른 위치로의 일반화는 검증하지 않았습니다.")}};
    const auto found=warnings.find(raw);return found==warnings.end()?raw:found->second;
}
// UI labels are local to this editor. Stored enum values and user-authored
// position/speaker identities never pass through these presentation maps.
juce::String fieldDisplay(const juce::String& raw)
{
    static const std::map<juce::String,juce::String> labels{
        {"Filter type",juce::String::fromUTF8("필터 형식")},{"Design destination (managed by page)",juce::String::fromUTF8("설계 대상 (화면에서 관리)")},
        {"MIMO upper transition (Hz)",juce::String::fromUTF8("MIMO 상한 전환 (Hz)")},{"Correction lower edge (Hz)",juce::String::fromUTF8("보정 하한 (Hz)")},
        {"Target bass roll-off (Hz)",juce::String::fromUTF8("목표 저역 롤오프 (Hz)")},{"Regularization",juce::String::fromUTF8("정칙화 강도")},
        {"Baked reference delay (48 kHz samples)",juce::String::fromUTF8("필터에 포함된 기준 지연 (48 kHz 샘플)")},
        {"New processing buffer budget (48 kHz samples)",juce::String::fromUTF8("새 처리 버퍼 한도 (48 kHz 샘플)")},
        {"Total added delay limit (48 kHz samples)",juce::String::fromUTF8("총 추가 지연 한도 (48 kHz 샘플)")},
        {"Helper path additional delay (ms)",juce::String::fromUTF8("보조 경로 추가 지연 (ms)")},
        {"Coherent row sum limit (dB)",juce::String::fromUTF8("동상 입력의 행 합 한도 (dB)")},{"Individual path limit (dB)",juce::String::fromUTF8("개별 경로 한도 (dB)")},
        {"Helper path limit (dB)",juce::String::fromUTF8("보조 경로 한도 (dB)")},{"Helper stop-band limit (dB)",juce::String::fromUTF8("보조 경로 저지 대역 한도 (dB)")},
        {"FIR basis count",juce::String::fromUTF8("FIR 기저 개수")},{"FIR basis spacing (samples)",juce::String::fromUTF8("FIR 기저 간격 (샘플)")},
        {"Correction low-pass taps",juce::String::fromUTF8("보정 저역통과 탭 수")},{"Parallel IIR sections",juce::String::fromUTF8("병렬 IIR 섹션 수")},
        {"IIR pole placement",juce::String::fromUTF8("IIR 극점 배치")},{"Maximum IIR decay (ms)",juce::String::fromUTF8("최대 IIR 감쇠 시간 (ms)")},
        {"Include direct-sound EQ",juce::String::fromUTF8("직접음 EQ 포함")},{"Maximum EQ boost (dB)",juce::String::fromUTF8("최대 EQ 부스트 (dB)")},
        {"Maximum EQ cut (dB)",juce::String::fromUTF8("최대 EQ 감쇠 (dB)")},{"Direct EQ lower edge (Hz)",juce::String::fromUTF8("직접음 EQ 하한 (Hz)")},
        {"Direct EQ upper edge (Hz)",juce::String::fromUTF8("직접음 EQ 상한 (Hz)")},{"Direct EQ FIR taps",juce::String::fromUTF8("직접음 EQ FIR 탭 수")},
        {"Direct EQ IIR sections",juce::String::fromUTF8("직접음 EQ IIR 섹션 수")},{"Joint direct PEQ refinement",juce::String::fromUTF8("직접음 PEQ 공동 정밀화")},
        {"Early window start from arrival (ms)",juce::String::fromUTF8("도달 기준 초기 구간 시작 (ms)")},{"Early window end (ms)",juce::String::fromUTF8("초기 구간 끝 (ms)")},
        {"Late window start (ms)",juce::String::fromUTF8("후기 구간 시작 (ms)")},{"Late window end (ms)",juce::String::fromUTF8("후기 구간 끝 (ms)")},
        {"Early window objective weight",juce::String::fromUTF8("초기 구간 목표 가중치")},{"Late window objective weight",juce::String::fromUTF8("후기 구간 목표 가중치")},
        {"Normalize objective across measured positions",juce::String::fromUTF8("측정 위치 간 목표 정규화")},{"Protect worst training position",juce::String::fromUTF8("가장 불리한 학습 위치 보호")},
        {"Maximum position regression (dB)",juce::String::fromUTF8("위치 보호 최대 악화 (dB)")},{"ADMM penalty",juce::String::fromUTF8("ADMM 페널티")},
        {"Maximum solver iterations",juce::String::fromUTF8("최대 해법 반복 횟수")},{"Solver stopping tolerance",juce::String::fromUTF8("해법 종료 허용 오차")},
        {"Maximum magnitude RMS error (dB)",juce::String::fromUTF8("최대 크기 RMS 오차 (dB)")},{"Maximum phase RMS error (degrees)",juce::String::fromUTF8("최대 위상 RMS 오차 (도)")},
        {"Maximum position worsening (dB)",juce::String::fromUTF8("최대 위치 악화 (dB)")},{"Maximum direct EQ RMS error (dB)",juce::String::fromUTF8("최대 직접음 EQ RMS 오차 (dB)")},
        {"Include position",juce::String::fromUTF8("위치 포함")},{"Position role",juce::String::fromUTF8("위치 역할")},{"Position weight",juce::String::fromUTF8("위치 목표 가중치")},
        {"Include measured path",juce::String::fromUTF8("측정 경로 포함")},{"Include actuator",juce::String::fromUTF8("구동 출력 포함")},
        {"Also use as programme input (off = helper only)",juce::String::fromUTF8("프로그램 입력으로도 사용 (끄면 보조 출력 전용)")},
        {"Usable lower edge (Hz)",juce::String::fromUTF8("사용 가능한 하한 (Hz)")},{"Usable upper edge (Hz)",juce::String::fromUTF8("사용 가능한 상한 (Hz)")}};
    const auto found=labels.find(raw);return found==labels.end()?raw:found->second;
}
juce::String groupDisplay(const juce::String& raw)
{
    static const std::map<juce::String,juce::String> groups{{"Matrix and target",juce::String::fromUTF8("행렬·목표")},{"Timing",juce::String::fromUTF8("타이밍")},
        {"Drive limits",juce::String::fromUTF8("구동 한도")},{"Helper isolation",juce::String::fromUTF8("보조 경로 분리")},{"FIR / IIR realization",juce::String::fromUTF8("FIR / IIR 구현")},
        {"Direct sound EQ",juce::String::fromUTF8("직접음 EQ")},{"Early / late objectives",juce::String::fromUTF8("초기·후기 목표")},{"Position protection",juce::String::fromUTF8("위치 보호")},
        {"Solver",juce::String::fromUTF8("해법")},{"Acceptance criteria",juce::String::fromUTF8("수용 기준")}};
    const auto found=groups.find(raw);return found==groups.end()?raw:found->second;
}
juce::String fieldExplanation(const juce::String& key)
{
    if(key=="split")return juce::String::fromUTF8("train: 학습 / validation: 검증 / holdout: 학습에 사용하지 않는 별도 검토 위치.");
    if(key=="as_input")return juce::String::fromUTF8("끄면 새 프로그램 신호의 입력에서는 제외하고 행렬의 보조 출력 경로로만 사용합니다.");
    if(key=="weight"||key=="seat_normalize")return juce::String::fromUTF8("목표 함수의 위치별 비중에 대한 설정입니다. 측정 신호의 게인을 바꾸지 않습니다.");
    if(key=="arrival_sample"||key=="direct_end_sample")return juce::String::fromUTF8("공통 64샘플 보호 구간을 포함한 보존 응답 안의 샘플 좌표입니다. 새 지연을 추가하는 설정이 아닙니다.");
    if(key=="backend")return juce::String::fromUTF8("fir: 유한 임펄스 응답 / iir: 무한 임펄스 응답.");
    if(key=="iir_pole_strategy")return juce::String::fromUTF8("logarithmic: 로그 간격 / adaptive: 적응형 극점 배치.");
    return {};
}
juce::String statusDisplay(const juce::String& raw)
{
    static const std::map<juce::String,juce::String> states{{"Preparing measurement snapshot",juce::String::fromUTF8("측정 스냅샷 준비 중")},
        {"Generation validated. Review the result before Apply.",juce::String::fromUTF8("생성 검증 완료. 결과를 검토한 뒤 적용하세요.")},
        {"Generation completed with failed acceptance gates. Review available; Apply blocked.",juce::String::fromUTF8("생성 완료 · 수용 기준 미통과. 검토만 가능하며 적용은 차단됩니다.")}};
    const auto found=states.find(raw);return found==states.end()?raw:found->second;
}

}
class MimoDesigner::Form final:public juce::Component
{
public:
    struct Row
    {juce::Label label;juce::TextEditor text;juce::ToggleButton toggle;juce::ComboBox choice;bool isTitle=false;juce::String key;std::function<void()> sync,commit;std::function<bool()> agrees;};
    std::vector<std::unique_ptr<Row>> rows;
    void title(const juce::String& text)
    {auto r=std::make_unique<Row>();r->isTitle=true;r->label.setText(text,juce::dontSendNotification);r->label.setFont(juce::FontOptions(18.f,juce::Font::bold));r->label.setMinimumHorizontalScale(1.f);r->label.setComponentID("mimo.form.heading."+juce::String((int)rows.size()));addAndMakeVisible(r->label);rows.push_back(std::move(r));++layoutRevision;}
    void field(const juce::String& label,juce::var object,const juce::String& key,const juce::String& kind,
               double lo,double hi,double scale,const juce::StringArray& choices,std::function<void()> edited)
    {
        auto r=std::make_unique<Row>();r->label.setText(fieldDisplay(label),juce::dontSendNotification);r->label.setFont(juce::FontOptions(16.f));r->label.setMinimumHorizontalScale(1.f);addAndMakeVisible(r->label);
        const auto value=object[juce::Identifier(key)];const auto explanation=fieldExplanation(key);const auto tooltip=fieldDisplay(label)+(explanation.isEmpty()?juce::String{}:"\n"+explanation);r->label.setTooltip(tooltip);r->toggle.setTooltip(tooltip);r->choice.setTooltip(tooltip);
        if(kind=="bool")
        {r->toggle.setToggleState((bool)value,juce::dontSendNotification);addAndMakeVisible(r->toggle);r->toggle.onClick=[object,key,b=&r->toggle,edited]()mutable{if(object[juce::Identifier(key)]==juce::var(b->getToggleState()))return;put(object,key,b->getToggleState());edited();};}
        else if(kind=="enum")
        {
            for(int i=0;i<choices.size();++i)
            {
                const auto& valueName=choices[i];
                auto caption=valueName;
                if(key=="split")
                {
                    if(valueName=="train")caption=juce::String::fromUTF8("설계에 사용");
                    else if(valueName=="validation")caption=juce::String::fromUTF8("검증에 사용");
                    else if(valueName=="holdout")caption=juce::String::fromUTF8("독립 검증");
                }
                r->choice.addItem(caption,i+1);
            }
            r->choice.setSelectedId(choices.indexOf(value.toString())+1,juce::dontSendNotification);
            ui::styleComboBox(r->choice);r->choice.setScrollWheelEnabled(false);addAndMakeVisible(r->choice);
            r->choice.onChange=[object,key,choices,b=&r->choice,edited]()mutable
            {
                const int index=b->getSelectedId()-1;
                if(!juce::isPositiveAndBelow(index,choices.size())||object[juce::Identifier(key)]==juce::var(choices[index]))return;
                put(object,key,choices[index]);edited();
            };
        }
        else
        {
            ui::styleSingleLineTextEditor(r->text);r->text.setText(value.isString()?value.toString():number((double)value*scale),false);if(value.isString())r->text.setColour(juce::TextEditor::outlineColourId,juce::Colours::red);addAndMakeVisible(r->text);
            r->text.setTooltip(tooltip+juce::String::fromUTF8("\n허용 범위: ")+number(lo*scale)+" ~ "+number(hi*scale));
            r->text.onTextChange=[object,key,b=&r->text,lo,hi,scale,kind,edited]()mutable
            {
                const auto raw=b->getText().trim().toStdString();char* end=nullptr;const double n=std::strtod(raw.c_str(),&end),x=n/scale;
                const bool valid=!raw.empty()&&end==raw.c_str()+raw.size()&&std::isfinite(x)&&x>=lo&&x<=hi&&((kind!="integer"&&scale==1)||n==std::floor(n));
                b->setColour(juce::TextEditor::outlineColourId,valid?ui::textColour().withAlpha(.25f):juce::Colours::red);
                // Invalid editing also invalidates the previous candidate; the
                // worker's typed Settings validation rejects the sentinel.
                const juce::var next=valid?(kind=="integer"?juce::var((int)x):juce::var(x)):juce::var(b->getText());if(object[juce::Identifier(key)]==next)return;put(object,key,next);edited();
            };
        }
        r->commit=kind=="bool"?r->toggle.onClick:kind=="enum"?r->choice.onChange:r->text.onTextChange;
        r->agrees=[object,key,kind,scale,choices,b=r.get()]
        {const auto v=object[juce::Identifier(key)];if(kind=="bool")return (bool)v==b->toggle.getToggleState();if(kind=="enum")return b->choice.getSelectedId()>0&&b->choice.getSelectedId()==choices.indexOf(v.toString())+1;
         const auto raw=b->text.getText().trim().toStdString();char* end=nullptr;const double value=std::strtod(raw.c_str(),&end)/scale;
         return !raw.empty()&&end==raw.c_str()+raw.size()&&(v.isInt()||v.isInt64()||v.isDouble())&&std::isfinite(value)&&std::abs(value-(double)v)<=1e-12*std::max(1.0,std::abs(value));};
        r->key=key;r->sync=[object,key,kind,scale,choices,b=r.get()] {const auto v=object[juce::Identifier(key)];if(kind=="bool")b->toggle.setToggleState((bool)v,juce::dontSendNotification);else if(kind=="enum")b->choice.setSelectedId(choices.indexOf(v.toString())+1,juce::dontSendNotification);else b->text.setText(number((double)v*scale),false);};
        const auto id="mimo.option."+key;r->text.setComponentID(id);r->toggle.setComponentID(id);r->choice.setComponentID(id);
        r->label.setComponentID("mimo.fieldLabel."+key+"."+juce::String((int)rows.size()));r->label.setMinimumHorizontalScale(1.f);
        rows.push_back(std::move(r));++layoutRevision;
    }
    bool matches()const{for(const auto& r:rows)if(r->agrees&&!r->agrees())return false;return true;}
    void flush(){for(auto& r:rows)if(r->agrees&&!r->agrees()&&r->commit)r->commit();}
    void realization(bool iir)
    {for(auto& r:rows)if(!r->isTitle)
     {const bool firOnly=r->key.startsWith("fir_")||r->key=="lowpass_taps"||r->key=="direct_fir_taps"||r->key=="reference_delay_ms"||r->key=="new_runtime_latency_ms"||r->key=="helper_extra_ms";
      const bool iirOnly=r->key.startsWith("iir_")||r->key=="direct_iir_sections"||r->key=="direct_peq_refine";
      const bool enabled=!(firOnly&&iir)&&!(iirOnly&&!iir);r->label.setEnabled(enabled);r->text.setEnabled(enabled);r->choice.setEnabled(enabled);r->toggle.setEnabled(enabled);}}
    int preferredHeight(int outerWidth) const {return layoutRows(outerWidth,false);}
    void resized()override
    {
        if(lastWidth==getWidth()&&lastLayoutRevision==layoutRevision)return;lastWidth=getWidth();lastLayoutRevision=layoutRevision;
        desiredHeight=layoutRows(getWidth(),true);
    }
    int layoutRows(int outerWidth,bool arrange) const
    {
        const int contentWidth=std::min(1280,std::max(100,outerWidth-24));const bool two=contentWidth>=1120;
        const int width=std::min(620,two?(contentWidth-24)/2:contentWidth);int y=12,col=0,lineHeight=0;
        for(auto& r:rows)
        {
            if(r->isTitle){if(col){y+=lineHeight+8;col=0;lineHeight=0;}const int h=std::max(32,(int)ui::calculateTextHeight(r->label.getText(),(float)std::max(1,contentWidth-10),r->label.getFont())+8);if(arrange)r->label.setBounds(12,y,contentWidth,h);y+=h+8;continue;}
            const int control=std::min(230,std::max(140,width/2)),labelWidth=width-control-12;
            const int height=std::max(36,(int)ui::calculateTextHeight(r->label.getText(),(float)std::max(1,labelWidth-10),r->label.getFont())+8);
            const int x=12+col*(width+24);if(arrange)r->label.setBounds(x,y,labelWidth,height);
            const auto c=juce::Rectangle<int>(x+labelWidth+12,y+2,control,32);if(arrange){r->text.setBounds(c);r->choice.setBounds(c);r->toggle.setBounds(c);}
            lineHeight=std::max(lineHeight,height);
            if(two&&col==0)col=1;else{col=0;y+=lineHeight+8;lineHeight=0;}
        }
        return y+(col?lineHeight+8:0)+16;
    }
    int desiredHeight=100,lastWidth=-1;unsigned layoutRevision=0,lastLayoutRevision=~0u;
};
class MimoDesigner::Curves final:public juce::Component
{
public:
    Curves()
    {
        fullRange.setButtonText(juce::String::fromUTF8("전체 대역 보기"));fullRange.setComponentID("mimo.review.fullRange");
        fullRange.setColour(juce::ToggleButton::textColourId,ui::textColour());addAndMakeVisible(fullRange);
        summary.setComponentID("mimo.review.band");summary.setColour(juce::Label::textColourId,ui::textColour());
        summary.setFont(juce::FontOptions(15.f));
        summary.setMinimumHorizontalScale(1.f);summary.setJustificationType(juce::Justification::topLeft);addAndMakeVisible(summary);
        fullRange.setTooltip(juce::String::fromUTF8("기본은 실제 보정 평가 대역입니다. 전체 보기의 음영은 같은 평가 대역을 표시합니다. 점은 저장된 표시용 주파수 표본이며, 합격 판정은 작업자의 전체 평가 그리드를 사용합니다."));
        fullRange.onClick=[this]{rebuild();repaint();};
    }
    void setCurve(const juce::var& value,double low,double high){curve=mimo::copy(value);passLow=low;passHigh=high;rebuild();repaint();}
    void setRelativePhase(bool relative){if(relativePhase!=relative){relativePhase=relative;rebuild();repaint();}}
    int preferredHeight(int width)const{return juce::jlimit(700,1000,480+std::max(100,width)/3);}
    void resized()override
    {
        auto a=getLocalBounds().reduced(12);fullRange.setBounds(a.removeFromTop(30));summary.setBounds(a.removeFromTop(44));
        updateFrames();
    }
    void paint(juce::Graphics& g)override
    {
        g.fillAll(ui::cardColour());auto all=getLocalBounds().toFloat().reduced(12);all.removeFromTop(78);g.setColour(ui::textColour());
        if(!ready){g.drawFittedText(emptyMessage,all.toNearestInt(),juce::Justification::centred,3);return;}
        g.setFont(juce::FontOptions(15.f));
        const juce::Colour colours[]{juce::Colour(0xff788a99),juce::Colour(0xff258d80),juce::Colour(0xffd98532)};
        auto legend=legendBounds;
        const juce::String names[]{juce::String::fromUTF8("보정 전"),juce::String::fromUTF8("보정 후"),juce::String::fromUTF8("목표")};
        for(int series=0;series<3;++series)
        {
            auto item=legend.removeFromLeft(std::min(94.f,all.getWidth()/3.f));
            auto line=item.removeFromLeft(21);
            g.setColour(colours[series]);
            g.drawLine(line.getX(),line.getCentreY(),line.getRight()-4,line.getCentreY(),2.f);
            g.setColour(ui::textColour());
            g.drawText(names[series],item,juce::Justification::centredLeft);
        }
        for(int index=0;index<2;++index)
        {
            const auto& plot=plots[(size_t)index];const auto& frame=frames[(size_t)index];const auto axes=frame.bounds();
            g.setColour(ui::textColour());g.drawText(plot.title,titleBounds[(size_t)index],juce::Justification::left);
            frame.drawGrid(g);
            {
                juce::Graphics::ScopedSaveState clipped(g);g.reduceClipRegion(axes.toNearestInt());
                if(fullRange.getToggleState()&&validBand)
                {g.setColour(juce::Colour(0xff258d80).withAlpha(.09f));g.fillRect(bandBounds[(size_t)index]);}
                const auto transform=juce::AffineTransform::scale(axes.getWidth(),axes.getHeight()).translated(axes.getX(),axes.getY());
                for(size_t series=0;series<plot.paths.size();++series)
                {
                    g.setColour(colours[series]);g.strokePath(plot.paths[series],juce::PathStrokeType(1.8f),transform);
                    for(const auto point:plot.points[series]){const auto p=point.transformedBy(transform);g.fillEllipse(p.x-1.8f,p.y-1.8f,3.6f,3.6f);}
                }
            }
            frame.drawLabels(g);g.setColour(ui::textColour());
            g.drawText(juce::String::fromUTF8("주파수 (Hz)"),unitBounds[(size_t)index],juce::Justification::right);
        }
    }
private:
    void updateFrames()
    {
        auto all=getLocalBounds().toFloat().reduced(12);all.removeFromTop(78);legendBounds=all.removeFromTop(26);
        for(int index=0;index<2;++index)
        {
            auto axes=all.removeFromTop(all.getHeight()/(2-index));axes.removeFromBottom(22);
            titleBounds[(size_t)index]=axes.removeFromTop(24);
            axes.removeFromLeft(58);axes.removeFromRight(30);axes.removeFromBottom(22);
            auto& frame=frames[(size_t)index];const auto& plot=plots[(size_t)index];
            frame.set(axes,{viewLow,viewHigh},{plot.low,plot.high},ui::ResponsePlotFrame::XScale::frequency);
            unitBounds[(size_t)index]={axes.getX(),axes.getBottom()+20,axes.getWidth(),18};
            bandBounds[(size_t)index]={};
            if(validBand&&std::min(passHigh,viewHigh)>std::max(passLow,viewLow))
            {
                const float left=frame.x(std::max(passLow,viewLow)),right=frame.x(std::min(passHigh,viewHigh));
                bandBounds[(size_t)index]={left,axes.getY(),right-left,axes.getHeight()};
            }
        }
        getProperties().set("mimo.plot.axisHeight",std::max(0,(int)frames[0].bounds().getHeight()));
    }
    // Only selected, decimated display data is converted on result/selection
    // changes. Paint and resize reuse normalized paths; only the small cached
    // axis frame is refreshed on resize, never the raw display-bin data.
    void rebuild()
    {
        ready=false;plots={};emptyMessage=juce::String::fromUTF8("최종 내보내기 계수를 검토하려면 생성하세요");
        summary.setText(juce::String::fromUTF8("표시할 주파수 응답이 없습니다."),juce::dontSendNotification);
        getProperties().set("mimo.plot.displayPoints",0);getProperties().set("mimo.plot.phaseBreaks",0);
        const auto* frequency=curve["frequency"].getArray();if(!frequency||frequency->isEmpty()||frequency->size()>8192)return;
        const auto numeric=[](const juce::var& v){return (v.isInt()||v.isInt64()||v.isDouble())&&std::isfinite((double)v);};
        double previous=0;for(const auto& f:*frequency){if(!numeric(f)||(double)f<=previous)return;previous=(double)f;}
        validBand=std::isfinite(passLow)&&std::isfinite(passHigh)&&passLow>0&&passHigh>passLow;
        viewLow=fullRange.getToggleState()||!validBand?(double)frequency->getFirst():passLow;
        viewHigh=fullRange.getToggleState()||!validBand?(double)frequency->getLast():passHigh;
        if(viewHigh<=viewLow)return;
        int points=0;double last=0,gap=0;
        for(const auto& f:*frequency)if((double)f>=viewLow&&(double)f<=viewHigh){if(points)gap=std::max(gap,(double)f-last);last=(double)f;++points;}
        const auto hz=[](double f){return juce::String(f,f<100?1:0)+" Hz";};
        summary.setText((validBand?juce::String::fromUTF8("평가 대역 ")+hz(passLow)+juce::String::fromUTF8("–")+hz(passHigh):juce::String::fromUTF8("평가 대역 미기록 · 전체 표시"))
            +juce::String::fromUTF8(" · 표시 표본 ")+juce::String(points)+juce::String::fromUTF8("개 · 최대 간격 ")+hz(gap)
            +(fullRange.getToggleState()&&validBand?juce::String::fromUTF8(" · 음영: 평가 대역"):juce::String())
            +juce::String::fromUTF8("\n점: 실제 표시 표본 / 선: 표본 연결 · 추가 평활화 없음"),juce::dontSendNotification);
        getProperties().set("mimo.plot.lowHz",viewLow);getProperties().set("mimo.plot.highHz",viewHigh);
        getProperties().set("mimo.plot.displayPoints",points);getProperties().set("mimo.plot.maximumGapHz",gap);
        getProperties().set("mimo.plot.fullRange",fullRange.getToggleState());getProperties().set("mimo.plot.phaseBreaks",0);
        if(points==0){emptyMessage=juce::String::fromUTF8("평가 대역에 저장된 표시 표본이 없습니다. 전체 대역 보기에서 주파수 해상도를 확인하세요.");return;}
        int phaseBreaks=0;
        for(int index=0;index<2;++index)
        {
            auto& plot=plots[(size_t)index];const bool errorPhase=relativePhase&&curve["phase_error"].isArray();
            plot.title=index?(errorPhase?juce::String::fromUTF8("목표 대비 위상 오차 (도 · 공통 기준 정렬)"):juce::String::fromUTF8("랩 위상 (도)")):juce::String::fromUTF8("응답 크기 (dB)");
            const auto values=curve[index?(errorPhase?"phase_error":"phase"):"magnitude"];if(!values.isArray())return;
            plot.low=-180;plot.high=180;
            double low=1e6,high=-1e6;
            for(const auto& series:*values.getArray())
            {
                const auto* data=series.getArray();if(!data||data->size()!=frequency->size())return;
                for(int n=0;n<data->size();++n){if(!numeric(data->getReference(n)))return;if((double)frequency->getReference(n)>=viewLow&&(double)frequency->getReference(n)<=viewHigh){low=std::min(low,(double)data->getReference(n));high=std::max(high,(double)data->getReference(n));}}
            }
            if(index==0){plot.low=std::floor((low-3)/10)*10;plot.high=std::ceil((high+3)/10)*10;if(plot.high-plot.low<20)plot.low=plot.high-20;getProperties().set("mimo.plot.magnitudeLowDb",plot.low);getProperties().set("mimo.plot.magnitudeHighDb",plot.high);}
            else if(errorPhase){plot.high=std::min(180.,std::max(15.,std::ceil(std::max(std::abs(low),std::abs(high))/15)*15));plot.low=-plot.high;}
            for(int series=0;series<values.getArray()->size()&&series<3;++series)
            {
                const auto* data=values.getArray()->getReference(series).getArray();if(!data||data->size()!=frequency->size())return;auto& path=plot.paths[(size_t)series];
                bool started=false;double previousValue=0;
                for(int point=0;point<frequency->size();++point)
                {
                    const double f=(double)frequency->getReference(point);if(f<viewLow||f>viewHigh)continue;
                    const double value=(double)data->getReference(point);const float x=xAt(f),y=1-(float)((value-plot.low)/(plot.high-plot.low));
                    const bool wrap=started&&index&&std::abs(value-previousValue)>180;
                    if(!started||wrap){path.startNewSubPath(x,y);if(wrap)++phaseBreaks;}else path.lineTo(x,y);
                    plot.points[(size_t)series].push_back({x,y});started=true;previousValue=value;
                }
            }
        }
        getProperties().set("mimo.plot.phaseBreaks",phaseBreaks);ready=true;updateFrames();
    }
    float xAt(double hz)const{return (float)(std::log(hz/viewLow)/std::log(viewHigh/viewLow));}
    struct Plot{juce::String title;double low=-180,high=180;std::array<juce::Path,3> paths;std::array<std::vector<juce::Point<float>>,3> points;};
    std::array<Plot,2> plots;
    std::array<ui::ResponsePlotFrame,2> frames;
    std::array<juce::Rectangle<float>,2> titleBounds,unitBounds,bandBounds;
    juce::Rectangle<float> legendBounds;
    juce::var curve;bool relativePhase=true,ready=false,validBand=false;
    juce::ToggleButton fullRange;juce::Label summary;juce::String emptyMessage;
    double passLow=0,passHigh=0,viewLow=12,viewHigh=22000;
};
MimoDesigner::MimoDesigner(juce::var value,CaptureFactory capture,std::function<void(juce::var)> draft,Apply install,const juce::File& resources,const juce::File& managed)
    :recipe(mimo::copy(value)),captureFactory(std::move(capture)),saveDraft(std::move(draft)),applyResult(std::move(install)),runtime(resources==juce::File()?mimo::findRuntime():resources),managedDirectory(managed==juce::File()?mimo::cacheDirectory():managed)
{
    setComponentID("mimo.designer");juce::String error;schema=mimo::loadSchema(runtime,error);
    heading.setComponentID("mimo.heading");description.setComponentID("mimo.instructions");status.setComponentID("mimo.status");
    reference.setComponentID("mimo.reference");add.setComponentID("mimo.measurements.add");
    referenceStatus.setComponentID("mimo.reference.status");referenceStatus.setMinimumHorizontalScale(1.f);
    referenceStatus.setJustificationType(juce::Justification::centredLeft);
    generateButton.setComponentID("mimo.generate");stop.setComponentID("mimo.stop");apply.setComponentID("mimo.apply");
    tabs.setComponentID("mimo.steps");curveSelection.setComponentID("mimo.review.curve");phaseDisplay.setComponentID("mimo.review.phase");
    report.setComponentID("mimo.review.report");
    for(auto* label:{&heading,&description,&status})label->setMinimumHorizontalScale(1.f);
    heading.setText(recipe["domain"].toString()=="source"?juce::String::fromUTF8("공간 · ORIR MIMO 설계"):juce::String::fromUTF8("룸 · 스피커 보정   /   MIMO"),juce::dontSendNotification);heading.setFont(juce::FontOptions(18.f,juce::Font::bold));
    const bool source=recipe["domain"].toString()=="source";
    reference.setButtonText(source?juce::String::fromUTF8("소스 응답의 시간·레벨 기준 확인"):juce::String::fromUTF8("공통 측정 시간·레벨 기준 확인"));
    reference.setTooltip(source?juce::String::fromUTF8("현재 ORIR와 BRIR 양 귀의 도달 표식·상대 레벨을 소스 설계 기준으로 사용함을 확인합니다. 미확인 상태도 계산·검토는 가능하지만 적용은 차단됩니다. 확인은 파일을 정렬하거나 레벨을 바꾸는 작업이 아니며 물리 시간 측정을 대신하지 않습니다.")
        :juce::String::fromUTF8("선택한 측정의 공통 캡처 클록·레벨·직접음 도달 표식을 확인합니다. 확인과 각 위치의 시간 기준 검증이 모두 필요합니다. 미확인 결과는 계산·검토만 가능합니다."));
    description.setText(source?juce::String::fromUTF8("현재 ORIR → 전체 행렬 → BRIR 양 귀. 측정 BRIR 모드가 필요합니다. 생성할 때의 전처리 설정을 사용합니다. 물리 공간 검증과는 다릅니다."):juce::String::fromUTF8("현재 출력 보정 측정 → 선택한 위치·스피커 → 전체 행렬. 독립 학습·홀드아웃 측정의 검증이 필요하며 실제 청취 수용은 별도입니다."),juce::dontSendNotification);description.setJustificationType(juce::Justification::topLeft);
    add.setButtonText(source?juce::String::fromUTF8("연결된 ORIR 사용"):juce::String::fromUTF8("측정 추가 · 2B…"));
    add.onClick=[this,source]{
        if(source){this->capture();return;}
        juce::PopupMenu menu;
        menu.addItem(1,juce::String::fromUTF8("현재 출력 보정 측정 추가"));
        menu.addSectionHeader(juce::String::fromUTF8("2B · 48 kHz / 1초 / 28채널 WAV"));
        menu.addSectionHeader(juce::String::fromUTF8("좌우 귀 3쌍 → Omni · 각 FL, FR, SUB1, SUB2 순서"));
        menu.addItem(2,"Bass Control + Omni");
        menu.addItem(3,juce::String::fromUTF8("Bass Control + Omni + 지원 서브 잔향 제어"));
        juce::Component::SafePointer<MimoDesigner> safe(this);
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&add),[safe](int id){
            if(!safe)return;
            if(id==1)safe->capture();
            else if(id==2||id==3)safe->chooseHybrid(id==3);
        });
    };
    reference.getProperties().set("mimo.fullCaption",reference.getButtonText());
    reference.setDescription(reference.getButtonText()+" "+reference.getTooltip());
    reference.setTooltip(reference.getDescription());
    add.getProperties().set("mimo.fullCaption",add.getButtonText());add.setTooltip(add.getButtonText());
    apply.getProperties().set("mimo.fullCaption",apply.getButtonText());
    reference.setToggleState((bool)recipe["reference_confirmed"],juce::dontSendNotification);reference.onClick=[this]
    {if((bool)reference.getProperties()["mimo.automaticSourceReference"]||(bool)reference.getProperties()["mimo.staleDigitalReference"])return;put(recipe,"reference_confirmed",reference.getToggleState());changed();};
    if(!mimo::validRecipe(recipe)||!recipe["measurement"].isObject())recipe=mimo::emptyRecipe(source);
    optionForm=std::make_unique<Form>();measurementForm=std::make_unique<Form>();curves=std::make_unique<Curves>();
    options.setViewedComponent(optionForm.get(),false);measurements.setViewedComponent(measurementForm.get(),false);options.setScrollBarsShown(true,false);measurements.setScrollBarsShown(true,false);
    auto* reviewViewport=new juce::Viewport;
    reviewViewport->setComponentID("mimo.review.viewport");reviewViewport->setScrollBarsShown(true,false);
    reviewPage.setComponentID("mimo.review.page");
    reviewViewport->setViewedComponent(&reviewPage,false);
    tabs.setOutline(0);tabs.addTab(juce::String::fromUTF8("1  측정"),ui::bodyColour(),&measurements,false);tabs.addTab(juce::String::fromUTF8("2  타깃 응답 · 설계"),ui::bodyColour(),&options,false);tabs.addTab(juce::String::fromUTF8("3  필터 검토 · 적용"),ui::bodyColour(),reviewViewport,true);
    ui::styleSingleLineTextEditor(report);report.setMultiLine(true);report.setReadOnly(true);report.setScrollbarsShown(false);
    report.setFont(juce::Font(juce::FontOptions(ui::bodyFontSize)));
    curveSelection.onChange=[this]{if(review["curves"].isArray()){const int i=curveSelection.getSelectedId()-1;if(juce::isPositiveAndBelow(i,review["curves"].getArray()->size())){curves->setCurve(review["curves"].getArray()->getReference(i),(double)review["settings"]["correction_low_hz"],.65*(double)review["settings"]["support_high_hz"]);}}};curveSelection.setScrollWheelEnabled(false);
    phaseDisplay.addItem(juce::String::fromUTF8("목표 대비 위상 오차"),1);phaseDisplay.addItem(juce::String::fromUTF8("랩 위상"),2);phaseDisplay.setSelectedId(1,juce::dontSendNotification);phaseDisplay.setScrollWheelEnabled(false);phaseDisplay.onChange=[this]{curves->setRelativePhase(phaseDisplay.getSelectedId()==1);};
    for(auto* c:std::initializer_list<juce::Component*>{&heading,&description,&status,&reference,&referenceStatus,&add,&generateButton,&stop,&apply,&tabs})addAndMakeVisible(*c);
    progress.setComponentID("mimo.progress");progress.setPercentageDisplay(false);progress.setTextToDisplay(juce::String::fromUTF8("진행 중 · 전체 진행률 미정"));addChildComponent(progress);
    tabs.onSelectionChanged=[this]{requestPreferredSizeUpdate();};
    heading.setTooltip(description.getText());
    apply.setDescription(description.getText());
    description.setVisible(false);
    for(auto* c:std::initializer_list<juce::Component*>{&report,&curveSelection,&phaseDisplay,curves.get()})reviewPage.addAndMakeVisible(*c);
    curves->setComponentID("mimo.curves");
    for(auto* b:{&add,&stop})ui::styleSecondaryButton(*b);ui::stylePrimaryButton(generateButton);ui::stylePrimaryButton(apply);
    generateButton.onClick=[this]{generate();};stop.onClick=[this]{cancel();};apply.onClick=[this]
    {if(!canApply()||!applyResult)return;applying=true;updateGenerateAvailability();apply.setEnabled(false);const auto generation=revision;juce::Component::SafePointer<MimoDesigner> safe(this);applyResult(juce::File(review["artifact"].toString()),review["sha256"].toString(),[safe,generation](bool ok,juce::String why){if(!safe)return;safe->applying=false;safe->updateGenerateAvailability();if(safe->revision!=generation)return;safe->status.setText(ok?juce::String::fromUTF8("필터를 전달했습니다. 준비될 때까지 기존 재생을 유지합니다. 실제 적용 완료는 공간·재생 상태에서 확인하세요."):juce::String::fromUTF8("적용 거부 · 이전 필터 유지: ")+why,juce::dontSendNotification);safe->apply.setEnabled(safe->canApply());});};
    auto settings=recipe["measurement"]["settings"];juce::String group;
    put(settings,"design_domain",source?"source":"physical");
    if(schema["fields"].isArray())for(const auto& spec:*schema["fields"].getArray())
    {
        const auto key=spec["key"].toString();
        if (!settings.hasProperty(key))
        {
            const bool physicalFirEdge = key=="direct_low_hz" && !source && settings["backend"].toString()=="fir";
            put(settings, key, physicalFirEdge ? juce::var(mimo::physicalFirDirectLowHz) : spec["default"]);
        }
        if(key=="design_domain"||(source&&(key=="max_row_gain_db"||key=="max_path_gain_db"||key=="max_helper_gain_db")))continue;
        if(group!=spec["group"].toString()){group=spec["group"].toString();optionForm->title(groupDisplay(source&&group=="Drive limits"?juce::String("Helper isolation"):group));}
        juce::StringArray choices;if(spec["choices"].isArray())for(const auto& c:*spec["choices"].getArray())choices.add(c.toString());
        optionForm->field(spec["label"].toString(),settings,key,spec["kind"].toString(),(double)spec["minimum"],(double)spec["maximum"],spec.hasProperty("display_scale")?(double)spec["display_scale"]:1,choices,[this,key,settings]()mutable
        {if(key=="backend")
         {const bool iir=settings["backend"].toString()=="iir";for(auto name:{"reference_delay_ms","new_runtime_latency_ms","helper_extra_ms"})
          {double value=0;if(!iir)for(const auto& spec:*schema["fields"].getArray())if(spec["key"].toString()==name)value=(double)spec["default"];put(settings,name,value);}
          for(auto& row:optionForm->rows)if(row->sync&&(row->key=="reference_delay_ms"||row->key=="new_runtime_latency_ms"||row->key=="helper_extra_ms"))row->sync();optionForm->realization(iir);
          status.setText(iir?juce::String::fromUTF8("IIR의 명시적 MIMO 지연·버퍼는 0입니다. 시간 설정을 0으로 되돌렸습니다. 오디오 장치 버퍼 설정과는 별개입니다."):juce::String::fromUTF8("FIR 시간 설정을 표준 샘플 예산으로 복원했습니다. 생성 전에 확인하세요."),juce::dontSendNotification);}
         changed();});
    }
    optionForm->realization(settings["backend"].toString()=="iir");
    status.setJustificationType(juce::Justification::topLeft);
    status.setText(error.isEmpty()?juce::String::fromUTF8("측정을 추가하고 시간 기준을 확인한 뒤 생성하세요. 기존 재생은 유지됩니다."):error,juce::dontSendNotification);generateButton.setEnabled(error.isEmpty());apply.setEnabled(false);stop.setEnabled(false);rebuildMeasurements();
    if(error.isEmpty()&&(bool)reference.getProperties()["mimo.automaticSourceReference"])status.setText(juce::String::fromUTF8("머리 중심 디지털 기준을 준비했습니다. 수동 확인 없이 생성해 응답을 검토하세요."),juce::dontSendNotification);
    else if(error.isEmpty()&&(bool)reference.getProperties()["mimo.staleDigitalReference"])status.setText(juce::String::fromUTF8("디지털 소스 기준이 변경되었습니다. 연결된 ORIR 사용으로 현재 원본을 다시 가져오세요."),juce::dontSendNotification);
    setSize(1280,820);restoreReview();
}
MimoDesigner::~MimoDesigner(){cancel();stopTimer();options.setViewedComponent(nullptr,false);measurements.setViewedComponent(nullptr,false);if(auto* view=dynamic_cast<juce::Viewport*>(tabs.getTabContentComponent(2)))view->setViewedComponent(nullptr,false);}
void MimoDesigner::cancel()
{
    endOperation();
    jobObserved = true; // Never consume a result that raced the cancel click.
    job.cancel();
    if (captureStop) captureStop->store (true);
    ++captureGeneration;
    capturing = false;
    if (job.status().running) startTimerHz (5);
    else stopTimer();
    stop.setEnabled (false);
    add.setEnabled (true);
    updateGenerateAvailability();
    status.setText (juce::String::fromUTF8 ("계산 취소됨 · 기존 필터 유지."), juce::dontSendNotification);
}
void MimoDesigner::changed(bool measurementChanged){++revision;if(measurementChanged)++measurementRevision;apply.setEnabled(false);updateGenerateAvailability();if(saveDraft)saveDraft(mimo::copy(recipe));if((bool)reference.getProperties()["mimo.staleDigitalReference"])status.setText(juce::String::fromUTF8("디지털 소스 기준이 변경되었습니다. 연결된 ORIR 사용으로 현재 원본을 다시 가져오세요. 체크 선택으로 복구되지 않습니다."),juce::dontSendNotification);else if(review.isObject())status.setText(juce::String::fromUTF8("설정 변경됨. 적용 전에 다시 생성하세요. 기존 재생은 유지됩니다."),juce::dontSendNotification);}
bool MimoDesigner::automaticSourceReference()
{
    if(automaticReferenceRevision!=measurementRevision)
    {
        automaticReference=mimo::hasAutomaticSourceReference(recipe);
        automaticReferenceRevision=measurementRevision;
    }
    return automaticReference;
}
void MimoDesigner::updateGenerateAvailability()
{
    const auto cells=recipe["measurement"]["measurements"];
    const bool automatic=automaticSourceReference(),source=recipe["domain"].toString()=="source";
    const bool stale=source&&recipe["measurement"]["timing_reference"].toString()=="source_virtual_head_centre_v1"&&!automatic;
    generateButton.setEnabled(schema["fields"].isArray()&&cells.isArray()&&cells.getArray()->size()>=2&&!capturing&&!applying&&!job.status().running&&!stale);
    reference.getProperties().set("mimo.automaticSourceReference",automatic);
    reference.getProperties().set("mimo.staleDigitalReference",stale);
    const int guard=(int)recipe["measurement"]["source_virtual_reference"]["common_guard_samples"];
    const bool hasMeasurements=cells.isArray()&&cells.getArray()->size()>=2;
    const bool confirmation=!automatic&&!stale&&hasMeasurements;
    const auto caption=automatic?juce::String::fromUTF8("디지털 소스 기준 · 머리 중심 · 앞 여백 ")+juce::String(guard)+juce::String::fromUTF8(" 샘플")
        :stale?juce::String::fromUTF8("디지털 소스 기준 변경됨 · 원본 다시 가져오기 필요")
        :!hasMeasurements?(source?juce::String::fromUTF8("소스 기준 · 연결된 ORIR을 가져오세요"):juce::String::fromUTF8("측정 기준 · 현재 출력 보정 측정을 추가하세요"))
        :source?juce::String::fromUTF8("소스 응답의 시간·레벨 기준 확인"):juce::String::fromUTF8("공통 측정 시간·레벨 기준 확인");
    const auto help=automatic?juce::String::fromUTF8("캡처된 BRIR 양 귀와 ORIR의 머리 중심 디지털 좌표를 자동 사용합니다. 공통 앞 여백 ")+juce::String(guard)
        +juce::String::fromUTF8(" 샘플. 원 응답의 상대 레벨·ITD를 유지하며 실제 측정 클록·SPL·마이크 위상 검증을 뜻하지 않습니다. 수동 확인은 필요 없고 생성할 때 원본과 결합 자료를 다시 검증합니다. 모델: ")
        +recipe["measurement"]["source_virtual_reference"]["model"].toString()
        :stale?juce::String::fromUTF8("도달 표식이나 원본 결합 자료가 자동 디지털 모델과 달라졌습니다. 연결된 ORIR 사용으로 현재 원본을 다시 가져오세요. 수동 체크로 변경된 모델을 확인 처리할 수 없습니다.")
        :source?juce::String::fromUTF8("현재 ORIR와 BRIR 양 귀의 도달 표식·상대 레벨을 소스 설계 기준으로 사용함을 확인합니다. 미확인 상태도 계산·검토는 가능하지만 적용은 차단됩니다. 확인은 파일을 정렬하거나 레벨을 바꾸는 작업이 아니며 물리 시간 측정을 대신하지 않습니다.")
        :juce::String::fromUTF8("선택한 측정의 공통 캡처 클록·레벨·직접음 도달 표식을 확인합니다. 확인과 각 위치의 시간 기준 검증이 모두 필요합니다. 미확인 결과는 계산·검토만 가능합니다.");
    const bool relayout=reference.getProperties()["mimo.fullCaption"].toString()!=caption;
    reference.getProperties().set("mimo.fullCaption",caption);reference.setButtonText(caption);reference.setDescription(caption+" "+help);reference.setTooltip(help);
    referenceStatus.setText(caption,juce::dontSendNotification);referenceStatus.setTooltip(help);
    reference.setVisible(confirmation);referenceStatus.setVisible(!confirmation);
    reference.setEnabled(true);
    if(reference.isEnabled())reference.setToggleState((bool)recipe["reference_confirmed"],juce::dontSendNotification);
    else reference.getToggleStateValue()=(bool)recipe["reference_confirmed"];
    reference.setEnabled(!automatic&&!stale);if(relayout){resized();requestPreferredSizeUpdate();}
}
bool MimoDesigner::canApply()const{return !capturing&&!applying&&!job.status().running&&review.isObject()&&(bool)review["eligible"]&&generatedRevision==revision&&generationKey==mimo::designKey(recipe)&&optionForm->matches()&&measurementForm->matches();}
void MimoDesigner::rebuildMeasurements()
{
    measurementForm->rows.clear();auto m=recipe["measurement"];const bool automatic=automaticSourceReference();
    measurementForm->title(juce::String::fromUTF8("측정 위치 | 학습·검증·홀드아웃과 목표 가중치"));
    if(m["positions"].isArray())for(auto p:*m["positions"].getArray())
    {const auto id=p["id"].toString();measurementForm->title(id+((bool)p["timing_eligible"]?(automatic?juce::String::fromUTF8(" | 디지털 소스 시간 원점 사용 가능"):juce::String::fromUTF8(" | 공통 시간 원점 사용 가능")):juce::String::fromUTF8(" | 시간 기준 미검증 · 진단 전용")));measurementForm->field("Include position",p,"enabled","bool",0,1,1,{},[this]{changed(true);});measurementForm->field("Position role",p,"split","enum",0,0,1,{"train","validation","holdout"},[this]{changed(true);});measurementForm->field("Position weight",p,"weight","number",.001,100,1,{},[this]{changed(true);});}
    const bool source=recipe["domain"].toString()=="source";
    measurementForm->title(source?juce::String::fromUTF8("측정 응답 경로 | 프로그램 입력"):juce::String::fromUTF8("스피커 | 구동 가능 대역과 프로그램 입력"));
    if(m["speakers"].isArray())for(auto s:*m["speakers"].getArray())
    {measurementForm->title(s["id"].toString());measurementForm->field(source?"Include measured path":"Include actuator",s,"enabled","bool",0,1,1,{},[this]{changed(true);});measurementForm->field("Also use as programme input (off = helper only)",s,"as_input","bool",0,1,1,{},[this]{changed(true);});if(!source){measurementForm->field("Usable lower edge (Hz)",s,"low_hz","number",0,20000,1,{},[this]{changed(true);});measurementForm->field("Usable upper edge (Hz)",s,"high_hz","number",1,24000,1,{},[this]{changed(true);});}}
    measurementForm->title(automatic?juce::String::fromUTF8("직접음 도달 | 디지털 앞 여백 ")+juce::String((int)m["source_virtual_reference"]["common_guard_samples"])+juce::String::fromUTF8("샘플을 포함한 보존 좌표")
        :juce::String::fromUTF8("직접음 도달 | 공통 64샘플 보호 구간을 포함한 보존 응답의 샘플 위치"));
    if(m["measurements"].isArray())for(auto c:*m["measurements"].getArray())
    {const auto name=c["position"].toString()+" / "+c["speaker"].toString();measurementForm->field(name+juce::String::fromUTF8(" | 직접음 도달"),c,"arrival_sample","number",32,524286,1,{},[this]{changed(true);});measurementForm->field(name+juce::String::fromUTF8(" | 직접음 구간 끝"),c,"direct_end_sample","integer",33,524288,1,{},[this]{changed(true);});}
    updateGenerateAvailability();resized();
}
void MimoDesigner::chooseHybrid(bool active)
{
    if(capturing||applying||job.status().running)return;
    hybridChooser=std::make_unique<juce::FileChooser>(juce::String::fromUTF8("2B · 28채널 측정 IR"),juce::File(),"*.wav");
    juce::Component::SafePointer<MimoDesigner> safe(this);
    hybridChooser->launchAsync(juce::FileBrowserComponent::openMode|juce::FileBrowserComponent::canSelectFiles,
      [safe,active](const auto& picker){
        auto file=picker.getResult();
        if(!safe||!file.existsAsFile())return;
        juce::PopupMenu confirm;
        confirm.addSectionHeader(juce::String::fromUTF8("2B 전용 · 기존 설계 옵션은 사용하지 않습니다."));
        confirm.addItem(1,juce::String::fromUTF8("공통 시간·레벨과 채널 순서를 확인했습니다 · 계산"));
        confirm.addItem(2,juce::String::fromUTF8("취소"));
        confirm.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&safe->add),
            [safe,file,active](int id){if(safe&&id==1)safe->startHybrid(file,active);});
      });
}

void MimoDesigner::startHybrid(const juce::File& file,bool active)
{
    if(capturing||applying||job.status().running)return;
    stopTimer();
    capturing=true;
    beginOperation(juce::String::fromUTF8("2B 측정 분석 및 좌석별 필터 검증 중"));
    captureStop=std::make_shared<std::atomic<bool>>(false);
    const auto token=captureStop;
    const auto generation=++captureGeneration;
    const auto edit=revision;
    const auto directory=managedDirectory.getChildFile("jobs").getChildFile(juce::Uuid().toString());
    add.setEnabled(false);
    stop.setEnabled(true);
    apply.setEnabled(false);
    updateGenerateAvailability();
    juce::Component::SafePointer<MimoDesigner> safe(this);
    juce::Thread::launch([safe,token,generation,edit,directory,file,active]{
        juce::var result;
        juce::String error;
        try {result=room::designHybrid(file,directory,active);}
        catch(const std::exception& e){error=e.what();}
        catch(...){error="2B measurement failed.";}
        juce::MessageManager::callAsync([safe,token,generation,edit,result,error,active]{
            if(!safe||token->load()||generation!=safe->captureGeneration)return;
            auto& editor=*safe.getComponent();
            editor.capturing=false;
            editor.endOperation();
            editor.add.setEnabled(true);
            editor.stop.setEnabled(false);
            editor.updateGenerateAvailability();
            if(editor.revision!=edit||error.isNotEmpty()){
                editor.status.setText(error.isNotEmpty()?error:juce::String::fromUTF8("설정 변경으로 취소됨"),juce::dontSendNotification);
                return;
            }
            editor.generatedRevision=edit;
            editor.generationKey=mimo::designKey(editor.recipe);
            editor.review=result;
            editor.curveSelection.clear(juce::dontSendNotification);
            editor.curves->setVisible(false);
            editor.phaseDisplay.setVisible(false);
            editor.curveSelection.setVisible(false);
            const auto summary=juce::String(active?"2B Bass + Omni + ART":"2B Bass + Omni")
                +" / "+result["crossover_hz"].toString()+" Hz / Omni ERB "
                +juce::String((double)result["omni_before"],2)+" -> "+juce::String((double)result["omni_after"],2)
                +" dB / pre "+juce::String((double)result["pre_db"],1)+" dB";
            editor.status.setText(summary,juce::dontSendNotification);
            editor.report.setText(summary+juce::String::fromUTF8("\nFL / FR → FL / FR / SUB1 / SUB2\n두 SUB는 보정 전용입니다. 별도 LFE 입력은 대체됩니다.\nSUB2 지연(샘플) ")
                +result["path_delays_samples"][7].toString()+" / "+juce::String(100*(double)result["sub2_fraction"],0)
                +"% / "+result["sub2_sign"].toString()+juce::String::fromUTF8("\n물리 출력은 실측 검증이 필요합니다."),false);
            editor.tabs.setCurrentTabIndex(2);
            editor.resized();
            editor.apply.setEnabled(editor.canApply());
        });
    });
}

void MimoDesigner::capture()
{
    if(capturing||applying||!captureFactory)return;auto work=captureFactory();if(!work)return;
    job.cancel();stopTimer();capturing=true;beginOperation("Preparing measurement snapshot");startTimerHz(5);captureStop=std::make_shared<std::atomic<bool>>(false);const auto token=captureStop;const auto generation=++captureGeneration;const auto capturedRevision=revision;const auto captureRoot=managedDirectory.getChildFile("measurements");
    add.setEnabled(false);stop.setEnabled(true);apply.setEnabled(false);status.setText(juce::String::fromUTF8("변경되지 않는 전체 응답 측정 스냅샷 읽는 중..."),juce::dontSendNotification);juce::Component::SafePointer<MimoDesigner> safe(this);
    juce::Thread::launch([safe,token,generation,capturedRevision,captureRoot,work=std::move(work)]
    {const auto directory=captureRoot.getChildFile(juce::Uuid().toString());const auto result=work(directory,[token]{return token->load();});juce::MessageManager::callAsync([safe,token,generation,capturedRevision,result]{if(!safe||token->load()||generation!=safe->captureGeneration)return;safe->capturing=false;safe->stopTimer();safe->endOperation();safe->add.setEnabled(true);safe->stop.setEnabled(false);safe->updateGenerateAvailability();if(safe->revision!=capturedRevision){safe->status.setText(juce::String::fromUTF8("측정 스냅샷 제외: 읽는 동안 설정이 변경되었습니다."),juce::dontSendNotification);return;}if(!result){safe->status.setText(result.error,juce::dontSendNotification);return;}auto next=mimo::copy(safe->recipe);auto merged=mimo::mergeCaptures(safe->recipe["measurement"],result.measurement);
        // Native option editors keep this one GUI-owned settings object. Job
        // and Project snapshots still take independent deep clones.
        put(merged,"settings",safe->recipe["measurement"]["settings"]);put(next,"measurement",merged);if(!mimo::validRecipe(next)){safe->status.setText("Measurement identity or capacity is invalid (32 positions, 24 speakers, 768 paths). Previous design retained.",juce::dontSendNotification);return;}safe->recipe=std::move(next);put(safe->recipe,"reference_confirmed",false);safe->reference.setToggleState(false,juce::dontSendNotification);safe->changed(true);safe->rebuildMeasurements();safe->status.setText((bool)safe->reference.getProperties()["mimo.automaticSourceReference"]?juce::String::fromUTF8("디지털 머리 중심 기준을 준비했습니다. 수동 확인 없이 생성할 수 있습니다. 실제 물리 기준 검증과는 별개입니다."):juce::String::fromUTF8("스냅샷 추가됨. 생성 전에 공통 타이밍·레벨·직접음 표식을 확인하세요."),juce::dontSendNotification);});});
}
void MimoDesigner::generate()
{if(capturing||applying)return;optionForm->flush();measurementForm->flush();generatedRevision=revision;generationKey=mimo::designKey(recipe);review=juce::var{};apply.setEnabled(false);beginOperation("Preparing measurement snapshot");job.start(recipe,runtime,managedDirectory.getChildFile("jobs"));updateGenerateAvailability();jobObserved=false;stop.setEnabled(true);startTimerHz(5);}
void MimoDesigner::beginOperation(const juce::String& stage)
{operationStartedMs=juce::Time::getMillisecondCounterHiRes();lastReportedIteration=-1;operationIterationLimit=(int)recipe["measurement"]["settings"]["iterations"];operationStage.clear();operationProgress=-1;progress.setVisible(true);updateOperationProgress(stage);resized();requestPreferredSizeUpdate();}
void MimoDesigner::endOperation()
{operationProgress=0;progress.setVisible(false);operationStartedMs=0;resized();requestPreferredSizeUpdate();}
void MimoDesigner::updateOperationProgress(const juce::String& raw)
{
    if(raw.startsWith("Solving matrix: ")&&raw.length()<65536)
    {
        const auto value=juce::JSON::parse(raw.fromFirstOccurrenceOf("{",true,false));
        const auto iteration=value["iteration"];
        if((iteration.isInt()||iteration.isInt64()||iteration.isDouble())&&std::isfinite((double)iteration)
            &&(double)iteration>=1&&(double)iteration<=1000000&&std::floor((double)iteration)==(double)iteration)lastReportedIteration=(int)iteration;
        operationStage=juce::String::fromUTF8("행렬 해법 계산 중");
    }
    else if(raw=="Solving complete matrix")operationStage=juce::String::fromUTF8("전체 행렬 준비·해법 계산 중");
    else if(raw=="Validating final exported coefficients")operationStage=juce::String::fromUTF8("최종 내보내기 계수 검증 중");
    else operationStage=statusDisplay(raw);
    auto text=operationStage;
    if(lastReportedIteration>0)
    {
        text+=juce::String::fromUTF8(" | 보고된 반복 ")+juce::String(lastReportedIteration);
        const int limit=operationIterationLimit;
        if(limit>0)text+=juce::String::fromUTF8(" / 최대 ")+juce::String(limit);
    }
    text+=juce::String::fromUTF8(" | 경과 ")+juce::String(std::max(0.,(juce::Time::getMillisecondCounterHiRes()-operationStartedMs)*.001),1)+juce::String::fromUTF8("초");
    status.setText(text,juce::dontSendNotification);status.setTooltip(text);operationProgress=-1;
    resized();requestPreferredSizeUpdate();
}
void MimoDesigner::timerCallback()
{
    if(capturing){updateOperationProgress("Preparing measurement snapshot");return;}
    const auto state=job.status();
    if (jobObserved)
    {
        if (! state.running) { stopTimer(); updateGenerateAvailability(); }
        return;
    }
    if(state.running){updateOperationProgress(state.detail);return;}
    stopTimer();endOperation();status.setText(statusDisplay(state.detail),juce::dontSendNotification);stop.setEnabled(false);updateGenerateAvailability();
    if(state.complete&&!jobObserved){jobObserved=true;reviewResult(state.review);}
    resized();
}
void MimoDesigner::reviewResult(const juce::var& result)
{
    const auto previousRecipe=mimo::fingerprint(recipe);
    curves->setVisible(true);
    phaseDisplay.setVisible(true);
    curveSelection.setVisible(true);
    review=mimo::copy(result);curveSelection.clear(juce::dontSendNotification);int i=1;
    if(review["curves"].isArray())for(const auto& c:*review["curves"].getArray())curveSelection.addItem(c["position"].toString()+" / "+c["input"].toString(),i++);
    curveSelection.setSelectedId(1,juce::sendNotificationSync);
    const bool source=recipe["domain"].toString()=="source";
    juce::String text=(bool)review["eligible"]?juce::String::fromUTF8("필터 검증 통과\n\n"):juce::String::fromUTF8("필터 적용 보류\n\n");
    text+=juce::String::fromUTF8("보정 평가 대역  ")+juce::String((double)review["settings"]["correction_low_hz"],1)
        +juce::String::fromUTF8("–")+juce::String(.65*(double)review["settings"]["support_high_hz"],1)+" Hz\n";
    juce::StringArray reasons;juce::String blockers,passed,notes;
    const auto metric=[&](const char* key,const char* limitKey,const juce::String& label,const juce::String& unit,int precision)
    {
        const auto value=review[key],limit=review["settings"][limitKey];
        const auto numeric=[](const juce::var& v){return (v.isInt()||v.isInt64()||v.isDouble())&&std::isfinite((double)v);};
        if(!numeric(value)||!numeric(limit))return label+juce::String::fromUTF8(" · 측정값 또는 한도 미기록\n");
        if((double)value>(double)limit)
            reasons.add(label+" "+juce::String((double)value,precision)+unit+" > "+juce::String((double)limit,precision)+unit);
        return juce::String::fromUTF8((double)value<=(double)limit?"통과  ":"미통과  ")+label+" "+juce::String((double)value,precision)+unit
            +((double)value<=(double)limit?" <= ":" > ")+juce::String::fromUTF8("한도 ")+juce::String((double)limit,precision)+unit+"\n";
    };
    for(const auto& line:{metric("magnitude_rms_db","max_magnitude_rms_db",juce::String::fromUTF8("크기 RMS")," dB",3),
                         metric("phase_rms_deg","max_phase_rms_deg",juce::String::fromUTF8("위상 RMS"),juce::String::fromUTF8(" 도"),2)})
        if(line.startsWith(juce::String::fromUTF8("미통과")))blockers+=line;else if(line.startsWith(juce::String::fromUTF8("통과")))passed+=line;else notes+=line;
    if(review.hasProperty("timing_qualified"))
    {
        if((bool)review["timing_qualified"])passed+=(bool)reference.getProperties()["mimo.automaticSourceReference"]
            ?juce::String::fromUTF8("디지털 소스 시간 기준: 머리 중심 자동 좌표\n"):juce::String::fromUTF8("설계 시간 기준: 확인됨\n");
        else blockers+=juce::String::fromUTF8("설계 시간 기준: 미확인 · 적용 차단\n")
            +((bool)reference.getProperties()["mimo.automaticSourceReference"]?juce::String::fromUTF8("자동 좌표와 별개로 선택한 각 위치의 시간 검증 상태를 확인하세요. ")
                :juce::String::fromUTF8("기준 선언과 각 위치의 시간 검증을 각각 확인하세요. "))
            +juce::String::fromUTF8("체크 선택만으로 미기록 클록·직접음·레벨 근거가 생기지는 않습니다.\n");
    }
    const bool metricFailed=!reasons.isEmpty();
    if(auto* gates=review["gates"].getDynamicObject())
    {
        for(const auto& gate:gates->getProperties())
        {
            const auto key=gate.name.toString();
            const auto label=source&&key=="realized_drive_grid"?juce::String::fromUTF8("보조 경로 저지 대역 구현"):gateLabel(key);
            const bool applicable=!(source&&key=="measured_multipoint_qualification");
            const bool gatePassed=(bool)gate.value;
            if(applicable&&!gatePassed&&!(key=="acoustic_target"&&metricFailed))
            {
                reasons.add(label);
                blockers+=juce::String::fromUTF8("미통과  ")+label+"\n";
            }
            else if(applicable&&gatePassed)passed+=juce::String::fromUTF8("통과  ")+label+"\n";
            else if(!applicable&&!gatePassed)notes+=juce::String::fromUTF8("물리 다중 위치 자격은 소스 전용 적용 조건과 별개입니다.\n");
        }
    }
    if(source)
        notes+=juce::String::fromUTF8("소스 전용 · 물리 출력 보정에 설치할 수 없습니다.\n필터 기준 지연  ")
            +juce::String((double)review["settings"]["reference_delay_ms"],2)+" ms\n";
    else
        notes+=juce::String::fromUTF8("최대 출력 행 게인  ")+juce::String((double)review["maximum_row_gain_db"],2)
            +juce::String::fromUTF8(" dB\n추가 지연  ")+juce::String((double)review["added_delay_ms"],2)+" ms\n";
    if((bool)reference.getProperties()["mimo.automaticSourceReference"])
        notes+=juce::String::fromUTF8("머리 중심 정수 샘플 좌표 · 공통 앞 여백 ")
            +juce::String((int)recipe["measurement"]["source_virtual_reference"]["common_guard_samples"])
            +juce::String::fromUTF8(" 샘플. 수동 확인 불필요. 실제 측정 클록·SPL·마이크 위상의 검증은 별개입니다.\n");
    if(review["warnings"].isArray())for(const auto& warning:*review["warnings"].getArray())
    {
        const auto raw=warning.toString();
        if(source&&(raw.startsWith("Unqualified timing:")||raw.startsWith("Paired virtual alignment:")))
        {
            notes+=juce::String::fromUTF8("물리 설치에 대한 별도 경고 · 원 측정의 전파 시간 미검증\n");
            continue;
        }
        notes+=warningText(raw)+"\n";
    }
    if(blockers.isNotEmpty())text+=juce::String::fromUTF8("\n먼저 해결할 적용 조건\n")+blockers;
    else if(!(bool)review["eligible"])text+=juce::String::fromUTF8("\n적용 자격 미통과 · 현재 검토의 기준·필터 자격 보고를 확인하세요.\n");
    if(passed.isNotEmpty())text+=juce::String::fromUTF8("\n통과한 검증\n")+passed;
    if(notes.isNotEmpty())text+=juce::String::fromUTF8("\n별도 검증·참고\n")+notes;
    report.setText(text,false);requestPreferredSizeUpdate();put(recipe,"candidate_file",review["artifact"]);put(recipe,"review_file",review["review_file"]);put(recipe,"candidate_key",generationKey);if(saveDraft&&previousRecipe!=mimo::fingerprint(recipe))saveDraft(mimo::copy(recipe));apply.setEnabled(canApply());
    juce::String outcome;
    if(generatedRevision!=revision||generationKey!=mimo::designKey(recipe))
        outcome=juce::String::fromUTF8("설정이 변경되었습니다. 현재 설정으로 다시 생성하세요.");
    else if((bool)review["eligible"])
        outcome=juce::String::fromUTF8("생성 검증 완료 · 필터 적용 가능");
    else
    {
        if(review.hasProperty("timing_qualified")&&!(bool)review["timing_qualified"])
            reasons.add(juce::String::fromUTF8("시간 기준 미확인"));
        outcome=juce::String::fromUTF8("필터 적용 보류 · ")+(reasons.isEmpty()?juce::String::fromUTF8("계수 검증 미통과"):reasons.joinIntoString(" / "));
    }
    status.setText(outcome,juce::dontSendNotification);
    status.setTooltip(outcome);
}
void MimoDesigner::restoreReview()
{
    if(!recipe["candidate_key"].isString()||recipe["review_file"].toString().isEmpty()||recipe["candidate_file"].toString().isEmpty())return;
    const auto snapshot=mimo::copy(recipe);const auto token=++captureGeneration;const juce::Component::SafePointer<MimoDesigner> safe(this);
    status.setText(juce::String::fromUTF8("저장된 계수 검토 읽는 중..."),juce::dontSendNotification);
    juce::Thread::launch([safe,snapshot,token]
    {
        const juce::File file(snapshot["review_file"].toString()),candidate(snapshot["candidate_file"].toString());juce::var result;
        if(file.existsAsFile()&&file.getSize()<=16ll*1024*1024&&candidate.existsAsFile()&&candidate.getSize()<=129ll*1024*1024)
        {result=juce::JSON::parse(file);if(!result.isObject()||!result["curves"].isArray()||!result["eligible"].isBool()||juce::SHA256(candidate).toHexString()!=result["sha256"].toString())result=juce::var{};}
        juce::MessageManager::callAsync([safe,result,snapshot,token]()mutable
        {
            if(!safe||safe->revision!=0||safe->captureGeneration!=token||safe->capturing||safe->job.status().running)return;
            if(!result.isObject()){safe->status.setText(juce::String::fromUTF8("저장된 검토가 없거나 변경되었습니다. 다시 생성하세요. 적용된 필터는 유지됩니다."),juce::dontSendNotification);return;}
            result.getDynamicObject()->setProperty("artifact",snapshot["candidate_file"]);result.getDynamicObject()->setProperty("review_file",snapshot["review_file"]);
            safe->generationKey=snapshot["candidate_key"].toString();safe->generatedRevision=safe->revision;safe->reviewResult(result);
        });
    });
}
void MimoDesigner::setEmbeddedMode(bool value)
{
    if(embedded==value)return;embedded=value;
    measurements.setScrollBarsShown(!embedded,false);options.setScrollBarsShown(!embedded,false);
    if(auto* view=dynamic_cast<juce::Viewport*>(tabs.getTabContentComponent(2)))view->setScrollBarsShown(!embedded,false);
    report.setScrollbarsShown(false);resized();requestPreferredSizeUpdate();
}
int MimoDesigner::reviewContentHeight(int width) const
{
    const int contentWidth=std::max(100,width-16);
    const int selectors=contentWidth>=760?34:74;
    const bool wide=!embedded&&contentWidth>=1150;
    const int reportWidth=wide?juce::jlimit(400,600,contentWidth/3):contentWidth;
    const int graphWidth=wide?contentWidth-reportWidth:contentWidth;
    const int text=std::max(180,(int)std::ceil(ui::calculateTextHeight(report.getText(),(float)std::max(1,reportWidth-32),report.getFont()))+28);
    const int graph=curves->preferredHeight(graphWidth);
    return 16+selectors+8+(wide?std::max(graph,text):graph+8+text);
}
int MimoDesigner::getPreferredContentHeight(int width) const
{
    const int inner=std::max(100,width-36);
    const auto labelHeight=[&](const juce::Label& label,int minimum)
    {const auto border=label.getBorderSize();return std::max(minimum,(int)std::ceil(ui::calculateTextHeight(label.getText(),(float)std::max(1,inner-border.getLeftAndRight()),label.getFont()))+border.getTopAndBottom()+6);};
    const auto referenceHeight=[&](int w)
    {return std::max(38,(int)std::ceil(ui::calculateTextHeight(reference.getProperties()["mimo.fullCaption"].toString(),(float)std::max(1,w-31),juce::Font(juce::FontOptions(ui::bodyFontSize))))+8);};
    const int referenceRows=inner>=900?referenceHeight(inner-270):36+6+referenceHeight(inner);
    const int content=tabs.getCurrentTabIndex()==0?measurementForm->preferredHeight(std::max(100,inner-4))
        :tabs.getCurrentTabIndex()==1?optionForm->preferredHeight(std::max(100,inner-4)):reviewContentHeight(std::max(100,inner-4));
    const bool stacked=inner<620;
    return 36+labelHeight(heading,34)+referenceRows+8+tabs.getTabBarDepth()+content+8
        +labelHeight(status,stacked?72:48)+8+(progress.isVisible()?24:0)+(stacked?124:36);
}
void MimoDesigner::requestPreferredSizeUpdate()
{
    if(!preferredContentSizeChanged||getWidth()<=0)return;
    const int wanted=getPreferredContentHeight(getWidth());if(wanted==lastPreferredHeight)return;lastPreferredHeight=wanted;
    if(sizeUpdatePending)return;sizeUpdatePending=true;
    const juce::Component::SafePointer<MimoDesigner> safe(this);
    juce::MessageManager::callAsync([safe]
    {if(!safe)return;safe->sizeUpdatePending=false;const auto callback=safe->preferredContentSizeChanged;if(callback)callback();});
}
void MimoDesigner::paint(juce::Graphics& g){g.fillAll(ui::bodyColour());}
void MimoDesigner::resized()
{
    const bool compact=!embedded&&getHeight()<480;
    const bool inWorkbench=ui::usesCanonicalNavigation(*this);
    auto a=getLocalBounds().reduced(inWorkbench?0:compact?8:18);
    heading.setBorderSize(juce::BorderSize<int>(0,inWorkbench?0:5,0,5));
    heading.setFont(juce::FontOptions(inWorkbench?17.f:24.f,juce::Font::bold));
    reference.setButtonText(compact?((bool)reference.getProperties()["mimo.automaticSourceReference"]?juce::String::fromUTF8("디지털 소스 기준 · 자동")
        :(bool)reference.getProperties()["mimo.staleDigitalReference"]?juce::String::fromUTF8("디지털 기준 재캡처 필요"):juce::String::fromUTF8("시간·레벨 기준 확인"))
        :reference.getProperties()["mimo.fullCaption"].toString());
    add.setButtonText(compact&&recipe["domain"].toString()!="source"?juce::String::fromUTF8("측정 추가")
        :add.getProperties()["mimo.fullCaption"].toString());
    apply.setButtonText(compact?juce::String::fromUTF8("필터 적용")
        :apply.getProperties()["mimo.fullCaption"].toString());
    const auto labelHeight=[](const juce::Label& label,int width,int minimum)
    {
        const auto border=label.getBorderSize();
        return std::max(minimum,(int)std::ceil(ui::calculateTextHeight(label.getText(),
            (float)std::max(1,width-border.getLeftAndRight()),label.getFont()))+border.getTopAndBottom()+6);
    };
    heading.setBounds(a.removeFromTop(labelHeight(heading,a.getWidth(),34)));
    const auto referenceHeight=[&](int width)
    {
        return std::max(38,(int)std::ceil(ui::calculateTextHeight(reference.getButtonText(),
            (float)std::max(1,width-31),juce::Font(juce::FontOptions(ui::bodyFontSize))))+8);
    };
    if(compact)
    {
        auto row=a.removeFromTop(36);
        add.setBounds(row.removeFromLeft(std::min(180,row.getWidth()/2)));row.removeFromLeft(8);reference.setBounds(row);
    }
    else if(a.getWidth()>=900)
    {
        auto row=a.removeFromTop(referenceHeight(a.getWidth()-270));
        add.setBounds(row.removeFromLeft(250).withHeight(36));row.removeFromLeft(12);reference.setBounds(row);
    }
    else
    {
        add.setBounds(a.removeFromTop(36).removeFromLeft(std::min(250,a.getWidth())));a.removeFromTop(6);
        reference.setBounds(a.removeFromTop(referenceHeight(a.getWidth())));
    }
    referenceStatus.setBounds(reference.getBounds());
    a.removeFromTop(compact?4:8);
    const bool stackedActions=!compact&&a.getWidth()<620;
    // Reserve readable space when later worker status messages become longer.
    const int statusHeight=compact?40:labelHeight(status,a.getWidth(),stackedActions?72:48);
    const int actionHeight=stackedActions?124:36;
    const int footerGap=compact?4:8;
    auto footer=a.removeFromBottom(statusHeight+footerGap+actionHeight+(progress.isVisible()?24:0));
    status.setBounds(footer.removeFromTop(statusHeight));footer.removeFromTop(footerGap);
    progress.setBounds(progress.isVisible()?footer.removeFromTop(20):juce::Rectangle<int>{});if(progress.isVisible())footer.removeFromTop(4);
    if(stackedActions)
    {
        generateButton.setBounds(footer.removeFromTop(36));footer.removeFromTop(8);
        stop.setBounds(footer.removeFromTop(36));footer.removeFromTop(8);apply.setBounds(footer.removeFromTop(36));
    }
    else
    {
        const int buttonWidth=(footer.getWidth()-16)/3;
        generateButton.setBounds(footer.removeFromLeft(buttonWidth));footer.removeFromLeft(8);
        stop.setBounds(footer.removeFromLeft(buttonWidth));footer.removeFromLeft(8);apply.setBounds(footer);
    }
    a.removeFromBottom(compact?4:8);tabs.setBounds(a);
    const auto page=tabs.getLocalBounds().withTrimmedTop(tabs.getTabBarDepth());for(auto* p:std::initializer_list<juce::Component*>{&measurements,&options})p->setBounds(page);
    if(auto* view=dynamic_cast<juce::Viewport*>(tabs.getTabContentComponent(2)))
    {
        const auto position=view->getViewPosition();
        view->setBounds(page);
        const int width=std::max(100,view->getWidth()-(embedded?0:view->getScrollBarThickness())-4);
        reviewPage.setSize(width,std::max(reviewContentHeight(width),view->getHeight()));
        view->setViewPosition(position);
    }
    for(auto pair:{std::make_pair(&measurements,measurementForm.get()),std::make_pair(&options,optionForm.get())})
    {
        const auto position=pair.first->getViewPosition();
        const int width=std::max(100,pair.first->getWidth()-(embedded?0:pair.first->getScrollBarThickness())-4);
        pair.second->setSize(width,pair.second->preferredHeight(width));
        // A recapture can replace every row without changing the form extent.
        // setSize then emits no resized(), but the new children need bounds.
        // Form's size/revision guard makes this a no-op for unchanged rows.
        pair.second->resized();pair.first->setViewPosition(position);
    }
    auto b=reviewPage.getLocalBounds().reduced(8);
    if(b.getWidth()>=760)
    {
        auto selector=b.removeFromTop(34);phaseDisplay.setBounds(selector.removeFromRight(280));selector.removeFromRight(12);curveSelection.setBounds(selector);
    }
    else
    {
        curveSelection.setBounds(b.removeFromTop(34));b.removeFromTop(6);phaseDisplay.setBounds(b.removeFromTop(34));
    }
    b.removeFromTop(8);const bool wide=b.getWidth()>=1150;
    if(review["origin_kind"].toString()=="hybrid_room"){report.setBounds(b.reduced(8));return;}
    if(!embedded&&wide){report.setBounds(b.removeFromRight(juce::jlimit(400,600,b.getWidth()/3)).reduced(4));curves->setBounds(b.reduced(4));}
    else{curves->setBounds(b.removeFromTop(curves->preferredHeight(b.getWidth())).reduced(4));b.removeFromTop(8);report.setBounds(b.reduced(4));}
    requestPreferredSizeUpdate();
}

}
