# Pinned TrueHD library

Source: https://github.com/truehdd/truehdd, commit
`02d29cd0f8f9163d8951a4a33e55328a2261bf8a`, library `truehd` 0.7.2.
The library's `src/`, Cargo.toml and README.md are unmodified. LICENSE is the
upstream Apache-2.0 license. The CLI, non-distributable media and upstream build
system are excluded. Registry dependencies are pinned by the SPARC adapter's
Cargo.lock, with their sources, notices and checksums in `vendor/`.

This is an experimental decoder dependency. SPARC's bounded adapter validates
complete FBA access units, explicit presentation selection and named channel
inventory. It preserves 24-bit PCM and programme controls separately from the
audible Scene contract. The lossless diagnostic route refuses object/evolution/opaque auxiliary metadata,
unlabelled output and unsupported syntax. No Atmos rendering or native-reference
equivalence is implied. Parser and decoder are poisoned together after an error;
a fresh instance is required. No dependency is downloaded by a product build.

MAT1 wire facts were cross-checked against the upstream FFmpeg IEC61937 muxer:
https://github.com/FFmpeg/FFmpeg/blob/master/libavformat/spdifenc.c
(61440-byte period, 61424-byte MAT payload, byte-valued Pd and fixed MAT codes).
SPARC's deframer and tests are independently written; no FFmpeg implementation
or linked dependency was imported. This wire agreement does not establish MAT
2.x support, device compatibility, Atmos rendering or standards certification.

The separate TrueHdScene route accepts a strict subset of 48 kHz
presentation 3 with LFE and dynamic points. It is experimental. No keys
are provided. Unverified integrity metadata is not proof of authenticity.
