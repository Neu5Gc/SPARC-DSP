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
