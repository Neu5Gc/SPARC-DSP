# SPDX-License-Identifier: AGPL-3.0-only
"""Training-only shared pole proposals, with broad coverage and bounded tails.

Late room modes guide dictionary resolution; these are not claimed inverse poles.
"""
import numpy as np


def adaptive_poles(dataset, cutoff, count, max_decay_ms):
    if dataset is None: raise ValueError('Adaptive poles require training measurements.')
    sr = dataset.sample_rate; nfft = 65536
    frequencies = np.fft.rfftfreq(nfft, 1/sr)
    select = (frequencies >= 16) & (frequencies <= cutoff*1.5)
    f = frequencies[select]; spectra = []
    weights = np.array([dataset.positions[p].get('weight', 1) for p in dataset.train], float)
    weights /= weights.sum()
    for p in dataset.train:
        paths = []
        for i in range(len(dataset.speakers)):
            at = int(np.ceil(dataset.arrivals[p, i]))
            left = at+round(.08*sr); right = min(int(dataset.lengths[p, i]), at+round(.6*sr))
            signal = dataset.impulses[p, i, left:right]
            tapered = signal*np.hanning(len(signal)) if len(signal) else np.zeros(1)
            power = abs(np.fft.rfft(tapered, n=nfft)[select])**2
            power /= max(float(np.sum(power)), 1e-30)
            paths.append(power)
        spectra.append(np.mean(paths, axis=0))
    score = weights@np.array(spectra)
    peaks = np.flatnonzero((score >= np.r_[score[0], score[:-1]]) &
                           (score >= np.r_[score[1:], score[-1]]))
    candidates = sorted(peaks, key=lambda k: (-round(float(score[k]), 12), float(f[k])))
    selected = []
    for k in candidates:
        if all(abs(np.log2(f[k]/v)) > .12 for v in selected): selected.append(float(f[k]))
        if len(selected) >= (count+1)//2: break
    if not selected: selected = [float(f[np.argmax(score)])]
    broad = max(2, count//2)
    maximum_radius = np.exp(-np.log(1000)/(sr*max_decay_ms/1000))
    poles = [(float(fp), float(min(np.exp(-np.pi*(fp/2.5)/sr), maximum_radius))) for fp in np.geomspace(16, cutoff*1.5, broad)]
    for k in range(count-broad):
        fp = selected[(k//2) % len(selected)]
        decay = min(max_decay_ms, (120, 500)[k % 2])/1000
        poles.append((fp, float(np.exp(-np.log(1000)/(sr*decay)))))
    return poles
