# OpenJOC decoder subset

Upstream: https://github.com/chyinan/OpenJOC
Commit: d6a247641a5b56dae219afcca7bca491a70f9548, version 0.20.0.
License: Apache-2.0; original LICENSE and notices retained. Only bitio, EAC3, EMDF,
JOC, OAMD, QMF and renderer-independent scene crates are included. No player,
FFmpeg, GStreamer, HRTF asset or upstream renderer is included.

The workspace contains only the seven crates above; its own lockfile pins the
public test dependencies. The separate SPARC adapter keeps its product lockfile.
No proprietary codec DLL or captured music is included.

SPARC modifications, 2026-10-16:

- `binding.rs` originally added the strict-OAMD/seven-known-EMDF-deviation binding.
  The new `EAc3JocHomeTrim` binding still requires the same fifteen decoded JOC
  rows and fifteen dynamic OAMD objects plus the leading Base LFE. It does not
  admit arbitrary BED/ISF layouts or identify authored original stems.
- OAMD trim presence and extended-position X/Z presence now respect serialized
  array order. Asymmetric tests check the individual fields; the interpretation
  is consistent with ETSI's array convention and independent parser controls.
  Mixed-update gain/priority and position/zone/size/screen masks are corrected
  using the2016 integer masks and the independent parser. Two new tests fail
  before this correction and cover every individual field after it. Existing
  full-update/reuse semantics and channel-lock reading remain unchanged.
- `home_trim.rs` adds bounded, typed home downmix/trim parsing: raw control codes,
  nine configurations, absent/default/disabled/custom states, both balances and
  per-object disables. `OamdParseProfile::HomeCinemaTrim` requires EMDF payload11,
  a dynamic-only prefix and no alternate data. It never converts an unknown or
  malformed element to a default. The normative `WarpMode` still rejects2/3.
- Home raw2/3 meanings (PLIIx/LoRo) come from the independent implementation
  below, **not** an official ETSI assignment: current public tables reserve them.
  Home code14 uses -15dB, while the old normative table remains -16dB. The SPARC
  adapter chooses this profile only on the checked raw2/3 condition; it rejects
  ambiguous raw0/1 + code14 rather than guessing from previous frames.
- `payload_decoder.rs` admits the new profile only with an explicit binding.
  Unknown elements, duplicate trim/extension semantics, unsupported topology and
  unsupported render properties remain explicit errors in the SPARC adapter.

Trim is transported to the desktop scene alongside its aligned PCM. Direct binaural rendering
does not apply speaker downmix controls. Custom speaker downmix and ETSI DoubleY
coordinate adjustment still need implementation; no native rendering equivalence
follows from parsing the controls. DSP coefficients, JOC reconstruction, QMF,
dialnorm and existing dynamic-range policy are unchanged by these patches.

Independent reference and attribution:

- [truehdd/oamd](https://github.com/truehdd/oamd/tree/97280c149b8be2ea94b40fdfad1931526e73236f),
  0.1.0, Apache-2.0. The small `TEST_DATA_TRIM` byte fixture in
  `tests/home_trim.rs` is from its `src/payload.rs`; the source pin and attribution
  are retained in that test. No external implementation library is linked.
- [truehdd DAMF writer](https://github.com/truehdd/truehdd/blob/02d29cd0f8f9163d8951a4a33e55328a2261bf8a/src/damf.rs),
  Apache-2.0: independent numeric downmix mapping, configuration order and expected
  trim values. Its media assets are not imported or redistributed.
- [ETSI TS103420 V1.2.1](https://www.etsi.org/deliver/etsi_ts/103400_103499/103420/01.02.01_60/ts_103420v010201p.pdf),
  clause5: normative OAMD syntax. [V1.1.1](https://www.etsi.org/deliver/etsi_ts/103400_103499/103420/01.01.01_60/ts_103420v010101p.pdf)
  uses integer-mask notation; the later revision changes it to arrays. Differences
  and unresolved BED ordering are recorded in the task, not silently generalized.
- [ETSI TS103190-2 V1.3.1](https://www.etsi.org/deliver/etsi_ts/103100_103199/10319002/01.03.01_60/ts_10319002v010301p.pdf),
  clause3.4 and Tables115–118: array transmission convention and newer trim table.
  This does not make the library a native AC-4 parser.

UPSTREAM_SHA256.json records files before this patch. Native Dolby object/render
equivalence remains unconfirmed and requires independent reference comparison.
JOC objects are codec-reconstructed objects, not original authored stems.
Apache-2.0 source permission is separate from any Dolby patent, trademark,
certification or commercial distribution requirements; no legal clearance is
asserted.
