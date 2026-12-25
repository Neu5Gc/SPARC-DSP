// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include "JuceIncludes.h"

namespace xtc::analysis_ui
{
struct TranslatedText
{
    const char* source;
    const char* korean;
};

// Display aliases only: plot titles, captions and series names remain stable
// model identifiers. "{}" stands for a number that is copied unchanged.
inline const TranslatedText translatedTexts[] =
{
    { "Original response", "원본 응답" },
    { "Estimate response", "예상 응답" },
    { "Ipsilateral Response Error", "동측 귀 응답 오차" },
    { "Cross/Direct Ratio", "누화 / 직접음 비율" },
    { "Maximum Coloration", "최대 음색 변화" },
    { "Filter Gain", "필터 게인" },
    { "Generator Regularization", "생성기 정규화" },
    { "Static Solver Regularization", "고정 솔버 정규화" },
    { "Raw Filter H", "필터 원본 H" },
    { "Speaker Row Diagnostics", "스피커별 출력 진단" },
    { "Installed FIR impulse", "적용된 FIR 임펄스" },
    { "Installed FIR RMS envelope", "적용된 FIR RMS 포락선" },

    { "Ref:", "비교" },
    { "In-phase S_i,L", "동상 S_i,L" },
    { "Out-of-phase S_o,L", "역상 S_o,L" },
    { "In-phase S_i,R", "동상 S_i,R" },
    { "Out-of-phase S_o,R", "역상 S_o,R" },
    { "Envelope S_hat,L", "포락선 S_hat,L" },
    { "Envelope S_hat,R", "포락선 S_hat,R" },
    { "Original_L", "원본 L" },
    { "Original_R", "원본 R" },
    { "Estimate_L", "예상 L" },
    { "Estimate_R", "예상 R" },
    { "Shape error L", "형태 오차 L" },
    { "Shape error R", "형태 오차 R" },
    { "Penalty", "설계 벌점" },
    { "Installed FIR ||H_FIR||2", "적용된 FIR ||H_FIR||2" },
    { "Solver ||H_beta||2", "솔버 ||H_beta||2" },
    { "Perfect inverse ||(aC)^-1||2", "완전 역행렬 ||(aC)^-1||2" },
    { "Perfect inverse ||Cbar^-1||2", "완전 역행렬 ||Cbar^-1||2" },
    { "Spk L <- In L", "스피커 L ← 입력 L" },
    { "Spk L <- In R", "스피커 L ← 입력 R" },
    { "Spk R <- In L", "스피커 R ← 입력 L" },
    { "Spk R <- In R", "스피커 R ← 입력 R" },
    { "Gamma ceiling", "Gamma 상한" },
    { "Original shape", "원본 형태" },
    { "Gamma + 3.01 dB row bound", "Gamma + 3.01 dB 행 상한" },

    { "Static BRIR-derived original response magnitude. Suffixes use source-to-destination order.",
      "고정 BRIR에서 계산한 원본 응답 크기입니다. 아래첨자는 입력원 → 목적지 순서입니다." },
    { "Estimated response R = C * H0 using the applied finite FIR. Suffixes use input-to-ear order.",
      "적용된 유한 FIR의 예상 응답 R = C * H0입니다. 아래첨자는 입력 → 귀 순서입니다." },
    { "Actual C*H versus original C, after one common stereo level alignment for display only. Zero means unchanged shape; left/right level imbalance remains. This comparison is not the FDRP optimizer target.",
      "원본과 예상 응답의 모양 차이입니다. 0 dB이면 모양이 같습니다. 좌우 공통 레벨 차이만 빼고 표시하며 재생 소리는 바꾸지 않습니다." },
    { "Numerical floor used at {} ear-frequency samples; see summary.",
      "응답이 너무 작은 {}개 지점은 계산 하한으로 표시했습니다." },
    { "cross/direct dB. Lower means the crosstalk path is smaller. The Static FIR chain is shown without an M/S pre-correction overlay.",
      "누화 / 직접음(dB). 낮을수록 누화 경로가 작습니다. M/S 사전 보정 겹침 없이 고정 FIR 경로를 표시합니다." },
    { "Design penalty in plant-power units (10 log10); not acoustic level or a Gamma ceiling. Matrix penalties are summarized by their mean diagonal.",
      "필터 설계에 쓴 벌점(10 log10)입니다. 음향 레벨이나 Gamma 상한이 아니며 행렬 벌점은 대각 평균으로 표시합니다." },
    { "Actual finite-length Static FIR sent to the convolver. Suffixes use input-to-speaker order.",
      "컨볼버에 전달한 실제 유한 길이 고정 FIR입니다. 아래첨자는 입력 → 스피커 순서입니다." },
    { "Actual installed FIR worst-case stereo gain. This generator does not impose a flat filter envelope or a Gamma ceiling. Includes the common low-pass and stored output trim.",
      "적용된 FIR이 스테레오 입력을 가장 크게 키우는 정도입니다. 공통 저역통과와 저장된 출력 트림을 포함합니다." },
    { "Gamma {} dB; limiting sample {} Hz (20 Hz-20 kHz).", "Gamma {} dB, 이 값을 정한 주파수 {} Hz (20 Hz ~ 20 kHz)." },
    { "Raw selection-grid inverse; narrow minima are not smoothed.", "역행렬은 평활화하지 않은 값입니다." },
    { "Saved coarse inverse; regenerate to resolve narrow minima.", "저장된 역행렬은 간격이 넓습니다. 자세히 보려면 다시 생성하세요." },
    { "FIR includes the common 20 kHz low-pass.", "FIR은 공통 20 kHz 저역통과를 포함합니다." },
    { "Physical C; common a={}. Gamma is filter gain, not a flat ear-response guarantee.",
      "실제 C 기준, 공통 a={}. Gamma는 필터 게인이며 귀 응답이 평탄하다는 뜻이 아닙니다." },
    { "Legacy direct-path row normalisation.", "이전 방식의 직접음 행 정규화를 사용합니다." },
    { "Worst-case stereo gain. Solver and Installed FIR must stay at or below Gamma; FIR projection may lower Installed. Perfect inverse is an unregularized reference and may exceed Gamma.",
      "스테레오 최대 게인입니다. 솔버와 적용된 FIR은 Gamma 이하여야 합니다. 완전 역행렬은 정규화하지 않은 참고값이라 Gamma를 넘을 수 있습니다." },
    { "Scalar Tikhonov beta(f) in (aC)^H(aC)+beta I, shown as 10*log10(beta). Both ears use the same beta, including asymmetric BRIRs. Zero floor; -240 dB denotes beta=0. This is not acoustic level.",
      "양쪽 귀에 같은 Tikhonov beta(f)를 10*log10(beta)로 표시합니다. -240 dB는 beta=0이며 음향 레벨이 아닙니다." },
    { "Tikhonov beta(w), shown as 10*log10(beta) because beta is added to Cbar^H Cbar. Shared/common symmetric mode uses one scalar beta, so Beta_L and Beta_R coincide. A measured asymmetric BRIR uses speaker-energy-weighted diagonal beta_L/beta_R and the curves may differ. Minimum beta may deliberately replace the paper's beta=0 P bands. This is not acoustic level.",
      "Tikhonov beta(w)를 10*log10(beta)로 표시합니다. 좌우가 다른 BRIR에서는 두 곡선이 다를 수 있으며 음향 레벨이 아닙니다." },
    { "Installed FIR speaker-row gain for unnormalized in-phase [L+R] and out-of-phase [L-R] inputs. This is not the Gamma norm; the derived bound is Gamma + 3.01 dB.",
      "정규화하지 않은 동상 [L+R] / 역상 [L−R] 입력의 스피커별 FIR 게인입니다. Gamma 노름과 다르며 유도 상한은 Gamma + 3.01 dB입니다." },
    { "Actual installed FIR speaker gain for unnormalized in-phase [L+R] and out-of-phase [L-R] inputs. No Gamma or flat-envelope guarantee applies.",
      "정규화하지 않은 동상 [L+R] / 역상 [L−R] 입력의 실제 FIR 스피커 게인입니다. Gamma나 평탄한 포락선을 보장하지 않습니다." },
    { "Actual filter coefficients including stored output trim; original sample origin and design delay. Not the room's ear response.",
      "저장된 출력 트림을 포함한 실제 필터 계수입니다. 원래 표본 시작점과 설계 지연을 사용하며 공간의 귀 응답은 아닙니다." },
    { "RMS over displayed time bins; same raw gain and time origin as the impulse. Not an acoustic decay measurement.",
      "표시 시간 구간의 RMS입니다. 임펄스와 같은 원본 게인과 시간 시작점을 사용하며 음향 감쇠 측정은 아닙니다." },
    { "Actual installed FIR including stored output trim. BRIR unavailable: no ear response or crosstalk estimate.",
      "저장된 출력 트림을 포함한 실제 FIR입니다. BRIR이 없어 귀 응답과 누화를 추정할 수 없습니다." },
    { "Gamma is retained design metadata; this display is a sampled gain check.", "Gamma는 저장된 설계 값이고 곡선은 표본 주파수의 실제 게인입니다." },
    { "Installed coefficients only; no BRIR or inferred acoustic response.", "적용된 계수만 표시합니다. BRIR이나 추정 음향 응답은 없습니다." },
    { "Actual FIR output for unnormalized L+R and L-R inputs; BRIR not required.",
      "정규화하지 않은 L+R / L−R 입력의 실제 FIR 출력입니다. BRIR은 필요하지 않습니다." },
    { "Retained design penalty metadata (10 log10), not acoustic level. The plant is unavailable.",
      "저장된 설계 벌점 정보(10 log10)이며 음향 레벨이 아닙니다. 음향 전달계는 없습니다." },

    { "Reference curves include the recorded input level difference.", "비교 곡선에 BRIR 녹음 레벨 차이를 반영했습니다." },
    { "Each BRIR is scaled to the same peak; input level differences are not shown.",
      "BRIR마다 같은 최대값으로 맞춰 그리므로 녹음 레벨 차이는 보이지 않습니다." },
    { "Reference curves are drawn without level alignment.", "비교 곡선의 레벨은 따로 맞추지 않았습니다." },
    { "Reference has a different time axis; waveform overlay omitted.", "비교본은 시간 축이 달라 겹쳐 그리지 않았습니다." },
    { "Reference uses stored delay and raw gain.", "비교본도 저장된 지연과 원래 게인으로 표시합니다." }
};

// Translates the leading part of text when it matches the entry and leaves the rest in place.
inline bool translateLeadingText (juce::String& text, juce::String& translated, const TranslatedText& entry)
{
    const auto source = juce::String::fromUTF8 (entry.source);
    auto korean = juce::String::fromUTF8 (entry.korean);
    int position = 0;
    for (int begin = 0;;)
    {
        const auto mark = source.indexOf (begin, "{}");
        const auto part = mark < 0 ? source.substring (begin) : source.substring (begin, mark);
        if (! text.substring (position).startsWith (part)) return false;
        position += part.length();
        if (mark < 0) break;
        const auto number = text.substring (position).initialSectionContainingOnly ("+-.0123456789").trimCharactersAtEnd (".");
        if (number.isEmpty()) return false;
        korean = korean.replaceFirstOccurrenceOf ("{}", number);
        position += number.length();
        begin = mark + 2;
    }
    const auto rest = text.substring (position);
    if (rest.isNotEmpty() && ! rest.startsWithChar (' ')) return false;
    text = rest.trimStart();
    translated = korean;
    return true;
}

// A caption may be several known sentences in a row. Unknown text stays as it is.
inline juce::String displayText (const juce::String& value)
{
    juce::StringArray result;
    auto rest = value;
    while (rest.isNotEmpty())
    {
        const TranslatedText* best = nullptr;
        for (const auto& entry : translatedTexts)
        {
            auto candidate = rest;
            juce::String ignored;
            if (translateLeadingText (candidate, ignored, entry)
                && (best == nullptr || juce::CharPointer_UTF8 (entry.source).length() > juce::CharPointer_UTF8 (best->source).length()))
                best = &entry;
        }
        juce::String translated;
        if (best == nullptr || ! translateLeadingText (rest, translated, *best))
        {
            result.add (rest);
            break;
        }
        result.add (translated);
    }
    return result.joinIntoString (" ");
}
} // namespace xtc::analysis_ui
