# Measured responses

The WAV files under `assets/ResponseDefaults` are adaptations licensed separately under [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/). Keep these credits, source links, notices, change descriptions and [licence text](assets/ResponseDefaults/CC-BY-4.0.txt), including the warranty disclaimer and limitation of liability. No endorsement by the authors or institutions is implied.

## DTU

Axel Ahrens and Marton Marschall, Technical University of Denmark, 2017. [Binaural Impulse Responses](https://doi.org/10.5281/zenodo.834483). Source 21 at azimuth and elevation zero from the published long left and right recordings was interleaved into a stereo float32 WAV. All 8192 samples per ear at 48 kHz retain the published PCM24 amplitudes. See the [notice](assets/ResponseDefaults/Anechoic/NOTICE.md) and [provenance](assets/ResponseDefaults/Anechoic/PROVENANCE.json). The response includes the measurement system and is not a calibrated room-only reference.

## IoSR

© Jon Francombe, 2017. [IoSR Listening Room Multichannel BRIR dataset](https://doi.org/10.15126/surreydata.00813511), Institute of Sound Recording, University of Surrey, UK. [Source](https://github.com/IoSR-Surrey/IoSR_ListeningRoom_BRIRs/tree/d36af1bbd0f4083a9f9ee678ff8f499044e851a7). The front-centre left ear at zero head rotation was selected from angle_0.0.mat and converted to float32 WAV. The untrimmed version preserves all 65536 samples. The default removes 1722 leading samples and preserves the remaining 63814 at 48 kHz. No additional gain or EQ was applied. See [provenance](assets/ResponseDefaults/Bass/PROVENANCE.json), [upstream notes](assets/ResponseDefaults/Bass/UPSTREAM_README.md) and [licence](assets/ResponseDefaults/Bass/UPSTREAM_LICENCE.txt).

The decay example further computes frequency-dependent relative levels. Retain credits and indicate this analysis when sharing derived data.
