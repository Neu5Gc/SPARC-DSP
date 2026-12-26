// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "../../HeadTracking/TrackingMessageText.h"
#include "JuceIncludes.h"
#include <cstring>
#include <string>

namespace xtc::spatial
{
// Korean sentences for the English errors and report lines of the spatial core and
// the audio engine. The core keeps its English text (tests, exports and callers
// compare it); only the display point calls these functions.
//
// English patterns: {} is one number, {w} the text up to the next literal, {*} the
// rest as written, {>} the rest translated again. Korean texts use {1}, {2} ... for
// these parts and {0} for the whole original line.
namespace message_text
{
struct Entry { const char* english; const char* korean; };
struct Part { const char* begin; const char* end; bool translate; bool number; };
struct Parts { Part items[9]; int count = 0; };

inline bool isNumberCharacter (char c) { return (c >= '0' && c <= '9') || c == '.'; }

inline const char* endOfNumber (const char* p)
{
    if (*p == '+' || *p == '-') ++p;
    if (*p < '0' || *p > '9') return nullptr;
    while (isNumberCharacter (*p)) ++p;
    if ((*p == 'e' || *p == 'E') && (p[1] == '-' || p[1] == '+') && p[2] >= '0' && p[2] <= '9')
        for (p += 2; *p >= '0' && *p <= '9'; ++p) {}
    while (p[-1] == '.') --p;
    return p;
}

/** The end of the matched text, or nullptr. */
inline const char* match (const char* pattern, const char* text, Parts& parts)
{
    parts.count = 0;
    const auto add = [&parts] (Part part) { if (parts.count < 9) parts.items[parts.count++] = part; };
    while (*pattern != 0)
    {
        if (std::strncmp (pattern, "{}", 2) == 0)
        {
            const auto* end = endOfNumber (text);
            if (end == nullptr) return nullptr;
            add ({ text, end, false, true });
            text = end; pattern += 2;
        }
        else if (std::strncmp (pattern, "{w}", 3) == 0)
        {
            pattern += 3;
            const auto* stop = std::strchr (pattern, '{');
            const auto length = stop != nullptr ? (size_t) (stop - pattern) : std::strlen (pattern);
            const auto literal = std::string (pattern, length);
            const auto* end = std::strstr (text, literal.c_str());
            if (end == nullptr || end == text) return nullptr;
            add ({ text, end, false, false });
            text = end + length; pattern += length;
        }
        else if (std::strncmp (pattern, "{*}", 3) == 0 || std::strncmp (pattern, "{>}", 3) == 0)
        {
            const auto* end = text + std::strlen (text);
            add ({ text, end, pattern[1] == '>', false });
            return end;
        }
        else if (*pattern++ != *text++)
            return nullptr;
    }
    return *text == 0 || *text == ' ' ? text : nullptr;
}

inline constexpr Entry errors[]
{
    // Settings and controls
    { "Finish the current Renderer operation.", "진행 중인 공간 처리 작업이 끝난 뒤 다시 시도하세요." },
    { "A directional speaker cannot be an LFE identity.", "방향이 있는 스피커를 LFE로 지정할 수 없습니다." },
    { "Invalid Scene capacity or bass policy.", "입력 배치의 소스 수나 저역 설정이 지원 범위를 벗어났습니다." },
    { "Scene sources require unique IDs, valid PCM channels and finite poses/gains.", "입력 배치에 중복된 이름이 있거나 PCM 채널·위치·음량이 올바르지 않습니다." },
    { "Stereo BED requires two active input channels.", "스테레오 입력에는 사용 중인 입력 채널이 2개 필요합니다." },
    { "Choose a supported object direction.", "지원하는 오브젝트 방향을 선택하세요." },
    { "No input reaches the renderer. Choose stereo BED, mono object, or edit input mapping.", "공간 처리로 들어오는 입력이 없습니다. 스테레오나 모노 오브젝트를 선택하거나 입력 배치를 바꾸세요." },
    { "Package does not cover input direction: {*}", "프리셋에 이 입력 방향의 응답이 없습니다: {1}" },
    { "Invalid renderer preset.", "렌더러 프리셋이 올바르지 않습니다." },
    { "Stereo XTC requires the explicit FL/FR presentation and an XTC output adapter.", "스테레오 XTC에는 FL·FR 스테레오 재생과 XTC 출력이 필요합니다." },
    { "Pose-adaptive XTC is a headphone Stereo XTC policy.", "XTC 자세 추적은 헤드폰 스테레오 XTC에서만 사용할 수 있습니다." },
    { "Unsupported virtual XTC settings.", "지원하지 않는 가상 XTC 설정입니다." },
    { "Invalid headphone XTC generator settings.", "가상 XTC 생성 방식 설정이 올바르지 않습니다." },
    { "Invalid headphone XTC solver selection.", "가상 XTC 생성 방식 설정이 올바르지 않습니다." },
    { "Invalid headphone room simulation settings.", "헤드폰 가상 룸 설정이 올바르지 않습니다." },
    { "Room modelling delay must be 0..64 ms.", "가상 XTC 모델링 지연은 0~64 ms여야 합니다." },
    { "Tracked source range must be 1.5..3 m.", "추적 음원 거리는 1.5~3 m여야 합니다." },
    { "Tracked Stereo XTC source range must be 1.5..3 m.", "추적 음원 거리는 1.5~3 m여야 합니다." },
    { "Spatializer manual trim must be -24 to +24 dB.", "공간 음량 조절은 -24~+24 dB여야 합니다." },
    { "Bypass gain offset must be -24 to +12 dB.", "우회 음량 조절은 -24~+12 dB여야 합니다." },
    { "Invalid BRIR playback length.", "BRIR 재생 길이 설정이 올바르지 않습니다." },
    { "Invalid BRIR import length for Analysis.", "분석에 쓸 BRIR 길이 설정이 올바르지 않습니다." },
    { "Invalid filter latency mode.", "앞부분 제거 방식이 올바르지 않습니다." },
    { "Invalid filter latency value.", "앞부분 제거 값이 올바르지 않습니다." },
    { "Filter latency values exceed supported bounds.", "앞부분 제거 값이 지원 범위를 벗어났습니다." },
    { "Invalid filter latency settings.", "앞부분 제거 설정이 올바르지 않습니다." },
    { "Invalid preparation or latency settings.", "준비 설정이나 앞부분 제거 설정이 올바르지 않습니다." },
    { "BRIR preparation settings are outside supported bounds.", "BRIR 준비 설정이 지원 범위를 벗어났습니다." },
    { "Invalid BRIR source preparation settings.", "BRIR 준비 설정이 올바르지 않습니다." },
    { "Invalid native field recipe (version 5/6/7).", "공간 음장 설정이 올바르지 않습니다. 공간 모델을 다시 선택하세요." },
    { "Invalid field parameters.", "공간 음장 설정이 올바르지 않습니다." },
    { "Legacy synthesis was removed; select a current room profile and generate again. Stored coefficients are unchanged.", "이전 방식의 공간 합성은 없어졌습니다. 공간 모델을 다시 선택하고 필터를 만드세요. 저장된 필터는 그대로입니다." },
    { "Legacy synthesis was removed; select a current room profile.", "이전 방식의 공간 합성은 없어졌습니다. 공간 모델을 다시 선택하세요." },
    { "Legacy pose synthesis was removed; select a current room profile. Exact neutral coefficients are retained.", "이전 방식의 자세 추적 합성은 없어졌습니다. 공간 모델을 다시 선택하세요. 정면 필터는 그대로 유지합니다." },
    { "Shared HRTF supports only -30 / 0 / +30 degree elevations.{*}", "공용 HRTF는 높이각 -30·0·+30도만 지원합니다. 지원하는 채널 배치나 측정한 BRIR을 선택하세요." },
    { "Headphone rendering requires measured BRIRs.", "헤드폰 공간 처리에는 측정한 BRIR이 필요합니다." },
    { "Choose a VST3 plugin for Upmix, or enable Bypass Upmix.", "업믹스 VST3 플러그인을 선택하거나 업믹스를 우회하세요." },
    { "Source ORIR MIMO upper transition must be 40..300 Hz.", "소스 ORIR 보정의 상한 주파수는 40~300 Hz여야 합니다." },

    // Response files
    { "Missing BRIR: {*}", "BRIR이 연결되지 않은 방향입니다: {1}" },
    { "Missing virtual BRIR: {*}", "BRIR이 연결되지 않은 가상 스피커 방향입니다: {1}" },
    { "Missing physical BRIR: {*}", "BRIR이 연결되지 않은 실제 스피커 방향입니다: {1}" },
    { "Attach a matching ORIR response for source correction: {*}", "소스 보정에 쓸 ORIR이 없습니다. 이 방향의 ORIR을 연결하세요: {1}" },
    { "Attach an ORIR response for source correction: {*}", "소스 보정에 쓸 ORIR이 없습니다. 이 방향의 ORIR을 연결하세요: {1}" },
    { "Attach a field response for active Scene direction: {*}", "사용 중인 입력 방향의 BRIR이 없습니다. 이 방향의 BRIR을 연결하세요: {1}" },
    { "Source response no longer exists: {*}", "응답 파일을 찾을 수 없습니다. 파일을 되돌리거나 다시 연결하세요: {1}" },
    { "Cannot verify source response: {*}", "응답 파일을 확인할 수 없습니다. 파일 위치와 접근 권한을 확인하세요: {1}" },
    { "Source verification read failed: {*}", "응답 파일을 끝까지 읽지 못했습니다: {1}" },
    { "Source response changed during verification: {*}", "확인하는 중에 응답 파일이 바뀌었습니다. 다시 적용하세요: {1}" },
    { "Source responses changed during preparation; apply again.", "준비하는 중에 응답 파일이 바뀌었습니다. 다시 적용하세요." },
    { "Effective source inputs changed during preparation; apply again.", "준비하는 중에 응답이나 준비 설정이 바뀌었습니다. 다시 적용하세요." },
    { "Source responses or preparation changed during admission; apply again.", "확인하는 중에 응답이나 준비 설정이 바뀌었습니다. 다시 적용하세요." },
    { "Cannot verify effective source inputs.", "사용 중인 응답 파일을 확인할 수 없습니다. 파일을 확인하고 다시 적용하세요." },
    { "Renderer response hash mismatch: {*}", "응답 파일의 내용이 프리셋을 만들 때와 다릅니다: {1}" },
    { "Response hash mismatch: {*}", "응답 파일의 내용이 프리셋을 만들 때와 다릅니다: {1}" },
    { "Unable to read impulse file: {*}", "응답 파일을 읽을 수 없습니다: {1}" },
    { "Impulse file must be 48 kHz, 64..262144 samples and at most 64 channels.", "응답 파일은 48 kHz, 64~262144샘플, 64채널 이하여야 합니다." },
    { "Requested impulse channel does not exist.", "선택한 채널이 응답 파일에 없습니다. 귀 채널 지정을 확인하세요." },
    { "Impulse file read failed.", "응답 파일을 끝까지 읽지 못했습니다." },
    { "Impulse file contains non-finite samples.", "응답 파일에 올바르지 않은 샘플 값이 있습니다." },
    { "Left and right ear must use distinct file channels.", "왼쪽 귀와 오른쪽 귀에 서로 다른 채널을 지정하세요." },
    { "Omnidirectional and binaural sample rates differ.", "ORIR과 BRIR의 샘플레이트가 다릅니다." },
    { "Spatial BRIR inputs must be 48 kHz; sample-rate conversion is not implicit.", "BRIR은 48 kHz여야 합니다. 샘플레이트를 자동으로 바꾸지 않습니다." },
    { "Raw BRIR coefficient memory exceeds 64 MiB.", "BRIR 필터가 메모리 한도(64 MiB)를 넘습니다. 재생 길이나 방향 수를 줄이세요." },
    { "Analysis BRIR/ORIR coefficient memory exceeds 64 MiB.", "분석할 BRIR·ORIR이 메모리 한도(64 MiB)를 넘습니다. 재생 길이나 방향 수를 줄이세요." },
    { "Unknown built-in response identifier.", "알 수 없는 내장 응답입니다." },
    { "Response WAV is missing or cannot be opened.", "응답 WAV를 찾을 수 없거나 열 수 없습니다." },
    { "Response is not a supported WAV.", "지원하는 WAV 파일이 아닙니다." },
    { "Response WAV must be 48 kHz, 64..262144 samples, 1..1024 channels.", "응답 WAV는 48 kHz, 64~262144샘플, 1~1024채널이어야 합니다." },
    { "Response WAV channel is unavailable.", "선택한 채널이 응답 WAV에 없습니다." },
    { "Cannot read complete response WAV.", "응답 WAV를 끝까지 읽지 못했습니다." },
    { "Response WAV contains nonfinite samples.", "응답 WAV에 올바르지 않은 샘플 값이 있습니다." },
    { "Select the bass response, not the anechoic target.", "무향 기준이 아니라 저역 응답을 선택하세요." },
    { "Decay reference: {>}", "감쇠 기준 · {1}" },
    { "Unknown or incompatible built-in ETC target.", "잔향 목표로 쓸 수 없는 내장 응답입니다. 다른 목표를 선택하세요." },
    { "Measured ETC reference WAV must be mono or stereo.", "잔향 목표 WAV는 모노나 스테레오여야 합니다." },
    { "ETC target CSV missing or exceeds 1 MB.", "잔향 목표 CSV가 없거나 1 MB를 넘습니다." },
    { "Invalid ETC CSV row {}. Expected frequencyHz 20..24000, timeMs 0..10000, levelDb -180..0.", "잔향 목표 CSV의 {1}번째 줄이 올바르지 않습니다. 주파수 20~24000 Hz, 시간 0~10000 ms, 레벨 -180~0 dB를 입력하세요." },
    { "ETC target CSV has no data.", "잔향 목표 CSV에 데이터가 없습니다." },
    { "Duplicate ETC frequency/time knot.", "잔향 목표 CSV에 주파수와 시간이 같은 줄이 있습니다." },
    { "Each ETC target frequency needs at least two time points starting at 0 ms.", "잔향 목표의 각 주파수에는 0 ms부터 시작하는 시점이 2개 이상 필요합니다." },

    // Direct sound, alignment, prefix and bass
    { "Positive manual BRIR trimming requires trusted direct-arrival evidence for every ear/direction.", "모든 방향의 양쪽 귀에서 직접음을 확인해야 BRIR 앞부분을 직접 제거할 수 있습니다." },
    { "Manual BRIR trim would lose a validated direct response/32-sample pre-onset guard or leave fewer than 64 samples.", "BRIR 앞부분을 너무 많이 제거합니다. 직접음과 그 앞 32샘플, 전체 64샘플 이상을 남기세요." },
    { "Positive manual target trimming requires a non-silent target.", "소리가 없는 응답은 앞부분을 제거할 수 없습니다." },
    { "Manual target trim would lose its peak/validated direct response or leave fewer than 64 samples.", "저역 응답의 앞부분을 너무 많이 제거합니다. 직접음과 최대점, 전체 64샘플 이상을 남기세요." },
    { "No first significant feature (height 0.2, prominence 0.05); alignment not applied.", "정렬할 직접음 봉우리를 찾지 못했습니다. 정렬을 끄거나 응답을 확인하세요." },
    { "Central alignment has no significant positive early lobe; disable alignment or inspect this response.", "정면 응답에서 정렬할 직접음 봉우리를 찾지 못했습니다. 정렬을 끄거나 응답을 확인하세요." },
    { "Central positive-feature correction exceeds the original eight-sample guard; inspect this response or disable alignment.", "정면 응답의 좌우 시간차가 정렬 한도 8샘플을 넘습니다. 응답을 확인하거나 정렬을 끄세요." },
    { "Direct extraction requires trusted arrival in both ears; inspect the response or use measured mode.", "양쪽 귀에서 직접음을 찾지 못해 직접음을 분리할 수 없습니다. 응답을 확인하거나 측정 전체 응답을 선택하세요." },
    { "Separate decoder reference requires its own trusted arrivals in both ears.", "별도 방 기준에 쓸 직접음을 양쪽 귀에서 찾지 못했습니다. 응답을 확인하거나 ‘방 기준: 직접음 따름’을 선택하세요." },
    { "Virtual XTC direct extraction requires credible L/R arrivals.", "FL·FR 응답의 양쪽 귀에서 직접음을 찾지 못했습니다. 응답을 확인하거나 가상 XTC 설계 응답을 전체로 바꾸세요." },
    { "Source ETC requires a credible ORIR direct arrival.", "ORIR에서 직접음을 찾지 못했습니다. ORIR을 확인하세요." },
    { "HRTF direct arrival is not trusted; inspect measurement.", "직접음을 찾지 못한 응답이 있어 모델 BRIR을 만들 수 없습니다. 측정 응답을 확인하세요." },
    { "Measured peak ITD exceeds 2ms.", "양쪽 귀의 직접음 시간차가 2 ms를 넘습니다. 귀 채널 지정을 확인하세요." },
    { "Continuous HRTF has insufficient measured directions.", "모델 BRIR을 만들 만큼 측정 방향이 많지 않습니다. 다른 방향의 BRIR을 더 연결하거나 고정 방식을 사용하세요." },
    { "Insufficient directional HRTF measurements.", "모델 BRIR을 만들 만큼 측정 방향이 많지 않습니다. 다른 방향의 BRIR을 더 연결하거나 고정 방식을 사용하세요." },
    { "Bass replacement requires a finite mono target of 64..262144 samples at 48 kHz.", "저역 교체 응답은 48 kHz, 64~262144샘플이어야 합니다." },
    { "Bass placement requires a credible original BRIR direct arrival with a quiet prefix.", "BRIR에서 직접음과 그 앞의 조용한 구간을 찾지 못해 저역을 맞출 수 없습니다. 응답을 확인하거나 저역 교체를 끄세요." },
    { "Bass bridge requires at least one selected non-LFE BRIR direction.", "저역 교체에는 LFE가 아닌 BRIR 방향이 1개 이상 필요합니다." },
    { "Bass target bridge requires more than +/-120 dB of digital gain.", "저역 교체 응답과 BRIR의 음량 차이가 120 dB를 넘습니다. 파일을 확인하세요." },
    { "Bass ORIR placement requires a credible direct arrival.", "ORIR에서 직접음을 찾지 못해 저역을 맞출 수 없습니다. ORIR을 확인하세요." },
    { "BRIR preparation cannot analyse a silent response.", "소리가 없는 응답이 있어 BRIR을 준비할 수 없습니다." },
    { "Selected support contains no Late energy; increase field length or reduce Late predelay.", "선택한 길이에 후기 잔향이 들어가지 않습니다. 길이를 늘리거나 후기 잔향 시작 시간을 줄이세요." },
    { "Selected support contains no Late energy after protected buildup; increase field length.", "선택한 길이에 후기 잔향이 들어가지 않습니다. 길이를 늘리세요." },
    { "Field support contains no reflection/reverb energy.", "선택한 길이에 반사음과 잔향이 들어가지 않습니다. 길이를 늘리세요." },
    { "Field support is too short for the retained direct arrival.", "선택한 길이가 직접음보다 짧습니다. 길이를 늘리세요." },
    { "Prepared room reference delay exceeds the graph transport capacity; select a shorter explicit recording prefix.", "응답 앞부분이 너무 길어 재생할 수 없습니다. 앞부분 제거를 사용하세요." },
    { "FDRP recording origin plus modelling delay exceeds its 3840-tap core. Remove a common recording prefix or select a shorter delay.", "응답 앞부분과 모델링 지연을 더한 값이 FDRP 한도 3840탭을 넘습니다. 앞부분을 제거하거나 지연을 줄이세요." },
    { "{w}: source must lie outside the head sphere.", "{1}: 음원 거리가 머리 크기보다 커야 합니다." },
    { "{w}: ear arrival difference exceeds 2 ms; check channel mapping and peaks.", "{1}: 양쪽 귀의 도착 시간차가 2 ms를 넘습니다. 귀 채널 지정을 확인하세요." },
    { "{w}: paired BRIR ITD exceeds 2 ms.", "{1}: 양쪽 귀의 도착 시간차가 2 ms를 넘습니다. 귀 채널 지정을 확인하세요." },
    { "{w}: more than one mirrored direction; use unique layout directions.", "{1}: 좌우 대칭인 방향이 둘 이상입니다. 방향이 겹치지 않게 하세요." },
    { "{w}: insufficient non-silent crossover response for bass matching.", "{1}: 저역 음량을 맞출 만큼 응답이 충분하지 않습니다." },
    { "{w}: attach the matching omnidirectional system measurement first.", "{1}: 이 방향의 ORIR을 먼저 연결하세요." },
    { "{w}: omni direct peak is unusable.", "{1}: ORIR에서 직접음을 찾지 못했습니다." },
    { "{w}: missing/nonfinite/oversized ORIR.", "{1}: ORIR이 없거나 값·길이가 올바르지 않습니다." },
    { "{w}: unusable ear arrival: {>}", "{1}: 귀에 도착한 직접음을 찾지 못했습니다. {2}" },
    { "{w}: ORIR arrival: {>}", "{1}: ORIR에서 직접음을 찾지 못했습니다. {2}" },
    { "{w}: ORIR direct arrival: {>}", "{1}: ORIR에서 직접음을 찾지 못했습니다. {2}" },
    { "No non-silent direct-sound response.", "소리가 없는 응답입니다." },
    { "No credible direct-sound energy rise.", "직접음이 시작되는 지점이 뚜렷하지 않습니다." },
    { "No reliable onset after a quiet prefix; retain at least 32 pre-arrival samples.", "직접음 앞의 조용한 구간이 부족합니다. 앞쪽에 32샘플 이상을 남긴 응답을 사용하세요." },
    { "Direct-onset peak is below the local pre-arrival SNR threshold.", "직접음이 앞쪽 잡음에 비해 너무 작습니다." },

    // Source MIMO
    { "Independent SISO ORIR correction has been retired. Select source MIMO explicitly; no audible settings were automatically converted.", "이전 ORIR 개별 보정은 없어졌습니다. 소스 MIMO 보정을 직접 선택하세요. 소리 설정은 자동으로 바꾸지 않았습니다." },
    { "Source ORIR MIMO requires measured BRIRs, not the shared synthetic source model.", "소스 ORIR 보정에는 측정한 BRIR이 필요합니다." },
    { "Source ORIR MIMO requires measured BRIR source preparation, not the legacy speaker inverse path.", "소스 ORIR 보정에는 측정한 BRIR 준비가 필요합니다." },
    { "Confirm the capture reference, or capture a reproducible source-only digital BRIR/ORIR reference before source MIMO.", "소스 MIMO를 켜기 전에 BRIR과 ORIR을 같은 시간·음량 기준으로 녹음했는지 확인하세요." },
    { "An imported fitted HRTF model cannot inherit new ORIR MIMO preprocessing; use measured BRIRs and refit the model.", "가져온 HRTF 모델에는 새 소스 MIMO 보정을 적용할 수 없습니다. 측정한 BRIR을 사용하세요." },
    { "Import a complete RC MIMO artifact first.", "룸 보정 MIMO 필터 파일을 먼저 가져오세요." },
    { "Source MIMO artifact is missing, oversized or changed (SHA256).", "소스 MIMO 필터 파일이 없거나 바뀌었습니다. 다시 가져오세요." },
    { "MIMO original ORIR hashes/channels, effective source preparation, or common uncropped receiver position no longer match.{*}", "소스 MIMO를 만들 때의 ORIR이나 준비 설정과 다릅니다. 소스 MIMO를 다시 만들고 적용하세요." },
    { "Source MIMO requires confirmed common ORIR/BRIR time and level references; independently aligned/normalised captures are not valid.", "소스 MIMO에는 시간과 음량 기준이 같은 ORIR·BRIR이 필요합니다. 따로 정렬하거나 음량을 맞춘 녹음은 쓸 수 없습니다." },
    { "Source MIMO requires 2..24 non-LFE directions.", "소스 MIMO에는 LFE를 뺀 방향이 2~24개 필요합니다." },
    { "Source ORIR set is silent.", "ORIR에 소리가 없습니다." },
    { "A source MIMO input worsens the realized full-grid/low-band target; existing renderer retained.", "소스 MIMO를 적용하면 목표에서 더 멀어지는 방향이 있어 적용하지 않았습니다. 기존 필터를 유지합니다." },
    { "Finite causal source MIMO does not improve the selected direct target; existing renderer retained.", "소스 MIMO를 적용해도 직접음 목표에 가까워지지 않아 적용하지 않았습니다. 기존 필터를 유지합니다." },
    { "Source MIMO exceeds +6 dB coherent row-drive limit; existing renderer retained.", "소스 MIMO 출력이 한도 +6 dB를 넘어 적용하지 않았습니다. 기존 필터를 유지합니다." },
    { "Finite source MIMO leaks above its low-band support{*}", "소스 MIMO가 저역 위쪽까지 영향을 주어 적용하지 않았습니다. 기존 필터를 유지합니다." },
    { "RC matrix failed acoustic/numerical gates or has no source-domain qualification; existing renderer retained.", "룸 보정 MIMO 필터가 검사를 통과하지 못했거나 소스 보정용이 아닙니다. 기존 필터를 유지합니다." },

    // Outputs, tracking and graph limits
    { "Renderer requires a stereo-capable output device.", "공간 처리에는 출력이 2개 이상인 장치가 필요합니다." },
    { "Spatial rendering requires 1 to 32 assigned hardware outputs.", "공간 처리에는 배정한 출력이 1~32개 필요합니다." },
    { "Scene rendering requires 1..32 output endpoints.", "공간 처리에는 배정한 출력이 1~32개 필요합니다." },
    { "Select a Left/Right Headphone pair in Mix, or assign FL and FR outputs.", "출력 배정에서 헤드폰 왼쪽·오른쪽이나 FL·FR을 지정하세요." },
    { "Assign exactly two Headphone outputs in Mix, with Left and Right sources.", "출력 배정에서 헤드폰 출력 2개를 왼쪽과 오른쪽으로 지정하세요." },
    { "Spatial bypass: assign matching PCM speaker identities or HPL/HPR headphone outputs.", "공간 처리를 우회하려면 출력 배정에서 입력과 같은 스피커나 헤드폰 왼쪽·오른쪽을 지정하세요." },
    { "No Scene contribution reaches an assigned output endpoint.", "배정한 출력으로 가는 소리가 없습니다. 출력 배정과 출력 배분을 확인하세요." },
    { "No selected BRIR direction receives an input.", "BRIR이 연결된 방향으로 들어오는 입력이 없습니다. 입력 배치를 확인하세요." },
    { "Stereo XTC audition requires FL and FR Scene directions.", "스테레오 XTC에는 FL과 FR 방향이 필요합니다." },
    { "Headphone room XTC requires both FL and FR BRIRs from the same selected room.", "가상 XTC에는 같은 방에서 측정한 FL·FR BRIR이 모두 필요합니다." },
    { "Physical speaker XTC filter missing.", "스피커 XTC 필터가 없습니다. XTC 페이지에서 XTC 생성을 누르세요." },
    { "Incomplete physical XTC bank.", "스피커 XTC 필터가 일부만 있습니다. XTC 페이지에서 XTC 생성을 누르세요." },
    { "A speaker needs an explicit position or a known position preset.", "위치가 정해지지 않은 스피커가 있습니다. 출력 배정에서 위치를 지정하세요." },
    { "AVR BED identity has multiple output destinations; assign unique speaker roles.", "같은 스피커 역할을 여러 출력에 배정했습니다. 역할이 겹치지 않게 하세요." },
    { "The selected learned HRTF model changed; import it again before preparing filters.", "HRTF 모델 파일이 바뀌었습니다. 모델을 다시 가져오세요." },
    { "Tracked BRIR requires a modelled field and a headphone or physical XTC pair. SUB, TR and custom routes require the fixed renderer.", "BRIR 자세 추적에는 공간 음장과 헤드폰 또는 스피커 XTC 출력이 필요합니다. SUB·TR·사용자 지정 출력은 고정 방식에서 사용하세요." },
    { "Tracked BRIR requires a full-range HPL/HPR or FL/FR pair with unity component gains.", "BRIR 자세 추적에는 전대역 헤드폰 또는 FL·FR 출력이 필요하며 직접음·반사·잔향·LFE 배분은 모두 0 dB여야 합니다." },
    { "Tracked Stereo XTC does not accept custom endpoint routes; keep a normal HPL/HPR pair.", "스테레오 XTC 자세 추적에서는 사용자 지정 출력을 쓸 수 없습니다. 헤드폰 왼쪽·오른쪽만 배정하세요." },
    { "Tracked Stereo XTC needs exactly one HPL/HPR pair.", "스테레오 XTC 자세 추적에는 헤드폰 왼쪽·오른쪽 한 쌍만 배정하세요." },
    { "Tracked Stereo XTC requires a normal HPL/HPR pair, without SUB/TR/custom or per-component output allocation.", "스테레오 XTC 자세 추적에는 헤드폰 왼쪽·오른쪽만 배정하세요. SUB·TR·사용자 지정 출력과 성분별 출력 배분은 쓸 수 없습니다." },
    { "Tracked Stereo XTC needs prepared FL and FR measurements.", "스테레오 XTC 자세 추적에는 FL·FR 측정 응답이 필요합니다." },
    { "Tracked Stereo XTC full transfer exceeds capacity; choose 65536 samples or shorter. No response is truncated.", "스테레오 XTC 자세 추적의 필터가 너무 깁니다. 길이를 65536샘플 이하로 줄이세요. 응답을 자르지 않았습니다." },
    { "Physical stereo modelling requires genuine measured FL and FR anchors.", "스피커 XTC와 함께 쓰는 모델 BRIR에는 측정한 FL·FR 응답이 필요합니다." },
    { "Modelled BRIR needs a Direct/Early/Late recipe, not measured-room mode.", "모델 BRIR에는 직접음·초기 반사·후기 잔향 음장이 필요합니다. 측정 전체 응답이 아닌 공간 모델을 선택하세요." },
    { "Mono correction {*}", "모노 보정은 자세 추적을 끈 가상 스테레오 XTC에서만 사용할 수 있습니다.\n원문: {0}" },
    { "Measured yaw requires measured responses, fixed RMS and a dedicated HPL/HPR pair.", "각도별 실측에는 측정한 응답과 음량 보정, 헤드폰 왼쪽·오른쪽 출력이 필요합니다." },
    { "Measured yaw currently supports HPL/HPR only. Remove SUB, tactile or additional outputs.", "각도별 실측은 헤드폰 왼쪽·오른쪽만 지원합니다. SUB·진동 등 다른 출력을 빼세요." },
    { "Measured yaw requires one headphone pair without a mono correction stage.", "각도별 실측에는 헤드폰 한 쌍만 배정하고 모노 보정을 끄세요." },
    { "Invalid measured yaw BRIR set. Review the original measurement folder.", "각도별 BRIR 묶음이 올바르지 않습니다. 원본 측정 폴더를 확인하세요." },
    { "Early room response exceeds selected support; choose a longer bank.", "초기 반사가 선택한 길이를 넘습니다. 길이를 늘리세요." },
    { "Combined spatial convolution storage exceeds 192 MiB.", "공간 필터 전체가 메모리 한도(192 MiB)를 넘습니다. 길이나 방향 수를 줄이세요." },
    { "Directional field exceeds 128 MiB.", "공간 음장이 메모리 한도(128 MiB)를 넘습니다. 길이나 방향 수를 줄이세요." },
    { "Factorized room coefficient budget exceeds 64 MiB.", "공간 음장 필터가 메모리 한도(64 MiB)를 넘습니다. 길이나 방향 수를 줄이세요." },
    { "MIMO convolution exceeds the 128 MiB buffer budget.", "필터가 메모리 한도(128 MiB)를 넘습니다. 길이나 방향 수를 줄이세요." },
    { "MIMO convolution exceeds the per-partition multiply-add budget.", "필터 계산량이 한도를 넘습니다. 길이나 방향 수를 줄이세요." },
    { "MIMO convolution impulse exceeds the 524288-tap path limit.", "필터 길이가 한도 524288탭을 넘습니다. 길이를 줄이세요." },
    { "Spatial reference latency exceeds 131072 samples.", "공간 필터의 기준 지연이 131072샘플을 넘습니다. 앞부분 제거를 사용하거나 지연을 줄이세요." },
    { "Spatial archive coefficient budget exceeds 128 MiB.", "저장할 필터가 한도 128 MiB를 넘습니다. 길이나 방향 수를 줄이세요." },
    { "Spatial archive exceeds 128 MiB coefficient budget.", "저장할 필터가 한도 128 MiB를 넘습니다. 길이나 방향 수를 줄이세요." },
    { "Spatial archive checksum failed.", "저장된 공간 필터 파일이 손상되었습니다." },
    { "Unsupported spatial archive format.", "지원하지 않는 공간 필터 파일입니다." },
    { "Unsupported spatial archive version.", "지원하지 않는 버전의 공간 필터 파일입니다." },
    { "Could not write the spatial archive temporary file.", "공간 필터 파일을 저장하지 못했습니다. 저장 위치의 여유 공간과 권한을 확인하세요." },
    { "Could not replace the spatial archive file.", "공간 필터 파일을 바꿔 저장하지 못했습니다. 저장 위치의 권한을 확인하세요." },
    { "Room settings changed; regenerate the complete spatial graph.", "공간 설정이 바뀌었습니다. 필터를 처음부터 다시 준비하세요." },

    // Engine installation
    { "Mix changed during spatial generation. Apply again.", "필터를 준비하는 중에 출력 배정이 바뀌었습니다. 다시 적용하세요." },
    { "Outputs changed while preparing the routing matrices. Apply again.", "준비하는 중에 출력 배정이 바뀌었습니다. 다시 적용하세요." },
    { "Finish measurement before changing spatial processing.", "측정을 끝낸 뒤 공간 처리를 바꾸세요." },
    { "Finish measurement before changing output routing.", "측정을 끝낸 뒤 출력 배정을 바꾸세요." },
    { "The device cancelled the spatial mode publication.", "오디오 장치 상태가 바뀌어 공간 처리 전환을 취소했습니다. 다시 적용하세요." },
    { "A spatial mode transition is still completing{*}", "이전 공간 처리 전환이 아직 끝나지 않았습니다. 잠시 후 다시 적용하세요." },
    { "A spatial transition is still completing{*}", "이전 공간 처리 전환이 아직 끝나지 않았습니다. 잠시 후 다시 적용하세요." },
    { "An output-matrix transition is still completing{*}", "이전 출력 필터 전환이 아직 끝나지 않았습니다. 잠시 후 다시 적용하세요." },
    { "A playback transition is still completing{*}", "이전 재생 전환이 아직 끝나지 않았습니다. 잠시 후 다시 적용하세요." },
    { "Prepared spatial graph does not match device capacity.", "준비한 필터가 현재 오디오 장치의 출력 수·버퍼·샘플레이트와 맞지 않습니다. 48 kHz인지 확인하고 다시 적용하세요." },
    { "Prepared output matrices do not match the current device capacity.", "준비한 출력 필터가 현재 오디오 장치의 출력 수나 버퍼와 맞지 않습니다. 다시 적용하세요." },
    { "The prepared spatial graph has no BUS1/BUS2 output matrices.", "준비한 공간 필터에 출력 연결이 없습니다. 다시 적용하세요." },
    { "Disable physical speaker XTC before using matrix correction{*}", "스피커 XTC를 끈 뒤 출력 행렬 보정을 사용하세요." },
    { "Select Headphones / Virtual speaker XTC to prepare this simulation.", "이 가상 룸을 준비하려면 헤드폰 출력과 가상 스피커 XTC를 선택하세요." },
    { "Playback changed before headphone EQ calibration. Apply again.", "헤드폰 EQ의 음량을 맞추기 전에 재생 설정이 바뀌었습니다. 다시 적용하세요." },
    { "No non-silent routed reference; automatic gain is unavailable.", "출력으로 가는 소리가 없어 음량 보정을 계산할 수 없습니다. 출력 배정을 확인하세요." },
    { "RMS reference exceeds its 192 MiB preparation budget.", "음량 보정 계산이 메모리 한도(192 MiB)를 넘습니다. 필터 길이를 줄이세요." },
    { "A physical response FIR has not finished installing.", "출력 필터를 아직 설치하는 중입니다. 잠시 후 다시 적용하세요." },
    { "An output FIR has not finished installing.", "출력 필터를 아직 설치하는 중입니다. 잠시 후 다시 적용하세요." },

    // Headphone correction
    { "Post EQ manual banks require finite gain, at most 32 stable PEQ bands, 10..21600 Hz and Q 0.1..100.", "수동 EQ는 채널마다 32개 이하, 주파수 10~21600 Hz, Q 0.1~100이어야 합니다." },
    { "Invalid headphone inverse range, smoothing, gain limits, file path or 1..24-band budget.", "헤드폰 EQ의 보정 범위·평활화·증감 한도·파일 위치·필터 수(1~24) 중 올바르지 않은 값이 있습니다." },
    { "Headphone reference identity, provenance or path is too long.", "기준 헤드폰 이름이나 측정 설명, 파일 위치가 너무 깁니다." },
    { "Personal reference conversion needs both measurements, the same reference headphone identity, and the shared site / measurement setup.", "개인 기준 변환에는 두 측정 파일과 기준 헤드폰 이름, 측정 사이트·장비 정보가 모두 필요합니다." },
    { "Personal reference conversion uses the personal ear-microphone flat target.{*}", "개인 기준 변환은 귀 마이크 평탄 목표를 사용합니다. 사이트 목표와 변환 곡선을 먼저 지우세요." },
    { "Personal frontal correction requires both embedded reference measurements.", "개인 정면 보정에는 정면 측정과 헤드폰 측정이 모두 필요합니다." },
    { "Personal frontal correction requires Separate L/R, an ordinary stereo input declaration, and no site-reference estimate, common target or legacy transfer.", "개인 정면 보정에는 좌우 개별 보정과 일반 스테레오 입력 확인이 필요합니다. 사이트 기준 추정, 공통 목표, 변환 곡선은 함께 쓸 수 없습니다." },
    { "Personal frontal correction supports declared ordinary stereo through Spatial Bypass only.{*}", "개인 정면 보정은 공간 처리를 우회한 일반 스테레오에서만 사용할 수 있습니다. 이전 보정을 유지합니다." },
    { "Target/transfer curve must be an existing text file of at most 1 MiB.", "목표·변환 곡선은 1 MiB 이하의 텍스트 파일이어야 합니다." },
    { "Target/transfer frequencies must increase strictly; dB and frequency values must be finite and bounded.", "목표·변환 곡선의 주파수는 작은 값부터 순서대로 커져야 하고 dB 값이 올바라야 합니다." },
    { "Target/transfer curve needs at least two frequency/dB rows.", "목표·변환 곡선에는 주파수와 dB가 두 줄 이상 필요합니다." },
    { "Headphone CSV/TXT must exist and be at most 1 MiB.", "헤드폰 CSV·TXT 파일이 없거나 1 MiB를 넘습니다." },
    { "Missing headphone CSV field.", "헤드폰 CSV에 빈 칸이 있습니다." },
    { "Headphone magnitude requires strictly increasing finite Hz and finite dB (no duplicate rows).", "헤드폰 측정의 주파수는 겹치지 않고 작은 값부터 순서대로 커져야 하고 dB 값이 올바라야 합니다." },
    { "Headphone magnitude requires at least two rows.", "헤드폰 측정에는 두 줄 이상이 필요합니다." },
    { "Personal reference must be a 48 kHz mono/stereo WAV or Hz,leftDb[,rightDb] CSV.{*}", "개인 기준은 48 kHz 모노·스테레오 WAV나 Hz,leftDb[,rightDb] CSV여야 합니다. 여러 채널 WAV에서는 양쪽 귀만 먼저 내보내세요." },
    { "Could not read the personal reference measurement.", "개인 기준 측정 파일을 읽지 못했습니다." },
    { "Silent personal reference cannot define a conversion.", "개인 기준 측정에 소리가 없습니다." },
    { "Invalid or unsupported post-EQ settings; existing settings were preserved.", "헤드폰 EQ 설정이 올바르지 않습니다. 기존 설정을 유지합니다." },
    { "The site target response must be a magnitude CSV/TXT; a personal WAV is not a site measurement.", "사이트 목표 응답은 음압 CSV·TXT여야 합니다. 개인 WAV는 사이트 측정이 아닙니다." },
    { "Reference measurements need a shared frequency range of at least one octave inside the correction range.", "보정 범위 안에서 기준 측정들의 주파수가 1옥타브 이상 겹쳐야 합니다." },
    { "Headphone profile requires an explicit 48 kHz IR file, valid ear channels and at most 262144 samples per channel.", "헤드폰 측정은 48 kHz 응답 파일이어야 합니다. 귀 채널 지정과 채널당 262144샘플 이하인지 확인하세요." },
    { "Could not read headphone IR channels.", "헤드폰 측정 파일의 채널을 읽지 못했습니다." },
    { "Headphone IR contains nonfinite samples.", "헤드폰 측정 파일에 올바르지 않은 샘플 값이 있습니다." },
    { "A silent headphone IR cannot define an inverse.", "헤드폰 측정 파일에 소리가 없습니다." },
    { "Headphone correction range contains no design samples.", "헤드폰 보정 범위가 너무 좁습니다. 범위를 넓히세요." },
    { "The reference-derived correction would boost outside measured frequency coverage.{*}", "측정하지 않은 주파수를 키우는 보정입니다. 더 넓게 측정한 기준을 쓰거나 보정 범위를 좁히세요." },
    { "The fitted headphone cascade exceeds the requested boost/cut bound; reduce the profile range or filter budget.", "헤드폰 보정이 설정한 증감 한도를 넘습니다. 보정 범위나 필터 수를 줄이세요." },
    { "Personal reference JSON exceeds the maximum nesting depth of 32.", "개인 측정 JSON의 구조가 너무 깊습니다." },
    { "Personal reference measurement contains malformed JSON.", "개인 측정 JSON의 형식이 올바르지 않습니다." },
    { "Personal reference measurement must be an existing JSON file of at most 1 MiB.", "개인 측정은 1 MiB 이하의 JSON 파일이어야 합니다." },
    { "Personal reference import failed or exceeds the 1 MiB snapshot limit.", "개인 측정 파일을 읽지 못했거나 1 MiB를 넘습니다." },
    { "Personal reference needs explicit measurement, listener, probe placement, microphone/gain identities and source description.", "개인 측정에 측정·청취자·프로브 위치·마이크·게인·출처 정보가 모두 있어야 합니다." },
    { "Each explicit ear needs 2..2048 acoustic frequency/dB points.", "양쪽 귀마다 주파수와 dB 값이 2~2048개 필요합니다." },
    { "Select distinct frontal-flat-direct and worn-headphone measurements in the correct roles.", "정면 측정 칸과 헤드폰 측정 칸에 각각 맞는 파일을 선택하세요." },
    { "Frontal/headphone measurements must match listener, fixed probe placement, microphone chain, gain reference and evidence type.", "정면 측정과 헤드폰 측정의 청취자·프로브 위치·마이크·게인 기준·자료 종류가 같아야 합니다." },
    { "All four ear responses need at least one octave of common measured coverage.", "네 응답의 측정 주파수가 1옥타브 이상 겹쳐야 합니다." },
    { "Personal reference and correction range need at least one octave of common coverage.", "개인 측정과 보정 범위의 주파수가 1옥타브 이상 겹쳐야 합니다." },

    // Squiglink
    { "Paste an HTTPS share link from a *.squig.link measurement site.", "*.squig.link 측정 사이트의 HTTPS 공유 링크를 붙여 넣으세요." },
    { "Unsupported Squiglink page path.", "지원하지 않는 Squiglink 페이지 주소입니다." },
    { "The link needs a share= list of measurements.", "링크에 공유한 측정 목록(share=)이 없습니다." },
    { "A Squiglink import needs 1 to 16 shared curves.", "Squiglink에서는 공유 곡선을 1~16개까지 가져올 수 있습니다." },
    { "Unable to read Squiglink page (HTTP {}).", "Squiglink 페이지를 읽지 못했습니다 (HTTP {1})." },
    { "Unable to download Squiglink data (HTTP {}).", "Squiglink 데이터를 내려받지 못했습니다 (HTTP {1})." },
    { "Squiglink file exceeds the 2 MiB import limit.", "Squiglink 파일이 가져오기 한도 2 MiB를 넘습니다." },
    { "Squiglink download timed out.", "Squiglink 내려받기 시간이 초과되었습니다. 다시 시도하세요." },
    { "Squiglink download interrupted.", "Squiglink 내려받기가 중간에 끊겼습니다. 다시 시도하세요." },
    { "Squiglink download was incomplete.", "Squiglink 파일을 끝까지 내려받지 못했습니다. 다시 시도하세요." },
    { "Squiglink returned an empty file.", "Squiglink에서 빈 파일을 받았습니다." },
    { "The page's configuration script is outside its supported HTTPS origin/path.", "페이지 설정 파일이 지원하는 위치에 없습니다." },
    { "Squiglink configuration was not found.", "Squiglink 설정을 찾지 못했습니다." },
    { "This Squiglink uses unsupported data paths.", "지원하지 않는 방식으로 데이터를 두는 Squiglink 사이트입니다." },
    { "This Squiglink uses a computed {*}", "지원하지 않는 방식으로 데이터를 두는 Squiglink 사이트입니다." },
    { "Squiglink measurement list was not found.", "Squiglink 측정 목록을 찾지 못했습니다." },
    { "Unsupported Squiglink measurement list.", "지원하지 않는 Squiglink 측정 목록입니다." },
    { "Squiglink curve name is too long.", "Squiglink 곡선 이름이 너무 깁니다." },
    { "Shared curve was not found in this site's list: {*}", "이 사이트의 목록에 없는 공유 곡선입니다: {1}" },
    { "Squiglink data must contain ascending Hz and finite dB; unsupported or malformed data.", "Squiglink 데이터의 주파수 순서나 dB 값이 올바르지 않습니다." },
    { "Squiglink data needs at least two frequency rows.", "Squiglink 데이터에는 두 줄 이상이 필요합니다." },
    { "Unsupported binary / UTF-16 Squiglink data.", "지원하지 않는 글자 형식의 Squiglink 데이터입니다." },
    { "Squiglink list / configuration is not valid UTF-8.", "Squiglink 목록이나 설정이 올바른 UTF-8이 아닙니다." },
    { "Select a curve from the imported link.", "가져온 링크에서 곡선을 선택하세요." },
    { "Squiglink curve file was not found.", "Squiglink 곡선 파일을 찾지 못했습니다." },
    { "Neither left nor right measurement data was found.", "왼쪽과 오른쪽 측정 데이터를 모두 찾지 못했습니다." },
    { "Left/right frequency grids differ; export matching grids from Squiglink.", "왼쪽과 오른쪽 측정의 주파수 간격이 다릅니다. 간격이 같은 파일을 내보내세요." },
    { "Target has no points inside the correction range.", "보정 범위 안에 목표 곡선의 값이 없습니다." },
    { "Relative target exceeds the supported dB range.", "목표 곡선이 지원하는 dB 범위를 넘습니다." },
    { "Unable to create the Squiglink download folder.", "Squiglink 저장 폴더를 만들지 못했습니다." },
    { "Squiglink CSV could not be saved or import was cancelled.", "Squiglink CSV를 저장하지 못했거나 가져오기를 취소했습니다." },
    { "Squiglink source metadata could not be saved.", "Squiglink 출처 정보를 저장하지 못했습니다." },
    { "Import cancelled or invalid.", "가져오기를 취소했거나 데이터가 올바르지 않습니다." },
    { "Import cancelled.", "가져오기를 취소했습니다." },

    // Impulse import
    { "Use unique directional IDs; use SKIP for an unused/LFE slot: {*}", "방향 이름이 겹치거나 올바르지 않습니다. 쓰지 않는 칸과 LFE에는 SKIP을 입력하세요: {1}" },
    { "Select 1..32 measured directions in file order.", "파일에 있는 순서대로 측정 방향을 1~32개 입력하세요." },
    { "Cannot read impulse WAV: {*}", "응답 WAV를 읽을 수 없습니다: {1}" },
    { "Impulse read failed: {*}", "응답 WAV를 끝까지 읽지 못했습니다: {1}" },
    { "Non-finite impulse sample: {*}", "응답 WAV에 올바르지 않은 샘플 값이 있습니다: {1}" },
    { "Cannot reopen impulse WAV: {*}", "응답 WAV를 다시 열 수 없습니다: {1}" },
    { "Impulse format changed during review. Review the file again.", "검토하는 중에 응답 파일이 바뀌었습니다. 파일을 다시 검토하세요." },
    { "Cannot create the imported-response folder.", "가져온 응답을 저장할 폴더를 만들지 못했습니다." },
    { "Cannot write the shortened impulse copy.", "길이를 줄인 응답을 저장하지 못했습니다." },
    { "Cannot create the shortened impulse WAV.", "길이를 줄인 응답 WAV를 만들지 못했습니다." },
    { "Could not finish the shortened impulse copy.", "길이를 줄인 응답을 끝까지 저장하지 못했습니다." },
    { "Select a measurement WAV first.", "측정 WAV를 먼저 선택하세요." },
    { "Do not stack ORIR on a virtual audition response.", "가상 청취 응답에는 ORIR을 연결할 수 없습니다." },
    { "Off-centre BRIR needs its own verified omni position. Import BRIR alone.", "중앙이 아닌 위치의 BRIR에는 같은 위치의 ORIR이 필요합니다. BRIR만 가져오세요." },
    { "BRIR and ORIR measurements contain different direction sets.", "BRIR과 ORIR의 측정 방향이 서로 다릅니다." },
    { "BRIR and ORIR direction IDs do not match.", "BRIR과 ORIR의 방향 이름이 서로 다릅니다." },
    { "Missing speaker room geometry.", "스피커 위치 정보가 없습니다." },
    { "BRIR and ORIR physical speaker geometry does not match.", "BRIR과 ORIR의 스피커 위치가 서로 다릅니다." },
    { "Invalid default speaker distance.", "기본 스피커 거리가 올바르지 않습니다." },
    { "Select the folder containing FL.wav / FL_omni.wav etc.", "FL.wav, FL_omni.wav 같은 파일이 있는 폴더를 선택하세요." },
    { "Select BRIR, ORIR, or both. No matching response files were found.", "BRIR이나 ORIR 파일을 선택하세요. 이름이 맞는 응답 파일을 찾지 못했습니다." },
    { "Explicit channel lists need one 1-based WAV index per direction/slot (1..64).", "채널 목록에는 방향마다 WAV 채널 번호(1~64)를 하나씩 입력하세요." },
    { "Use explicit indices when BRIR and ORIR share one WAV.", "BRIR과 ORIR이 한 WAV에 있으면 채널 번호를 직접 지정하세요." },
    { "WAV must contain 1..64 channels.", "WAV는 1~64채널이어야 합니다." },
    { "Selected WAV channel is outside {*}", "선택한 채널이 파일에 없습니다: {1}" },
    { "Left and right ears must use different WAV channels.", "왼쪽 귀와 오른쪽 귀에 서로 다른 WAV 채널을 지정하세요." },
    { "No reviewed batch to attach.", "연결할 응답이 없습니다. 파일을 먼저 확인하세요." },
    { "Invalid reviewed response mapping; draft unchanged.", "응답 배치가 올바르지 않습니다. 기존 연결은 그대로입니다." },
    { "ORIR-only import needs an existing BRIR for {*}", "ORIR만 가져오려면 이 방향의 BRIR이 먼저 있어야 합니다: {1}" },
    { "Too many virtual responses.", "연결한 응답이 너무 많습니다." },
    { "ORIR geometry differs from the retained BRIR; draft unchanged.", "ORIR의 스피커 위치가 연결된 BRIR과 다릅니다. 기존 연결은 그대로입니다." },
    { "Missing existing BRIR for {*}", "이 방향에 연결된 BRIR이 없습니다: {1}" },
    { "Project measurement banks require managed asset extraction in the import window.", "프로젝트에 든 측정 묶음은 가져오기 창에서 여세요." },
    { "Choose the exported WAV beside layout-response.json, or select an explicit measurement profile / custom order.", "layout-response.json과 같은 폴더의 WAV를 선택하거나 채널 순서를 직접 지정하세요." },
    { "This is not a room-response measurement manifest.", "선택한 배치 표가 측정 응답용이 아닙니다." },
    { "Virtual audition responses cannot define physical geometry.", "가상 청취 응답으로 실제 스피커 위치를 정할 수 없습니다." },
    { "Cannot open the selected response WAV.", "선택한 응답 WAV를 열 수 없습니다." },
    { "Manifest does not match the selected WAV's name, channels, length or sample rate.", "배치 표와 선택한 WAV의 이름·채널 수·길이·샘플레이트가 서로 다릅니다." },
    { "Manifest has an incomplete channel table.", "배치 표의 채널 목록이 일부 빠져 있습니다." },
    { "Channel index or direction is invalid or duplicated.", "배치 표의 채널 번호나 방향이 올바르지 않거나 겹칩니다." },
    { "Select a BRIR ear-pair export or an ORIR mono export as appropriate.", "BRIR 칸에는 양쪽 귀 응답을, ORIR 칸에는 모노 응답을 선택하세요." },
    { "No directional responses found.", "방향이 있는 응답을 찾지 못했습니다." },
    { "A direction is missing an ear or ORIR channel.", "귀 채널이나 ORIR 채널이 빠진 방향이 있습니다." },
    { "Select a measured response WAV beside its layout-response.json.", "layout-response.json과 같은 폴더의 측정 WAV를 선택하세요." },

    // Renderer package and headphone presets
    { "Renderer package is missing or exceeds 1 MiB.", "프리셋 파일이 없거나 1 MiB를 넘습니다." },
    { "Cannot read renderer package.", "프리셋 파일을 읽을 수 없습니다." },
    { "Unsupported renderer package schema/rate/coordinates.", "지원하지 않는 형식이나 샘플레이트의 프리셋입니다." },
    { "Response paths must remain inside the package.", "프리셋의 응답 파일은 프리셋 폴더 안에 있어야 합니다." },
    { "Response file is missing or exceeds package bounds.", "프리셋의 응답 파일이 없거나 한도를 넘습니다." },
    { "Expected 48 kHz Float32 stereo, 64..131072 samples: {*}", "프리셋의 응답은 48 kHz Float32 스테레오, 64~131072샘플이어야 합니다: {1}" },
    { "Silent response: {*}", "소리가 없는 응답입니다: {1}" },
    { "Enter a short preset name without path characters.", "프리셋 이름을 짧게 입력하세요. / 같은 문자는 쓸 수 없습니다." },
    { "Preset names cannot contain control characters.", "프리셋 이름에 제어 문자를 쓸 수 없습니다." },
    { "That preset exists. Use a new name to retain both versions.", "같은 이름의 프리셋이 있습니다. 둘 다 남기려면 다른 이름을 입력하세요." },
    { "Cannot create the headphone preset asset folder.", "헤드폰 프리셋 폴더를 만들지 못했습니다." },
    { "Preset response is missing or exceeds 64 MiB: {*}", "프리셋의 응답 파일이 없거나 64 MiB를 넘습니다: {1}" },
    { "Cannot publish this preset. The name may already exist.", "프리셋을 저장하지 못했습니다. 같은 이름이 있는지 확인하세요." },
    { "Invalid headphone preset file.", "헤드폰 프리셋 파일이 올바르지 않습니다." },
    { "Unsupported headphone preset.", "지원하지 않는 헤드폰 프리셋입니다." },
    { "Invalid preset asset table.", "프리셋의 파일 목록이 올바르지 않습니다." },
    { "Invalid preset response reference.", "프리셋의 응답 파일 연결이 올바르지 않습니다." },
    { "Preset response must be inside its own direct asset folder.", "프리셋의 응답 파일은 그 프리셋 폴더 안에 있어야 합니다." },
    { "Headphone preset response is missing or changed: {*}", "헤드폰 프리셋의 응답 파일이 없거나 바뀌었습니다: {1}" },
    { "Preset has an unverified response path.", "프리셋에 확인되지 않은 응답 파일이 있습니다." },

    // Model file, analysis and plugins
    { "Cannot open .sparchrtf", "HRTF 모델 파일을 열 수 없습니다." },
    { "Cannot read artifact", "HRTF 모델 파일을 읽을 수 없습니다." },
    { "Artifact SHA256 mismatch", "HRTF 모델 파일이 손상되었습니다." },
    { "Invalid artifact magic", "HRTF 모델 파일이 아닙니다." },
    { "Unsupported artifact schema/endian", "지원하지 않는 형식의 HRTF 모델 파일입니다." },
    { "The full model exceeds prepared grid capacity; no response is shortened.", "HRTF 모델이 지원 범위(48 kHz, 기준 512샘플, 16384샘플 이하)를 벗어났습니다. 응답을 자르지 않았습니다." },
    { "Preparation Analysis uses the measured raw BRIR headphone pipeline.", "준비 분석은 측정한 BRIR을 쓰는 헤드폰 재생에서만 사용할 수 있습니다." },
    { "No non-LFE BRIR directions selected for Analysis.", "분석할 BRIR 방향이 없습니다. LFE가 아닌 방향을 연결하세요." },
    { "Plugin rejected the requested input/output layout. Select its supported bus sizes.", "플러그인이 선택한 입출력 채널 수를 지원하지 않습니다. 지원하는 채널 수를 선택하세요." },
    { "The plugin has no audio input/output bus.", "오디오 입출력이 없는 플러그인입니다." },
    { "Plugin latency is outside the supported range.", "플러그인의 지연 시간이 지원 범위를 벗어났습니다." },

    // Windows input format (shown beside the listening controls)
    { "{} ch / {} Hz / {} bit; spatial Off", "{1}채널 / {2} Hz / {3}비트 · Windows 공간 음향 끔" },
    { "{} ch / {} Hz / {} bit; spatial Dolby Home Theater", "{1}채널 / {2} Hz / {3}비트 · Windows 공간 음향 Dolby Home Theater" },
    { "{} ch / {} Hz / {} bit; spatial other/transitioning", "{1}채널 / {2} Hz / {3}비트 · Windows 공간 음향 전환 중이거나 다른 방식" },
    { "Readback: {>}", "다시 읽은 결과: {1}" },
    { "SPARC Virtual AVR is not active. Select it as the input and connect it first.", "SPARC 가상 AVR이 꺼져 있습니다. 입력으로 선택하고 먼저 연결하세요." },
    { "Multiple SPARC endpoints; select a single installed device first", "SPARC 장치가 여러 개입니다. 하나만 남기고 다시 시도하세요." },
    { "SPARC endpoint is absent from Windows Runtime enumeration", "Windows에서 SPARC 장치를 찾지 못했습니다. 장치를 다시 연결하세요." },
    { "SPARC endpoint changed; refresh before applying", "SPARC 장치가 바뀌었습니다. 다시 적용하세요." },
    { "A different spatial provider is active. Select Off or Dolby Home Theater in Windows sound before changing SPARC format.", "다른 공간 음향이 켜져 있습니다. Windows 소리 설정에서 끔이나 Dolby Home Theater를 선택한 뒤 다시 시도하세요." },
    { "Concurrent Windows audio change; preserving actual state", "Windows 소리 설정이 동시에 바뀌어 현재 상태를 유지합니다." },
    { "Windows audio configuration changed; refresh and retry", "Windows 소리 설정이 바뀌었습니다. 다시 시도하세요." },
    { "Input format request cancelled", "입력 형식 변경을 취소했습니다." },
    { "SPARC did not accept the exact requested format; no change", "SPARC 장치가 선택한 형식을 지원하지 않아 바꾸지 않았습니다." },
    { "Original SPARC format restoration did not verify; inspect Windows sound", "이전 입력 형식으로 돌아갔는지 확인하지 못했습니다. Windows 소리 설정을 확인하세요." },
    { "Original SPARC format restoration failed{*}", "이전 입력 형식으로 되돌리지 못했습니다. Windows 소리 설정을 확인하세요." },
    { "Windows did not activate Dolby Home Theater. Original format restored. Enable Home Theater in Windows sound, then retry.", "Dolby Home Theater가 켜지지 않아 이전 형식으로 되돌렸습니다. Windows 소리 설정에서 Home Theater를 켠 뒤 다시 시도하세요." },
    { "Windows kept its spatial provider active. Original format restored. Select spatial sound Off in Windows sound, then retry PCM.", "Windows 공간 음향이 꺼지지 않아 이전 형식으로 되돌렸습니다. Windows 소리 설정에서 공간 음향을 끈 뒤 PCM을 다시 선택하세요." },
    { "Windows readback differs from requested format/provider. Actual state shown; no rollback over unexpected edits.", "Windows의 실제 형식이 선택한 형식과 다릅니다. 실제 상태를 표시하며 되돌리지 않았습니다." },
    { "Windows rejected SPARC input format{*}", "Windows가 선택한 입력 형식을 받아들이지 않았습니다." },
    { "Windows input format control is available on Windows only.", "Windows 입력 형식은 Windows에서만 바꿀 수 있습니다." },
    { "Windows input query failed unexpectedly.", "Windows 입력 형식을 확인하는 중 오류가 생겼습니다." },
    { "Could not start Windows input worker.", "Windows 입력 형식 확인을 시작하지 못했습니다." },

    { "Spatial archive load failed: {>}", "저장된 공간 필터를 불러오지 못했습니다. {1}" },
    { "Spatial archive save failed: {>}", "공간 필터를 저장하지 못했습니다. {1}" },
    { "BRIR QA: {>}", "BRIR 확인 실패: {1}" }
};

// Only sentences a listener can act on or check. Method notes (HRTF interpolation,
// FDN, FFT grids, generator JSON) stay in their original form below the heading.
inline constexpr Entry reportLines[]
{
    { "Conditioned BRIR source / retained virtual XTC preparation, compiled into the Scene endpoint plan.", "BRIR 준비와 가상 XTC를 공간 필터에 합쳤습니다." },
    { "BRIR length limit: {} samples ({} ms at {} kHz), measured from file start. Longer tails are cut without fading; shorter files are unchanged.", "BRIR 재생 길이 한도: {1}샘플 ({2} ms, {3} kHz). 파일 처음부터 세며, 더 긴 뒷부분은 페이드 없이 자르고 짧은 파일은 그대로 둡니다." },
    { "{w}: tail truncated from {} to {} samples.", "{1}: 뒷부분을 잘랐습니다. {2} → {3}샘플" },
    { "Measured response retained; no extra early/late room is added.", "측정 응답을 그대로 사용합니다. 초기 반사나 후기 잔향을 더하지 않습니다." },
    { "Scene accepts decoded PCM with BED, object and LFE identities. Virtual AVR input reports its actual transport and decoder support separately.", "디코딩한 PCM을 BED·오브젝트·LFE로 구분해 받습니다. 가상 AVR의 실제 입력 형식은 따로 표시합니다." },
    { "Scene -> complete float-PCM endpoints -> output calibration/protection -> device PCM. No original-input auxiliary feeds.", "입력 배치 → 공간 필터 → 출력 보정·보호 → 장치. 원본 입력을 따로 섞지 않습니다." },
    { "Directional interpolation uses non-negative unit-sum weights; movement ramps for {} ms. Bass LR4 crossover {} Hz; LFE low-pass {} Hz. SUB shares use equal electrical energy; acoustic multi-sub optimization remains a calibration responsibility.", "방향 이동은 {1} ms에 걸쳐 전환합니다. 저역 크로스오버 LR4 {2} Hz, LFE 저역 통과 {3} Hz. SUB에는 같은 전기 에너지를 나누며, 서브우퍼 사이의 음향 최적화는 룸 보정에서 합니다." },
    { "Speaker geometry changes require a new plan. Room/output correction and physical XTC must describe the same effective plant; joint optimization is not inferred from electrical routing.", "스피커 위치를 바꾸면 필터를 다시 준비해야 합니다. 룸 보정과 스피커 XTC는 같은 스피커 상태에서 측정해야 합니다." },
    { "Field source: processed effective-original BRIR and ORIR enter Direct/Early/Late preparation. Output correction follows the selected adapter.", "준비한 BRIR·ORIR로 직접음·초기 반사·후기 잔향을 만들고, 선택한 출력의 보정을 그 뒤에 적용합니다." },
    { "Native speaker field: no added ambience.", "실제 스피커 재생: 공간을 더하지 않습니다." },
    { "Stereo target: no added spatial field.", "스테레오 재생: 공간을 더하지 않습니다." },
    { "Built-in SOFA HRTF; fully parametric directional field.", "내장 HRTF를 사용하며 공간은 모두 계산으로 만듭니다." },
    { "Directional Direct/Early/Late field; all Scene sources, including LFE, use the same room recipe.", "방향별 직접음·초기 반사·후기 잔향 음장입니다. LFE를 포함한 모든 입력이 같은 공간 설정을 사용합니다." },
    { "Early/Late energy is relative to each unit directional input. No measured HRTF is applied to physical speakers.", "초기 반사와 후기 잔향의 크기는 방향별 입력 기준입니다. 실제 스피커에는 측정 HRTF를 적용하지 않습니다." },
    { "Surviving geometric Early path centres {} ms; greatest cluster attenuation {} dB. Filter/HRTF phase and actual response peaks are inspected separately.", "초기 반사 도착 {1} ms, 가장 많이 줄어든 묶음 {2} dB. 필터와 HRTF의 위상, 실제 응답의 봉우리는 따로 확인합니다." },
    { "Separate room reference is stored; inactive without Early/Late.", "별도 방 기준은 저장만 되어 있습니다. 초기 반사나 후기 잔향이 있어야 사용합니다." },
    { "Separate room reference is stored; inactive outside measured Scene rendering.", "별도 방 기준은 저장만 되어 있습니다. 측정 BRIR을 쓰는 공간 재생에서만 사용합니다." },
    { "Separate room reference is stored; inactive for speaker or virtual-XTC playback.", "별도 방 기준은 저장만 되어 있습니다. 스피커나 가상 XTC 재생에서는 사용하지 않습니다." },
    { "Separate room reference is stored; inactive for modelled or built-in HRTF rendering.", "별도 방 기준은 저장만 되어 있습니다. 모델 BRIR이나 내장 HRTF 재생에서는 사용하지 않습니다." },
    { "Separate decoder reference is stored but inactive; an eligible measured Scene with active Early/Late is required.", "별도 방 기준은 저장만 되어 있습니다. 측정 BRIR과 초기 반사·후기 잔향을 함께 쓸 때만 사용합니다." },
    { "{w}: frequency-dependent direct-dominant base; residual late-energy change {} dB.{*}", "{1}: 주파수별 잔향 감쇠로 직접음을 만들었습니다. 후기 에너지 변화 {2} dB" },
    { "{w}: direct L/R {}/{}, protected prefix {} samples; total energy {} dB; late energy {} dB.{*}", "{1}: 직접음 왼쪽/오른쪽 {2}/{3}샘플, 보호한 앞부분 {4}샘플, 전체 에너지 {5} dB, 후기 에너지 {6} dB" },
    { "{w}: synthesis decoder removed {} recording-prefix samples ({} dB of original energy); ITD {} samples.{*}", "{1}: 음장 계산에서 앞부분 {2}샘플을 제거했습니다 (원래 에너지의 {3} dB). 귀 사이 시간차 {4}샘플" },
    { "{w}: synthesis decoder removed {} recording-prefix samples ({} dB of reference-source energy). Audible Direct ITD {} samples.{*}", "{1}: 음장 계산에서 앞부분 {2}샘플을 제거했습니다 (기준 응답 에너지의 {3} dB). 직접음의 귀 사이 시간차 {4}샘플" },
    { "{w}: separate linked-short measured decoder from pre-room-ETC source; audible Direct base retained before common output gain. This is not an anechoic HRIR estimate.", "{1}: 초기 반사·후기 잔향에 별도의 짧은 측정 기준을 사용하고 직접음은 그대로 둡니다. 무향 HRIR 추정값이 아닙니다." },
    { "Processing order: frequency-dependent decay -> XTC.", "처리 순서: 주파수별 잔향 감쇠 → XTC" },
    { "Processing order: bass replacement -> frequency-dependent decay -> XTC. Replaced bass is included in decay within the target validity band; no crossover-based exemption.", "처리 순서: 저역 교체 → 주파수별 잔향 감쇠 → XTC. 교체한 저역도 목표가 유효한 대역에서는 감쇠합니다." },
    { "Measured target validity {} Hz, with {}/{}-octave band-edge ramps. No measured decay goal is inferred outside this range.", "잔향 목표가 유효한 범위: {1} Hz. 경계는 {2}/{3}옥타브에 걸쳐 이어지며 범위 밖의 목표는 추정하지 않습니다." },
    { "Direct sound protection, strength and optional attenuation cap are unchanged. XTC, when enabled, is generated from the same processed BRIR used for room playback.", "직접음 보호, 강도, 감쇠 한도는 그대로입니다. XTC를 켜면 재생에 쓰는 것과 같은 준비된 BRIR로 만듭니다." },

    { "Prefix analysis source: no active bass replacement response", "앞부분 분석: 저역 교체 응답을 사용하지 않습니다." },
    { "Prefix analysis source: {w} | WAV channel {}", "앞부분 분석에 쓴 저역 응답: {1}, WAV 채널 {2}" },
    { "Filter recording-prefix latency: Preserve. {} kHz; retained samples are exact, without a fade or level change.", "응답 앞부분: 원본 유지. {1} kHz, 남긴 샘플은 페이드나 음량 변화 없이 그대로입니다." },
    { "Filter recording-prefix latency: Suggest only. {} kHz; retained samples are exact, without a fade or level change.", "응답 앞부분: 제안만. {1} kHz, 남긴 샘플은 페이드나 음량 변화 없이 그대로입니다." },
    { "Filter recording-prefix latency: Automatic. {} kHz; retained samples are exact, without a fade or level change.", "응답 앞부분: 자동 제거. {1} kHz, 남긴 샘플은 페이드나 음량 변화 없이 그대로입니다." },
    { "Filter recording-prefix latency: Manual. {} kHz; retained samples are exact, without a fade or level change.", "응답 앞부분: 직접 지정. {1} kHz, 남긴 샘플은 페이드나 음량 변화 없이 그대로입니다." },
    { "{w}: original direct peak {} samples / {} ms, onset {}, SNR {} dB.", "{1}: 원본 직접음 최대점 {2}샘플 / {3} ms, 시작점 {4}샘플, 신호 대 잡음비 {5} dB" },
    { "{w}: untrusted direct arrival; {>}", "{1}: 직접음을 확인하지 못했습니다. {2}" },
    { "BRIR automatic trim skipped: every ear/direction must have trusted direct-arrival evidence. No onset or common trim was invented.", "BRIR 앞부분을 자동으로 제거하지 않았습니다. 모든 방향의 양쪽 귀에서 직접음을 확인해야 합니다." },
    { "Bass replacement response: global absolute peak {} samples / {} ms. Pre-peak energy / total {} dB. This includes any recorded early response; it is not proof of FIR pre-ringing alone.", "저역 교체 응답: 최대점 {1}샘플 / {2} ms, 최대점 앞 에너지 {3} dB. 녹음된 초기 응답이 포함된 값이며 프리링잉만을 뜻하지 않습니다." },
    { "Response-checked bass prefix suggestion: {} samples / {} ms; remaining pre-peak {} ms.", "저역 응답 앞부분 제거 제안: {1}샘플 / {2} ms. 최대점 앞에 {3} ms가 남습니다." },
    { "Target independent direct-arrival evidence: onset {}, peak {} samples.", "저역 응답의 직접음: 시작점 {1}샘플, 최대점 {2}샘플" },
    { "No target supplied; target trim is inactive.", "저역 교체 응답이 없어 그 앞부분은 제거하지 않습니다." },
    { "Suggested BRIR common prefix removal: {} samples / {} ms; target: {} samples / {} ms.", "앞부분 제거 제안: BRIR 공통 {1}샘플 / {2} ms, 저역 응답 {3}샘플 / {4} ms" },
    { "Applied BRIR common prefix removal: {} samples / {} ms; target: {} samples / {} ms.", "적용한 앞부분 제거: BRIR 공통 {1}샘플 / {2} ms, 저역 응답 {3}샘플 / {4} ms" },
    { "Removed BRIR prefix energy / original total: {} dB (worst individual ear {} dB; zero removal shown as <= {} dB).", "제거한 BRIR 앞부분의 에너지: 전체의 {1} dB (가장 큰 귀 {2} dB). 제거하지 않으면 {3} dB 이하로 표시합니다." },
    { "Removed target prefix energy / original total: {} dB.", "제거한 저역 응답 앞부분의 에너지: 전체의 {1} dB" },
    { "Remaining earliest BRIR direct peak: {} samples / {} ms. All inter-ear and inter-direction sample offsets are unchanged.", "남은 BRIR의 가장 이른 직접음: {1}샘플 / {2} ms. 귀 사이와 방향 사이의 시간차는 그대로입니다." },
    { "Remaining target global peak: {} samples / {} ms.", "남은 저역 응답의 최대점: {1}샘플 / {2} ms" },
    { "Remaining BRIR direct time origin unknown; recordings retained with zero common trim.", "BRIR의 직접음 시점을 알 수 없어 앞부분을 제거하지 않고 그대로 사용합니다." },
    { "This is recording-prefix/reference time, not device latency, inverse modelling delay, convolution block latency, generation time or filter-install warmup. Omni responses and source files are unchanged.", "이 값은 녹음 앞부분의 시간입니다. 장치 지연, 모델링 지연, 필터 처리 지연, 생성 시간은 포함하지 않습니다. ORIR과 원본 파일은 바꾸지 않습니다." },
    { "Latency analysis only: installed audio and configuration are unchanged.", "앞부분만 분석했습니다. 재생 중인 소리와 설정은 그대로입니다." },
    { "Direct alignment ON: feature correspondence -> bass.", "직접음 정렬: 켬. 정렬한 뒤 저역을 처리합니다." },
    { "BRIR source preparation OFF: exact retained samples.", "BRIR 준비: 끔. 원본 샘플을 그대로 사용합니다." },
    { "Final maximum retained support {} samples ({} s); response peak {}, maximum single-path L1 {}. No output normalisation. Digital matching is not SPL calibration; FDW is not a physical anechoic measurement.", "준비한 응답의 최대 길이 {1}샘플 ({2}초), 최대값 {3}, 한 응답의 절댓값 합 최대 {4}. 음량을 맞추지 않으며 음압(SPL) 보정이 아닙니다." },
    { "Effective original prepared before source MIMO; recorded scale and declared source timing retained.", "소스 MIMO를 적용하기 전의 응답입니다. 녹음된 음량과 시간 기준을 유지합니다." },
    { "One target bridge gain for selected set: {} dB; common delay {} samples (prefix lead {} + FIR {}); full output support {} samples. Original ear peak offsets retained in target placement.", "저역 교체 음량 {1} dB, 공통 지연 {2}샘플 (앞부분 {3} + 필터 {4}), 전체 길이 {5}샘플. 귀 사이의 원래 시간차를 유지합니다." },
    { "One target bridge gain for selected set: {} dB; common delay {} samples (prefix lead {} + FIR {}); full output support {} samples. Aligned detected ear peaks used for target placement.", "저역 교체 음량 {1} dB, 공통 지연 {2}샘플 (앞부분 {3} + 필터 {4}), 전체 길이 {5}샘플. 정렬한 양쪽 귀의 직접음에 맞춥니다." },
    { "Headphone room: retained BRIR sample-zero timing and recorded scale; no independent ear/path alignment or normalization.", "헤드폰 가상 룸: BRIR의 시간 기준과 녹음된 음량을 유지합니다. 귀별로 따로 맞추지 않습니다." },
    { "Anechoic-like ETC decay is off: supplied BRIR samples are unchanged.", "잔향 감쇠: 끔. BRIR을 그대로 사용합니다." },
    { "Speaker Virtualization; Stereo XTC is off.", "가상 스피커 재생, 스테레오 XTC는 끔" },
    { "Speaker Virtualization: retained BRIR coefficients and L/R timing are unchanged; selected gain and Headphone EQ follow rendering.", "가상 스피커 재생: BRIR과 좌우 시간차를 그대로 사용하고 음량과 헤드폰 EQ를 그 뒤에 적용합니다." },
    { "Prepared target length {} samples ({} s); final room transfer {} samples ({} s). Float coefficients {} MiB; about {} complex multiply-adds per {}-sample block, excluding FFT/Upmix. Prepared memory/compute budgets are checked before installation; this is not a measured CPU percentage.", "준비한 필터 길이 {1}샘플 ({2}초), 가상 룸 전달 {3}샘플 ({4}초). 필터 메모리 {5} MiB, {7}샘플마다 복소 곱셈·덧셈 약 {6}회 (FFT·업믹스 제외). 설치 전에 한도를 확인하며 실제 CPU 사용률이 아닙니다." },
    { "Scene input -> selected BRIR layout -> Headphone EQ.", "입력 배치 → 선택한 BRIR → 헤드폰 EQ" },
    { "Stereo ear input -> XTC -> simulated FL/FR BRIR -> Headphone EQ.", "스테레오 → XTC → 가상 FL·FR BRIR → 헤드폰 EQ" },
    { "Stereo L/R -> virtual XTC C -> same processed FL/FR speaker BRIR H -> Headphone EQ. Complete H*C includes all four ear paths; no physical XTC is applied.", "스테레오 → 가상 XTC(C) → 준비한 FL·FR BRIR(H) → 헤드폰 EQ. H×C는 양쪽 귀로 가는 네 전달을 모두 포함하며 스피커 XTC는 적용하지 않습니다." },
    { "Common target -> virtual XTC C -> measured FL/FR BRIR H -> headphone correction. H*C is compiled once; physical XTC is inactive.", "공통 음장 → 가상 XTC(C) → 측정 FL·FR BRIR(H) → 헤드폰 보정. H×C는 한 번만 계산하며 스피커 XTC는 사용하지 않습니다." },
    { "One imported FL/FR BRIR set: playback H retained; XTC design response = full response. Audition is retained H * C(design response). No separate virtual-XTC measurement import.", "가져온 FL·FR BRIR 한 벌을 재생과 가상 XTC 설계에 함께 사용합니다. XTC 설계 응답: 전체" },
    { "One imported FL/FR BRIR set: playback H retained; XTC design response = short linked-ear gate. Audition is retained H * C(design response). No separate virtual-XTC measurement import.", "가져온 FL·FR BRIR 한 벌을 재생과 가상 XTC 설계에 함께 사용합니다. XTC 설계 응답: 짧은 창" },
    { "One imported FL/FR BRIR set: playback H retained; XTC design response = frequency-dependent anechoic decay. Audition is retained H * C(design response). No separate virtual-XTC measurement import.", "가져온 FL·FR BRIR 한 벌을 재생과 가상 XTC 설계에 함께 사용합니다. XTC 설계 응답: 주파수별 잔향 감쇠" },
    { "{w}: design-only ETC late energy {} dB.", "{1}: XTC 설계용 응답의 후기 에너지 변화 {2} dB" },
    { "Actual unscaled H*C peak ({} Hz-{} kHz): {} dB.", "가상 XTC 재생 응답(H×C)의 최대값 ({1} Hz~{2} kHz): {3} dB" },
    { "Stereo reference-level matching is off; native Speaker target scale retained.", "스테레오 기준 음량 맞춤: 끔. 스피커 XTC와 같은 음량을 사용합니다." },
    { "Selected stereo reference level: one common {} dB factor on C and H*C, matching total output white-noise energy of the processed FL/FR BRIR for both ears and independent inputs. This optional comparison reference is not peak limiting.", "스테레오 기준 음량 맞춤: {1} dB를 똑같이 적용해 준비한 FL·FR BRIR과 백색 잡음 에너지를 맞춥니다. 최대 출력을 제한하지는 않습니다." },
    { "Automatic local-delay search bounded by {} ms ({} samples).", "모델링 지연: 자동. {1} ms ({2}샘플)까지 찾습니다." },
    { "Manual local delay {} ms ({} samples).", "모델링 지연: 직접 지정 {1} ms ({2}샘플)" },
    { "Headphone simulation of this exact BRIR model; not a measurement of physical speaker cancellation or a guarantee of anechoic reconstruction.", "이 BRIR로 계산한 헤드폰 시뮬레이션입니다. 실제 스피커의 크로스토크 제거를 측정한 값이 아닙니다." },
    { "Headphones keep physical Speaker XTC inactive. Processed ears -> role connections / Custom Room matrix -> hardware output correction. SUB/TR use their selected original-input feeds.", "헤드폰에서는 스피커 XTC를 사용하지 않습니다. 양쪽 귀 신호 → 출력 배정·사용자 지정 연결 → 출력 보정. SUB와 TR은 선택한 원본 입력을 사용합니다." },
    { "Virtual LFE is not synthesised into the ear pair.{*}", "가상 LFE를 양쪽 귀에 합치지 않습니다. 실제 SUB와 TR은 선택한 원본 입력을 사용합니다." },
    { "Downmix worst coherent sum before selected gain: {} dB.", "다운믹스에서 신호가 모두 겹칠 때 최대 증가: {1} dB (음량 조절 전)" },
    { "Downmix worst coherent sum: {} dB; no automatic volume compensation.", "다운믹스에서 신호가 모두 겹칠 때 최대 증가: {1} dB. 음량을 자동으로 낮추지 않습니다." },
    { "Fixed RMS: combined Renderer / physical XTC / Room-output calibration is prepared by the audio engine. No separate Renderer trim.", "음량 보정: 공간 필터, 스피커 XTC, 출력 보정을 함께 계산합니다. 공간 처리에 따로 적용하는 음량 조절은 없습니다." },
    { "Fixed RMS v1: engine calibrates the actual selected field/EQ/XTC and Room/output filters together against independent equal-power {} Hz-{} kHz input channels. One common makeup gain including TR; TR is excluded only from the electrical reference-power estimate. Not an acoustic or programme loudness guarantee.", "음량 보정: 선택한 음장·EQ·XTC·출력 필터를 함께, 채널마다 크기가 같고 서로 독립인 {1} Hz~{2} kHz 신호로 맞춥니다. TR을 포함해 모든 출력에 같은 값을 적용합니다 (기준 전력 계산에서는 TR 제외). 실제 청취 음량이나 프로그램 음량을 보장하지 않습니다." },
    { "Virtual-field XTC: {} virtual directions -> two target ears -> measured FL/FR actuator pair. Additional physical speakers are not jointly driven by this stereo bank. Physical XTC is compiled once.", "가상 음장 XTC: 가상 방향 {1}개 → 양쪽 귀 → 측정한 FL·FR 스피커. 다른 스피커는 함께 구동하지 않으며 스피커 XTC는 한 번만 적용합니다." },
    { "BED direct / AVR: named BED channels map to physical speaker identities; objects render to the layout. No XTC or added field. Output bass allocation and RC remain active.", "BED 직접 출력: BED 채널은 같은 이름의 스피커로 가고 오브젝트는 스피커 배치에 맞춥니다. XTC와 공간은 더하지 않습니다. 저역 배분과 룸 보정은 계속 적용합니다." },
    { "BED {w}: no matching physical channel; layout downmix is used.", "BED {1}: 같은 스피커가 없어 스피커 배치에 맞춰 나눕니다." },
    { "Source {w}: outside exact layout coverage; continuous angular fallback.", "소스 {1}: 스피커 배치가 정확히 다루지 못하는 방향이라 가까운 각도로 이어서 재생합니다." },
    { "Spatial BYPASS: named PCM channels -> matching speaker outputs; {*}", "공간 처리 우회: PCM 채널은 같은 이름의 스피커로만 가고, 헤드폰에는 FL·FR만 갑니다. 헤드폰 EQ는 따로 켜고 끕니다. 맞는 스피커가 없는 채널은 다운믹스하지 않아 소리가 나지 않습니다. LFE는 SUB로만 가고 TR과 사용자 지정 출력은 쓰지 않습니다. 입력 음량·음소거와 출력 보정·보호는 계속 적용합니다. BRIR, HRTF, 추적, XTC, 저역 재분배, 공간 음량 보정은 우회합니다. 오브젝트 입력은 음소거됩니다. 저장한 공간 설정은 그대로입니다." },
    { "Renderer: Direct input. Spatial synthesis and XTC are inactive.", "직접 입력으로 재생합니다. 공간 합성과 XTC를 사용하지 않습니다." },
    { "Renderer: XTC only. Stereo inputs are the ear target; no spatial synthesis or BRIR required.", "XTC만 사용합니다. 스테레오 입력이 양쪽 귀의 목표이며 공간 합성과 BRIR이 필요하지 않습니다." },
    { "Speaker XTC OFF: ordinary directional downmix to assigned ground speakers. BRIR, system correction and head alignment are inactive.", "스피커 XTC 끔: 배정한 바닥 스피커에 방향별로 나눕니다. BRIR, 시스템 보정, 머리 정렬을 사용하지 않습니다." },
    { "Scene field reused; headphone correction updated without rebuilding source responses.", "공간 음장을 다시 쓰고 헤드폰 보정만 바꿨습니다." },
    { "Prepared room matrices reused; final EQ and its gain estimate updated.", "준비한 공간 필터를 다시 쓰고 헤드폰 EQ와 음량만 바꿨습니다." },
    { "Prepared room matrices reused; only output gain changed. EQ and level estimate retained.", "준비한 공간 필터를 다시 쓰고 출력 음량만 바꿨습니다." },
    { "Verified processed source reused; reconstruction and its references use the same post-MIMO BRIRs.", "앞서 준비한 BRIR을 확인하고 다시 사용했습니다." },
    { "Preparation ms: source {}; model/banks {}; static ear/RMS composition {}.", "준비 시간: 원본 {1} ms, 모델·필터 묶음 {2} ms, 합성·음량 계산 {3} ms" },
    { "Head rotation retargets all retained world-arrival history; translation is not modelled. Sample-aligned OAMD emission stays on the existing Scene ingress.", "머리 회전에 맞춰 이미 울리고 있는 소리의 방향도 바꿉니다. 머리의 좌우·앞뒤 이동은 반영하지 않습니다." },
    { "Only a stereo pair is measured: unmeasured angles use the sphere prior and interpolated residual, not measured full-sphere coverage.", "측정한 방향은 좌우 한 쌍뿐입니다. 다른 각도는 구형 머리 모델과 보간으로 추정합니다." },
    { "ITD size unavailable: need at least six diverse known left/right direct responses; manual acoustic size retained.", "머리 크기를 추정하지 못했습니다. 서로 다른 방향의 응답이 6개 이상 필요합니다. 직접 정한 크기를 유지합니다." },

    { "Post EQ:", "헤드폰 EQ·후단 EQ" },
    { "Headphone EQ: {>}", "헤드폰 EQ: {1}" },
    { "Post EQ disabled: identity; saved banks and headphone profile retained.", "EQ를 껐습니다. 저장한 EQ와 헤드폰 측정은 그대로입니다." },
    { "Speaker mode: headphone inverse retained but inactive; manual post EQ remains active.", "스피커 재생: 헤드폰 보정은 저장만 하고 사용하지 않습니다. 수동 EQ는 계속 적용합니다." },
    { "Manual post EQ; headphone inverse disabled.", "수동 EQ만 적용합니다. 헤드폰 보정은 껐습니다." },
    { "Common | automatic/manual SOS {} / {} | measured cascade peak gain {} dB | target RMS error {} dB.", "공통 | 자동/수동 필터 {1} / {2}개 | 최대 증가 {3} dB | 목표와의 RMS 차이 {4} dB" },
    { "Left | automatic/manual SOS {} / {} | measured cascade peak gain {} dB | target RMS error {} dB.", "왼쪽 | 자동/수동 필터 {1} / {2}개 | 최대 증가 {3} dB | 목표와의 RMS 차이 {4} dB" },
    { "Right | automatic/manual SOS {} / {} | measured cascade peak gain {} dB | target RMS error {} dB.", "오른쪽 | 자동/수동 필터 {1} / {2}개 | 최대 증가 {3} dB | 목표와의 RMS 차이 {4} dB" },
    { "Independent: left/right banks are alternatives to the common bank. Manual adjustments are additional to automatic correction; provide playback headroom for the reported gain. No automatic output attenuation is applied.", "좌우 개별: 공통 EQ 대신 왼쪽·오른쪽 EQ를 사용합니다. 수동 조절은 자동 보정에 더해집니다. 출력을 자동으로 낮추지 않으니 위의 최대 증가만큼 음량에 여유를 두세요." },
    { "Linked: common bank is used for both ears. Manual adjustments are additional to automatic correction; provide playback headroom for the reported gain. No automatic output attenuation is applied.", "좌우 공통: 양쪽 귀에 공통 EQ를 사용합니다. 수동 조절은 자동 보정에 더해집니다. 출력을 자동으로 낮추지 않으니 위의 최대 증가만큼 음량에 여유를 두세요." },
    { "Headphone inverse: measured L/R magnitudes, log-frequency Gaussian smoothing {} octave; at most {} bell filters per bank.", "헤드폰 보정: 측정한 좌우 음압, 평활화 {1}옥타브, 필터 최대 {2}개" },
    { "ONE measured-pair reference: {} dB (including the supplied transfer curve). No per-ear normalisation or playback trim.", "좌우 공통 기준 음량: {1} dB (변환 곡선 포함). 귀마다 따로 맞추지 않습니다." },
    { "Profile: {w} | WAV ears {} / {}.", "측정 파일: {1}, 왼쪽/오른쪽 귀 채널 {2} / {3}" },
    { "Profile: {w} | magnitude CSV: Hz, leftDb[, rightDb]; two-column mono duplicated; log interpolation and endpoint hold.", "측정 파일: {1}. 두 열이면 양쪽 귀에 같은 값을 쓰고 측정 범위 밖은 끝 값을 유지합니다." },
    { "Target dB values are relative to that common reference; transfer dB is added to the measured response before inversion.", "목표 dB는 이 기준 음량에 대한 값입니다. 변환 곡선은 보정을 계산하기 전에 측정값에 더합니다." },
    { "Default flat target is same-ear-microphone-reference compensation, not a universal coupler/5128 conversion. Supply a matched target/transfer for other measurement references.", "기본 평탄 목표는 같은 귀 마이크로 측정했을 때만 맞습니다. 다른 장비로 측정했으면 그 장비에 맞는 목표나 변환 곡선을 지정하세요." },
    { "Managed correction: {} Hz..{} kHz (limited by shared reference coverage when used); no upper-treble strength fade. Gaussian smoothing widens across {} kHz to at least {} octave; selected wider smoothing is retained. Bounded {}/{} dB automatic filters.", "자동 보정: {1} Hz~{2} kHz (공통 기준을 쓰면 그 측정 범위까지). {3} kHz에서 평활화를 {4}옥타브 이상으로 넓힙니다. 자동 필터 한도 {5}/{6} dB" },
    { "Personal frontal magnitude correction for ordinary stereo / Spatial Bypass only. Offline draft; installation still requires the supported playback path.", "개인 정면 보정: 공간 처리를 우회한 일반 스테레오 전용입니다. 아직 적용하지 않은 초안입니다." },
    { "Personal frontal magnitude correction for ordinary stereo / Spatial Bypass only. Supported dry headphone playback path.", "개인 정면 보정: 공간 처리를 우회한 일반 스테레오 전용이며 현재 재생에 쓸 수 있습니다." },

    { "{w} | {} points | target. Relative target: subtracted {} dB (median in {} Hz). No display tilt, compensation or extra smoothing. Source phase, if present, is omitted.", "{1} | {2}개 값 | 목표. {4} Hz의 중앙값 {3} dB를 뺀 상대 목표입니다. 사이트의 표시 기울기·보상·평활화와 위상은 포함하지 않습니다." },
    { "{w} | {} points | L / R. Source dB retained; no normalization. No display tilt, compensation or extra smoothing. Source phase, if present, is omitted.", "{1} | {2}개 값 | 왼쪽·오른쪽. 원본 dB를 그대로 사용합니다. 사이트의 표시 기울기·보상·평활화와 위상은 포함하지 않습니다." },
    { "{w} | {} points | single channel shared by both ears. Source dB retained; no normalization. No display tilt, compensation or extra smoothing. Source phase, if present, is omitted.", "{1} | {2}개 값 | 한 채널을 양쪽 귀에 사용. 원본 dB를 그대로 사용합니다. 사이트의 표시 기울기·보상·평활화와 위상은 포함하지 않습니다." },

    { "TAIL TRIM NOTICE", "뒷부분 제외 안내" },
    { "{w}: tail trimmed from {} s to {} s ({} samples removed). Kept {} s to {} s on every channel; original file unchanged.", "{1}: {2}~{3}초를 제외했습니다 ({4}샘플). 모든 채널에서 {5}~{6}초를 남기며 원본 파일은 그대로입니다." },
    { "Reviewed impulse attachment. Responses longer than 262144 samples are tail-trimmed in a separate copy; no alignment, normalization or automatic correction is performed.", "검토한 응답입니다. 262144샘플보다 긴 응답은 복사본에서 뒷부분을 자릅니다. 정렬, 음량 맞춤, 자동 보정은 하지 않습니다." },
    { "WAV channel numbers below start at 1. Verify each ear and direction against the receiver export.", "아래 WAV 채널 번호는 1부터 셉니다. 귀와 방향이 측정 파일과 맞는지 확인하세요." },
    { "Slot {}: skipped (no ear target).", "{1}번 칸: 제외 (귀 채널 없음)" },
    { "{w} ORIR -> {w} (explicit head-turn reuse).", "{1} ORIR: {2} 측정을 사용 (머리 회전 측정)" },
    { "{w} | BRIR keep existing | ORIR {*}", "{1} · BRIR 기존 유지 · ORIR {2}" },
    { "{w} | BRIR {w} | ORIR {*}", "{1} · BRIR {2} · ORIR {3}" },
    { "Attach updates these virtual responses together; other directions, physical speakers, EQ and input routing are retained. Generate and apply after reviewing.", "연결하면 위의 가상 스피커 응답을 함께 바꿉니다. 다른 방향, 실제 스피커, EQ, 입력 배치는 그대로입니다. 확인한 뒤 필터를 준비하고 적용하세요." },

    { "Preparation Analysis is an immutable offline snapshot; installed playback and source files are unchanged.", "분석할 때의 설정을 기준으로 한 결과입니다. 재생 중인 소리와 원본 파일은 바꾸지 않습니다." },
    { "Original BRIR = imported retained samples before recording-prefix removal. Effective original = selected prefix policy + direct/mean-ITD alignment + optional bass replacement and source decay. Processed BRIR = effective original followed by optional source MIMO; this same processed source feeds all HRIR, direct, room and decoder references. Headphone EQ is excluded from these source stages.", "원본 BRIR: 앞부분을 제거하기 전의 가져온 응답입니다. 준비한 원본: 앞부분 제거, 직접음 정렬, 저역 교체, 잔향 감쇠를 적용한 응답입니다. 처리된 BRIR: 여기에 소스 MIMO를 적용한 응답입니다. 헤드폰 EQ는 포함하지 않습니다." },
    { "{w}: no optional ORIR attached; its ORIR curves are empty.", "{1}: ORIR이 없어 ORIR 곡선을 표시하지 않습니다." },
    { "{w}: optional ORIR unavailable: {*}", "{1}: ORIR을 쓸 수 없습니다. BRIR 곡선은 표시합니다.\n원문: {2}" },
    { "Prepared source origin: {} samples of BRIR lead + {} samples of processing delay.", "준비한 응답의 기준 시점: BRIR 앞부분 {1}샘플 + 처리 지연 {2}샘플" },
    { "Common field curves include Direct/Early/Late before output trim, Headphone EQ, physical XTC and hardware correction. They are defect diagnostics, not a perceptual quality score. Physical XTC calibration is inspected in its own editor.", "공통 음장 곡선은 직접음·초기 반사·후기 잔향을 포함합니다. 출력 음량, 헤드폰 EQ, 스피커 XTC, 출력 보정은 포함하지 않습니다. 결함을 찾는 자료이며 음질 점수가 아닙니다." },
    { "Speaker Virtualization with Stereo XTC off: no XTC inverse or modelling-delay recommendation is applicable. Recording-prefix suggestions and source-preparation delay remain available.", "스테레오 XTC를 쓰지 않아 모델링 지연 권장값이 없습니다. 앞부분 제거 제안과 준비 지연은 확인할 수 있습니다." },
    { "Recommended and selected modelling delays are identical; one inverse design is reused and all displayed magnitude differences are exactly zero.", "권장 지연과 선택한 지연이 같아 두 곡선의 차이가 0입니다." },
    { "Recommended-delay design:", "권장 지연으로 설계한 결과" },
    { "Selected-delay design:", "선택한 지연으로 설계한 결과" },
    { "Latency summary: recommended local modelling {} ms; selected local modelling {} ms; recommended/selected total identity reference {}/{} ms.", "모델링 지연: 권장 {1} ms, 선택 {2} ms. 전체 기준 지연: 권장 {3} ms, 선택 {4} ms" },
    { "Prepared source reference {} ms. The XTC model measures its own processed plant origin ({} ms), so do not add it twice. Total reference = processed recording origin + local modelling delay.", "준비한 응답의 기준 시점 {1} ms. XTC 계산의 기준 시점({2} ms)에 이미 들어 있으므로 두 번 더하지 마세요. 전체 기준 지연은 응답 기준 시점과 모델링 지연을 더한 값입니다." },
    { "Latency/XTC comparison unavailable: {*}", "지연·XTC 비교를 계산하지 못했습니다. 응답 곡선은 그대로 볼 수 있으며 재생 필터는 바꾸지 않았습니다.\n원문: {1}" }
};

inline juce::String translateLine (const char* text, int depth);

inline juce::String fill (const Entry& entry, const Parts& parts, const char* original, int depth, bool& complete)
{
    std::string out;
    for (const auto* p = entry.korean; *p != 0;)
    {
        if (p[0] != '{' || p[1] < '0' || p[1] > '9' || p[2] != '}') { out += *p++; continue; }
        const int index = p[1] - '1';
        p += 3;
        if (index < 0) { out += original; continue; }
        if (index >= parts.count) continue;
        const auto& part = parts.items[index];
        const std::string value (part.begin, part.end);
        if (part.translate)
        {
            const auto inner = translateLine (value.c_str(), depth + 1);
            if (inner.isEmpty()) { complete = false; return {}; }
            out += inner.toRawUTF8();
        }
        else if (const auto range = value.find (".."); part.number && range != std::string::npos)
            out += value.substr (0, range) + "~" + value.substr (range + 2);
        else out += value;
    }
    return juce::String::fromUTF8 (out.c_str());
}

template <size_t size>
bool translateSentence (const Entry (&entries)[size], const char*& text, int depth, juce::String& out)
{
    for (const auto& entry : entries)
    {
        Parts parts;
        const auto* end = match (entry.english, text, parts);
        if (end == nullptr) continue;
        bool complete = true;
        const auto korean = fill (entry, parts, text, depth, complete);
        if (! complete) continue;
        out << (out.isEmpty() ? "" : " ") << korean;
        text = end;
        return true;
    }
    return false;
}

/** Empty when any part of the line is unknown, so no sentence is lost. */
inline juce::String translateLine (const char* text, int depth)
{
    if (depth > 4) return {};
    juce::String out;
    for (;;)
    {
        while (*text == ' ') ++text;
        if (*text == 0) return out;
        if (translateSentence (errors, text, depth, out) || translateSentence (reportLines, text, depth, out)) continue;
        const auto rest = juce::String::fromUTF8 (text);
        if (! head_tracking::message_text::hasKorean (rest)) return {};
        return out + (out.isEmpty() ? "" : " ") + rest;
    }
}
}

/** Empty when the error has no Korean sentence yet. */
inline juce::String knownErrorText (const juce::String& raw)
{
    juce::StringArray lines;
    for (const auto& line : juce::StringArray::fromLines (raw.trim()))
    {
        const auto text = line.trim();
        if (text.isEmpty()) continue;
        auto korean = message_text::translateLine (text.toRawUTF8(), 0);
        if (korean.isEmpty() && (text.endsWith ("superseded.") || text.endsWith ("cancelled.")))
            korean = juce::String::fromUTF8 ("새 변경이나 취소로 이 작업을 중단했습니다.");
        if (korean.isEmpty()) return {};
        lines.add (korean);
    }
    return lines.joinIntoString ("\n");
}

/** An error in Korean. An unknown one keeps its original in a second line. */
inline juce::String spatialErrorText (const juce::String& raw,
    const char* fallback = "공간 처리를 준비하지 못했습니다. 응답 파일과 설정을 확인한 뒤 다시 시도하세요.")
{
    const auto known = knownErrorText (raw);
    return known.isNotEmpty() || raw.trim().isEmpty() ? known
        : juce::String::fromUTF8 (fallback) + juce::String::fromUTF8 ("\n원문: ") + raw.trim();
}

/** The Windows input state; an unknown text is shown as written. */
inline juce::String windowsStatusText (const juce::String& raw)
{
    const auto known = knownErrorText (raw);
    return known.isNotEmpty() ? known : raw;
}

/** What failed, followed by the reason. */
inline juce::String spatialFailureText (const char* korean, const juce::String& raw)
{
    const auto known = knownErrorText (raw);
    return known.isNotEmpty() ? juce::String::fromUTF8 (korean) + " " + known : spatialErrorText (raw, korean)
        + (raw.trim().isEmpty() ? juce::String::fromUTF8 (korean) : juce::String());
}

/** A preparation report: Korean lines first, then the untranslated design notes.
    A text without any known line, or one already arranged here, is returned unchanged. */
inline juce::String spatialReportText (const juce::String& raw)
{
    const auto heading = juce::String::fromUTF8 ("설계 세부 기록 (원문)");
    if (raw.contains (heading)) return raw;
    juce::StringArray lines, original;
    for (const auto& line : juce::StringArray::fromLines (raw))
    {
        const auto text = line.trim();
        if (text.isEmpty())
        {
            if (! lines.isEmpty() && lines[lines.size() - 1].isNotEmpty()) lines.add ({});
            continue;
        }
        auto korean = message_text::translateLine (text.toRawUTF8(), 0);
        if (korean.isEmpty())
            if (const auto status = head_tracking::trackingStatusText (text); text.startsWith ("Fixed ") && status != text)
                korean = status;
        if (korean.isNotEmpty()) lines.add (korean); else original.add (text);
    }
    if (lines.isEmpty()) return raw;
    while (lines[lines.size() - 1].isEmpty()) lines.remove (lines.size() - 1);
    if (original.isEmpty()) return lines.joinIntoString ("\n");
    lines.add ({});
    lines.add (heading);
    lines.addArray (original);
    return lines.joinIntoString ("\n");
}
} // namespace xtc::spatial
