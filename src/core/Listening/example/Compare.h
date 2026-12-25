#pragma once
#include "Wave.h"
#include <array>
#include <functional>

namespace audition
{
using namespace sparc::listening;

// Interleaved PCM16 for a self-contained local comparison. No filenames,
// metadata, remote resources or original measurement files are embedded.
inline std::string encode(const Audio& audio, double gain)
{
    constexpr char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string result;
    unsigned bits = 0, used = 0;
    for (std::size_t i = 0; i < audio[0].size(); ++i)
        for (const auto& channel : audio)
        {
            const auto q = std::uint16_t(std::lround(32767. * gain * channel[i]));
            bits = (bits << 16) | q;
            used += 16;
            while (used >= 6)
            {
                used -= 6;
                result += alphabet[(bits >> used) & 63];
            }
        }
    if (used) result += alphabet[(bits << (6 - used)) & 63];
    while (result.size() % 4) result += '=';
    return result;
}

inline void write(const std::filesystem::path& path, std::array<Audio,4> tracks, unsigned rate)
{
    for (const auto& audio : tracks)
        wave::check(audio.size()==2 && !audio[0].empty() && audio[0].size()==audio[1].size(),
                    "Expected stereo comparison tracks");
    double energy[4]{}, peak[4]{}, gain[4]{};
    std::size_t frames = 0;
    for (const auto& audio : tracks) frames = std::max(frames, audio[0].size());
    for (int k = 0; k < 4; ++k)
        for (auto& channel : tracks[k])
        {
            channel.resize(frames);
            for (double x : channel)
            {
                energy[k] += x*x;
                peak[k] = std::max(peak[k], std::abs(x));
            }
        }
    // Equal total RMS at the quietest track, then common peak headroom.
    double scale = 1.;
    const double low = *std::min_element(energy, energy + 4);
    for (int k = 0; k < 4; ++k)
    {
        gain[k] = low > 0 ? std::sqrt(low / energy[k]) : 1.;
        if (peak[k] * gain[k] > .8) scale = std::min(scale, .8 / (peak[k] * gain[k]));
    }
    wave::OutputFile file(path);
    const auto emit = [&](const std::string& x)
    {
        wave::check(std::fwrite(x.data(), 1, x.size(), file.get()) == x.size(), "Comparison write failed");
    };
    emit(R"HTML(<!doctype html>
<html lang="ko"><meta charset="utf-8"><meta name="viewport" content="width=device-width, initial-scale=1">
<title>SPARC DSP · 청취 비교</title>
<style>
*{box-sizing:border-box}body{margin:0;background:#12151b;color:#f0f5fa;font:16px system-ui,sans-serif}
main{width:min(92%,704px);margin:7vh auto}header{display:flex;justify-content:space-between;color:#89dfc3;font:600 12px monospace;letter-spacing:.1em}
h1{font-size:clamp(24px,5vw,36px);margin:34px 0 8px}p{line-height:1.65;color:#bac3d1;font-size:14px}
section{display:grid;grid-template-columns:1fr 1fr;gap:10px;margin:26px 0}
button{background:#202630;border:1px solid #384351;border-radius:13px;color:inherit;padding:18px 14px;font:600 16px system-ui;cursor:pointer;text-align:left}
button[aria-pressed=true]{background:#203733;border-color:#85e4c4;color:#a4f7d9}
small{display:block;font:13px system-ui;color:#b9c4d0;margin-top:8px}
button:hover{border-color:#b8c7d8}footer{display:flex;align-items:center;gap:14px}
#play{background:#92e6c7;color:#101a16;text-align:center;min-width:86px;padding:12px}
input{accent-color:#92e6c7;min-width:32px;flex:1}output{font:13px monospace}
#state{padding-top:12px;color:#9ae9d2}aside{margin-top:24px;border-top:1px solid #39404c}
</style>
<main>
<header><span>SPARC DSP</span><span>HEADPHONE PREVIEW</span></header>
<h1>같은 구간에서 바꿔 듣기</h1>
<p>먼저 헤드폰 음량을 낮추세요. 재생 중 버튼이나 숫자 키를 누르면 같은 시점에서 35 ms 동안 소리가 교차합니다.</p>
<section>
<button aria-pressed="true">1　원본 배치<small>전면 두 스피커</small></button>
<button aria-pressed="false">2　원본 + 공간<small>전면 배치에 초기 반사 추가</small></button>
<button aria-pressed="false">3　업믹싱<small>중앙과 좌우 측면으로 재배치</small></button>
<button aria-pressed="false">4　업믹싱 + 공간<small>5채널 배치에 초기 반사 추가</small></button>
</section>
<footer><button id="play">재생</button><input type="range" id="seek" aria-label="재생 위치" min="0" max="1" step=".001" value="0"><output></output></footer>
<p id="state" role="status">준비 완료</p>
<aside><p>합성 스피커 응답으로 양귀 시간차와 반대쪽 귀의 감쇠를 모사했습니다. 네 결과의 전체 RMS를 맞췄습니다. 실제 측정 응답과 XTC는 적용하지 않았습니다.</p>
<p>이 파일에는 비교 음원이 포함됩니다. 브라우저에서 로컬로 재생됩니다.</p></aside>
</main>
<script>
)HTML");
    emit("const rate=" + std::to_string(rate) + ", frames=" + std::to_string(frames) + ", data=[\n");
    for (int k = 0; k < 4; ++k)
        emit("'" + encode(tracks[k],scale * gain[k]) + "',\n");
    emit(R"HTML(];
const buttons=[...document.querySelectorAll('section button')], play=document.querySelector('#play'),
      seek=document.querySelector('#seek'), time=document.querySelector('output'), statusLine=document.querySelector('#state');
let ctx, buffers=[], nodes=[], gains=[], picked=0, offset=0, began=0, running=false;
const lengthSec=frames/rate;
function select(k){
  if(k===picked)return;
  picked=k;
  buttons.forEach((b,i)=>b.setAttribute('aria-pressed',String(i===k)));
  if(!running)return;
  const now=ctx.currentTime;
  gains.forEach((g,i)=>{
    const p=g.gain;
    // Set the start point explicitly. Holding adds none while no fade runs, and the ramp would jump.
    const value=p.value;p.cancelScheduledValues(now);p.setValueAtTime(value,now);
    p.linearRampToValueAtTime(i===picked?1:0,now+.035);
  });
}
buttons.forEach((button,i)=>button.onclick=()=>select(i));
document.onkeydown=e=>{if(/^[1-4]$/.test(e.key)&&!e.ctrlKey&&!e.metaKey&&!e.altKey)select(+e.key-1);};
function position(){return running?(offset+Math.max(0,ctx.currentTime-began))%lengthSec:offset;}
function stop(){
  offset=position();running=false;
  for(const n of nodes)n.stop();
  nodes=[];gains=[];play.textContent='재생';
}
function start(){
  began=ctx.currentTime+.04;
  for(const [i,buf] of buffers.entries()){
    const source=ctx.createBufferSource(),g=ctx.createGain();
    source.buffer=buf;source.loop=true;g.gain.value=i===picked?1:0;
    source.connect(g).connect(ctx.destination);
    source.start(began,offset);nodes.push(source);gains.push(g);
  }
  running=true;play.textContent='일시정지';
}
play.onclick=async()=>{
  if(running){stop();return;}
  play.disabled=true;
  try{
    ctx??=new AudioContext();
    await ctx.resume();
    if(!buffers.length)buffers=data.map(encoded=>{
      const x=atob(encoded),buf=ctx.createBuffer(2,frames,rate);
      for(let c=0;c<2;c++){
        const y=buf.getChannelData(c);
        for(let i=0;i<frames;i++){
          const j=i*4+c*2;
          y[i]=((x.charCodeAt(j)<<24 | x.charCodeAt(j+1)<<16)>>16)/32768;
        }
      }
      return buf;
    });
    start();statusLine.textContent='구간 반복 · '+rate+' Hz · RMS 일치';
  }catch(e){stop();statusLine.textContent='재생 실패 · '+e.message;}
  finally{play.disabled=false;}
};
seek.oninput=()=>{const resume=running;if(resume)stop();offset=Math.min(+seek.value, .99999)*lengthSec;if(resume)start();};
function draw(){
  const t=position();seek.value=t/lengthSec;time.textContent=t.toFixed(1)+' / '+lengthSec.toFixed(1)+' s';
  requestAnimationFrame(draw);
}
draw();
</script></html>
)HTML");
    file.finish();
}

// Deliberately simple audition model. An explicit preview never replaces
// measured responses or generates a cancellation filter.
inline Audio preview(std::size_t count, unsigned rate)
{
    wave::check(count == 2 || count == 5, "Preview requires stereo or FL FR C SL SR");
    Audio h(2 * count, Signal(rate / 1000 + 1));
    for (std::size_t ch = 0; ch < count; ++ch)
    {
        auto& left = h[2 * ch];
        auto& right = h[2 * ch + 1];
        if (ch == 2)
        {
            left[0] = right[0] = .70710678f;
            continue;
        }
        const bool onLeft = ch == 0 || ch == 3;
        const bool side = ch >= 3;
        (onLeft ? left : right)[0] = 1;
        auto& far = onLeft ? right : left;
        const std::size_t delay = std::lround(rate * (side ? .00062 : .00030));
        const double pole = std::exp(-6.283185307179586 * (side ? 1800. : 3400.) / rate);
        for (std::size_t i = delay; i < far.size(); ++i)
            far[i] = float((side ? .4 : .68) * (1. - pole) * std::pow(pole, double(i - delay)));
    }
    return h;
}

inline double compare(const std::filesystem::path& input, const std::filesystem::path& output,
                      const std::function<void(unsigned)>& progress = {})
{
    const auto clip = wave::read(input, false, true);
    const auto length = clip.channels.front().size();
    std::array<Audio,4> tracks;
    for (int k = 0; k < 4; ++k)
    {
        if (progress) progress(k);
        Settings option;
        option.output = Output::headphones;
        option.image = k < 2 ? Image::original : Image::surround;
        option.room = k % 2 ? .65f : 0.f;
        Filters ir;
        ir.playbackBrir = preview(k < 2 ? 2 : 5, clip.rate);
        tracks[k] = render(clip.channels, clip.rate, option, ir);
    }
    if (progress) progress(4);
    write(output, std::move(tracks), clip.rate);
    return double(length) / clip.rate;
}
}
