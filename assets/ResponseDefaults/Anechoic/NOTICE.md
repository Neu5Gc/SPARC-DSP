# DTU measured anechoic binaural response

This directory contains a selected, format-converted derivative of **Binaural
Impulse Responses**, by **Axel Ahrens and Marton Marschall**, Hearing Systems
group, Department of Electrical Engineering, Technical University of Denmark.

- Dataset: https://doi.org/10.5281/zenodo.834483
- Primary record: https://zenodo.org/records/834483
- License: **Creative Commons Attribution 4.0 International (CC BY 4.0)**,
  https://creativecommons.org/licenses/by/4.0/
- The record's machine-readable license identifier is `cc-by-4.0`. A snapshot
  of that primary metadata is retained in `SOURCE_METADATA.json`.
- Published: 2017-07-25. Retrieved: 2026-10-04.

The authors measured 64 loudspeaker positions in an anechoic chamber using a
B&K HATS without ear canals, a 12-second sweep, and loudspeakers equalized
before measurement. Source-to-head-center distance is 2.4 m. Published long
responses are 8192 samples at 48 kHz; the publisher already truncated them.

`default_anechoic.wav` selects source channel **21 (one-based)**, azimuth **0**
and elevation **0** radians, from the published long left and right WAV files.
Left and right samples are interleaved into a two-channel IEEE float32 WAV.
All published PCM24 sample amplitudes are exactly representable and preserved.
SPARC DSP's contribution is this channel selection and file-format conversion.
No gain normalization, EQ, minimum-phase conversion, resampling, trimming,
fading, or zero padding was applied to this derivative.

Please retain this attribution, the license link, and the change description
when redistributing the selected response. No author or institutional
endorsement of SPARC DSP is implied. Exact source URLs and checksums are in
`PROVENANCE.json`.

This is a measured **binaural head/transducer/equalization response**, not an
isolated microphone-only transfer function of the chamber. The public record
does not specify a certified chamber cutoff, loudspeaker model, equalizer
phase, or calibrated absolute amplitude. It must not be advertised as a
certified full-band 20 Hz anechoic reference. The selected data's magnitude is
about 33-35 dB below its 1 kHz magnitude at 20 Hz; independent inspection also
finds a weak direct-reference-to-tail-noise ratio in that region. A conservative
measured-target low-frequency floor around 125 Hz is an integration choice,
not a claim of chamber certification. Any policy below the supported region
must be separately identified by the application.


Both selected datasets are supplied under CC BY 4.0, including its Section 5
(as-is/as-available; no warranties and limitation of liability). The complete
legal text is retained at ../CC-BY-4.0.txt and
https://creativecommons.org/licenses/by/4.0/legalcode.en. Preserve supplied
copyright, attribution, licence and disclaimer notices, source links and change
indications. Commercial reuse and adaptation are allowed under those terms;
do not add terms or technical measures restricting recipients' licensed rights.
This notice does not grant rights to SPARC DSP's unrelated code, trademarks,
patents, or other bundled dependencies.
