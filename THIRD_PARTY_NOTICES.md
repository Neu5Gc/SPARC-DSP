# Measured responses

The WAV files under `assets/ResponseDefaults` are adaptations licensed separately under [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/). Keep these credits, source links, notices, change descriptions and [licence text](assets/ResponseDefaults/CC-BY-4.0.txt), including the warranty disclaimer and limitation of liability. No endorsement by the authors or institutions is implied.

## DTU

Axel Ahrens and Marton Marschall, Technical University of Denmark, 2017. [Binaural Impulse Responses](https://doi.org/10.5281/zenodo.834483). Source 21 at azimuth and elevation zero from the published long left and right recordings was interleaved into a stereo float32 WAV. All 8192 samples per ear at 48 kHz retain the published PCM24 amplitudes. See the [notice](assets/ResponseDefaults/Anechoic/NOTICE.md) and [provenance](assets/ResponseDefaults/Anechoic/PROVENANCE.json). The response includes the measurement system and is not a calibrated room-only reference.

## IoSR

© Jon Francombe, 2017. [IoSR Listening Room Multichannel BRIR dataset](https://doi.org/10.15126/surreydata.00813511), Institute of Sound Recording, University of Surrey, UK. [Source](https://github.com/IoSR-Surrey/IoSR_ListeningRoom_BRIRs/tree/d36af1bbd0f4083a9f9ee678ff8f499044e851a7). The front-centre left ear at zero head rotation was selected from angle_0.0.mat and converted to float32 WAV. The untrimmed version preserves all 65536 samples. The default removes 1722 leading samples and preserves the remaining 63814 at 48 kHz. No additional gain or EQ was applied. See [provenance](assets/ResponseDefaults/Bass/PROVENANCE.json), [upstream notes](assets/ResponseDefaults/Bass/UPSTREAM_README.md) and [licence](assets/ResponseDefaults/Bass/UPSTREAM_LICENCE.txt).

The decay example further computes frequency-dependent relative levels. Retain credits and indicate this analysis when sharing derived data.


## Bundled SOFA Dataset

- File: `AizuEleWOF@48000.sofa`
- Dataset: `Non-personalized HRIR databases with and without floor reflections`
- Authors: Camilo Arevalo, Naoki Fukasawa, Julian Villegas
- Zenodo record: https://zenodo.org/records/4954711
- DOI: `10.5281/zenodo.4954711`
- Published: June 15, 2021; version 1
- Zenodo checksum: `md5:95710c93d9173efe88d0006ad6011d01`
- License: Creative Commons Attribution 4.0 International (`CC BY 4.0`), https://creativecommons.org/licenses/by/4.0/

SPARC DSP uses this file for Shared Dummy Head and Shared Spatializer generation. It validates the SOFA contents before use and derives geometry-dependent transfer responses for stereo XTC, tracking and multichannel virtual/physical directions. The source dataset is preserved; generated responses are SPARC transformations. Attribution, the license link, and any required change indication must accompany redistribution. The dataset creators, Zenodo, and Creative Commons do not endorse SPARC DSP or generated filters.

## Desktop dependencies

- [Eigen 3.4.0](https://gitlab.com/libeigen/eigen/-/archive/3.4.0/eigen-3.4.0.tar.gz) supplies header-only linear algebra for the desktop MIMO designer. The build defines `EIGEN_MPL2_ONLY`. See [MPL 2.0](desktop/third_party/Eigen/COPYING.MPL2) and [additional notices](desktop/third_party/Eigen/NOTICES.txt).
- [JUCE 8.0.12](https://github.com/juce-framework/JUCE/tree/29396c22c93392d6738e021b83196283d6e4d850) under AGPLv3. Its [module notices](https://github.com/juce-framework/JUCE/blob/8.0.12/LICENSE.md) cover embedded libraries including zlib. This software is based in part on the work of the Independent JPEG Group.
- [libmysofa subset](desktop/third_party/libmysofa_minimal/README.md) including kdtree and the Speex resampler. See its [license](desktop/third_party/libmysofa_minimal/LICENSE) and individual source headers.
- [Room coordinate conversion](desktop/apps/processor/Audio/VirtualAvr/RoomCoordinates.h) adapts the scalar math from EBU libear conversion.cpp for SPARC DSP. [Reference revision](desktop/third_party/libear-coordinate-reference/UPSTREAM.txt) and [license](desktop/third_party/libear-coordinate-reference/LICENSE).

The Windows archive includes third-party notices in the licenses directory.

## Virtual AVR driver

The ACX driver uses the [Microsoft AudioCodec sample](https://github.com/microsoft/Windows-driver-samples/tree/2dc3fd3a0cc84a2933f2194e7ec0871584979071/audio/Acx/Samples/AudioCodec) as an API reference. See [Microsoft Public License and copyright notice](desktop/driver/src/acx/LICENSE.Microsoft). The Windows driver and development kits are not bundled.

## Virtual AVR experimental decoders

SPARC uses unofficial clean-room decoder implementations. No Dolby
certification, endorsement, proprietary decoder, keys or patent grant
from Dolby is supplied. Dolby, Dolby Atmos and Dolby TrueHD are trademarks
of Dolby Laboratories. Reconstructed positions are estimates. Protected
transport is refused. No reference-renderer equivalence is claimed.

- OpenJOC 0.20.0 (modified subset), Apache-2.0. [LICENSE](desktop/third_party/openjoc/LICENSE), [SPARC redistribution NOTICE](desktop/third_party/openjoc/NOTICE), [original upstream notices](desktop/third_party/openjoc/THIRD_PARTY_NOTICES.md), [modifications](desktop/third_party/openjoc/SPARC_NOTES.md).
- truehd 0.7.2, Apache-2.0. [LICENSE](desktop/third_party/truehd/LICENSE), [SPARC redistribution NOTICE](desktop/third_party/truehd/NOTICE), [source pin](desktop/third_party/truehd/SPARC_NOTES.md). Includes oamd 0.1.0 under [Apache-2.0](desktop/third_party/truehd/vendor/oamd/LICENSE).
- unicode-ident 1.0.27 requires Unicode-3.0 **in addition to** MIT or Apache-2.0. [LICENSE-UNICODE](desktop/third_party/truehd/vendor/unicode-ident/LICENSE-UNICODE).
- Local sparc-joc and sparc-truehd adapters are AGPL-3.0-only.

Registry packages in the two product lockfiles (including target-specific dependencies)

| Package and version | License expression | License files |
| --- | --- | --- |
| anyhow 1.0.104 | MIT OR Apache-2.0 | [LICENSE-APACHE](desktop/third_party/truehd/vendor/anyhow/LICENSE-APACHE) [LICENSE-MIT](desktop/third_party/truehd/vendor/anyhow/LICENSE-MIT) |
| autocfg 1.5.1 | Apache-2.0 OR MIT | [LICENSE-APACHE](desktop/third_party/openjoc/licenses/autocfg-1.5.1/LICENSE-APACHE) [LICENSE-MIT](desktop/third_party/openjoc/licenses/autocfg-1.5.1/LICENSE-MIT) |
| bitstream-io 4.10.0 | MIT/Apache-2.0 | [LICENSE-APACHE](desktop/third_party/truehd/vendor/bitstream-io/LICENSE-APACHE) [LICENSE-MIT](desktop/third_party/truehd/vendor/bitstream-io/LICENSE-MIT) |
| block-buffer 0.10.4 | MIT OR Apache-2.0 | [LICENSE-APACHE](desktop/third_party/truehd/vendor/block-buffer/LICENSE-APACHE) [LICENSE-MIT](desktop/third_party/truehd/vendor/block-buffer/LICENSE-MIT) |
| cfg-if 1.0.5 | MIT OR Apache-2.0 | [LICENSE-APACHE](desktop/third_party/truehd/vendor/cfg-if/LICENSE-APACHE) [LICENSE-MIT](desktop/third_party/truehd/vendor/cfg-if/LICENSE-MIT) |
| cpufeatures 0.2.17 | MIT OR Apache-2.0 | [LICENSE-APACHE](desktop/third_party/truehd/vendor/cpufeatures/LICENSE-APACHE) [LICENSE-MIT](desktop/third_party/truehd/vendor/cpufeatures/LICENSE-MIT) |
| crypto-common 0.1.7 | MIT OR Apache-2.0 | [LICENSE-APACHE](desktop/third_party/truehd/vendor/crypto-common/LICENSE-APACHE) [LICENSE-MIT](desktop/third_party/truehd/vendor/crypto-common/LICENSE-MIT) |
| digest 0.10.7 | MIT OR Apache-2.0 | [LICENSE-APACHE](desktop/third_party/truehd/vendor/digest/LICENSE-APACHE) [LICENSE-MIT](desktop/third_party/truehd/vendor/digest/LICENSE-MIT) |
| generic-array 0.14.7 | MIT | [LICENSE](desktop/third_party/truehd/vendor/generic-array/LICENSE) |
| hmac 0.12.1 | MIT OR Apache-2.0 | [LICENSE-APACHE](desktop/third_party/truehd/vendor/hmac/LICENSE-APACHE) [LICENSE-MIT](desktop/third_party/truehd/vendor/hmac/LICENSE-MIT) |
| itoa 1.0.18 | MIT OR Apache-2.0 | [LICENSE-APACHE](desktop/third_party/openjoc/licenses/itoa-1.0.18/LICENSE-APACHE) [LICENSE-MIT](desktop/third_party/openjoc/licenses/itoa-1.0.18/LICENSE-MIT) |
| libc 0.2.190 | MIT OR Apache-2.0 | [LICENSE-APACHE](desktop/third_party/openjoc/licenses/libc-0.2.190/LICENSE-APACHE) [LICENSE-MIT](desktop/third_party/openjoc/licenses/libc-0.2.190/LICENSE-MIT) |
| libc 0.2.191 | MIT OR Apache-2.0 | [LICENSE-APACHE](desktop/third_party/truehd/vendor/libc/LICENSE-APACHE) [LICENSE-MIT](desktop/third_party/truehd/vendor/libc/LICENSE-MIT) |
| log 0.4.34 | MIT OR Apache-2.0 | [LICENSE-APACHE](desktop/third_party/truehd/vendor/log/LICENSE-APACHE) [LICENSE-MIT](desktop/third_party/truehd/vendor/log/LICENSE-MIT) |
| memchr 2.8.3 | Unlicense OR MIT | [LICENSE-MIT](desktop/third_party/truehd/vendor/memchr/LICENSE-MIT) |
| no_std_io2 0.9.4 | Apache-2.0 OR MIT | [LICENSE-APACHE](desktop/third_party/truehd/vendor/no_std_io2/LICENSE-APACHE) [LICENSE-MIT](desktop/third_party/truehd/vendor/no_std_io2/LICENSE-MIT) |
| num-complex 0.4.6 | MIT OR Apache-2.0 | [LICENSE-APACHE](desktop/third_party/openjoc/licenses/num-complex-0.4.6/LICENSE-APACHE) [LICENSE-MIT](desktop/third_party/openjoc/licenses/num-complex-0.4.6/LICENSE-MIT) |
| num-traits 0.2.19 | MIT OR Apache-2.0 | [LICENSE-APACHE](desktop/third_party/openjoc/licenses/num-traits-0.2.19/LICENSE-APACHE) [LICENSE-MIT](desktop/third_party/openjoc/licenses/num-traits-0.2.19/LICENSE-MIT) |
| oamd 0.1.0 | Apache-2.0 | [LICENSE](desktop/third_party/truehd/vendor/oamd/LICENSE) |
| proc-macro2 1.0.107 | MIT OR Apache-2.0 | [LICENSE-APACHE](desktop/third_party/truehd/vendor/proc-macro2/LICENSE-APACHE) [LICENSE-MIT](desktop/third_party/truehd/vendor/proc-macro2/LICENSE-MIT) |
| quote 1.0.47 | MIT OR Apache-2.0 | [LICENSE-APACHE](desktop/third_party/truehd/vendor/quote/LICENSE-APACHE) [LICENSE-MIT](desktop/third_party/truehd/vendor/quote/LICENSE-MIT) |
| serde 1.0.229 | MIT OR Apache-2.0 | [LICENSE-APACHE](desktop/third_party/openjoc/licenses/serde-1.0.229/LICENSE-APACHE) [LICENSE-MIT](desktop/third_party/openjoc/licenses/serde-1.0.229/LICENSE-MIT) |
| serde_core 1.0.229 | MIT OR Apache-2.0 | [LICENSE-APACHE](desktop/third_party/openjoc/licenses/serde_core-1.0.229/LICENSE-APACHE) [LICENSE-MIT](desktop/third_party/openjoc/licenses/serde_core-1.0.229/LICENSE-MIT) |
| serde_derive 1.0.229 | MIT OR Apache-2.0 | [LICENSE-APACHE](desktop/third_party/openjoc/licenses/serde_derive-1.0.229/LICENSE-APACHE) [LICENSE-MIT](desktop/third_party/openjoc/licenses/serde_derive-1.0.229/LICENSE-MIT) |
| serde_json 1.0.154 | MIT OR Apache-2.0 | [LICENSE-APACHE](desktop/third_party/openjoc/licenses/serde_json-1.0.154/LICENSE-APACHE) [LICENSE-MIT](desktop/third_party/openjoc/licenses/serde_json-1.0.154/LICENSE-MIT) |
| sha2 0.10.9 | MIT OR Apache-2.0 | [LICENSE-APACHE](desktop/third_party/truehd/vendor/sha2/LICENSE-APACHE) [LICENSE-MIT](desktop/third_party/truehd/vendor/sha2/LICENSE-MIT) |
| subtle 2.6.1 | BSD-3-Clause | [LICENSE](desktop/third_party/truehd/vendor/subtle/LICENSE) |
| syn 3.0.9 | MIT OR Apache-2.0 | [LICENSE-APACHE](desktop/third_party/truehd/vendor/syn/LICENSE-APACHE) [LICENSE-MIT](desktop/third_party/truehd/vendor/syn/LICENSE-MIT) |
| thiserror 2.0.21 | MIT OR Apache-2.0 | [LICENSE-APACHE](desktop/third_party/truehd/vendor/thiserror/LICENSE-APACHE) [LICENSE-MIT](desktop/third_party/truehd/vendor/thiserror/LICENSE-MIT) |
| thiserror-impl 2.0.21 | MIT OR Apache-2.0 | [LICENSE-APACHE](desktop/third_party/truehd/vendor/thiserror-impl/LICENSE-APACHE) [LICENSE-MIT](desktop/third_party/truehd/vendor/thiserror-impl/LICENSE-MIT) |
| typenum 1.20.1 | MIT OR Apache-2.0 | [LICENSE](desktop/third_party/truehd/vendor/typenum/LICENSE) [LICENSE-APACHE](desktop/third_party/truehd/vendor/typenum/LICENSE-APACHE) [LICENSE-MIT](desktop/third_party/truehd/vendor/typenum/LICENSE-MIT) |
| unicode-ident 1.0.27 | (MIT OR Apache-2.0) AND Unicode-3.0 | [LICENSE-APACHE](desktop/third_party/truehd/vendor/unicode-ident/LICENSE-APACHE) [LICENSE-MIT](desktop/third_party/truehd/vendor/unicode-ident/LICENSE-MIT) [LICENSE-UNICODE](desktop/third_party/truehd/vendor/unicode-ident/LICENSE-UNICODE) |
| version_check 0.9.5 | MIT/Apache-2.0 | [LICENSE-APACHE](desktop/third_party/truehd/vendor/version_check/LICENSE-APACHE) [LICENSE-MIT](desktop/third_party/truehd/vendor/version_check/LICENSE-MIT) |
| zmij 1.0.23 | MIT | [LICENSE-MIT](desktop/third_party/openjoc/licenses/zmij-1.0.23/LICENSE-MIT) |
