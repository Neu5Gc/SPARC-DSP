# SPDX-License-Identifier: AGPL-3.0-only
"""Independent NumPy DSP primitives. All filter coefficients/states are float64."""
from __future__ import annotations

import numpy as np


def db(x):
    return 20 * np.log10(np.maximum(np.abs(x), 1e-15))


def response(taps, bins, nfft):
    return np.fft.rfft(taps, n=nfft)[bins]


def sos_response(sos, frequencies, sample_rate):
    z = np.exp(-2j * np.pi * frequencies / sample_rate)
    out = np.ones(len(frequencies), dtype=complex)
    for b0, b1, b2, a0, a1, a2 in np.asarray(sos).reshape(-1, 6):
        out *= (b0 + b1*z + b2*z*z) / (a0 + a1*z + a2*z*z)
    return out


def butterworth(fc, sr, highpass=False):
    w = 2*np.pi*fc/sr; c = np.cos(w); alpha = np.sin(w)/np.sqrt(2)
    b = [(1+c)/2, -(1+c), (1+c)/2] if highpass else [(1-c)/2, 1-c, (1-c)/2]
    return np.r_[np.asarray(b)/(1+alpha), 1, -2*c/(1+alpha), (1-alpha)/(1+alpha)]


def peaking(fc, q, gain, sr):
    a = 10**(gain/40); w = 2*np.pi*fc/sr; alpha = np.sin(w)/(2*q); c = np.cos(w)
    return np.array([1+alpha*a, -2*c, 1-alpha*a, 1+alpha/a, -2*c, 1-alpha/a])/(1+alpha/a)


def filter_sos(x, sos):
    out = np.asarray(x, dtype=np.float64).copy()
    for b0, b1, b2, a0, a1, a2 in np.asarray(sos).reshape(-1, 6):
        s1 = s2 = 0.0; y = np.empty_like(out)
        for i, v in enumerate(out):
            value = b0/a0*v + s1
            s1 = b1/a0*v - a1/a0*value + s2
            s2 = b2/a0*v - a2/a0*value
            y[i] = value
        out = y
    return out


def minimum_phase(log_magnitude):
    n = 2*(len(log_magnitude)-1)
    cep = np.fft.irfft(log_magnitude, n=n)
    c = np.zeros(n); c[0] = cep[0]; c[1:n//2] = 2*cep[1:n//2]; c[n//2] = cep[n//2]
    return np.fft.irfft(np.exp(np.fft.rfft(c)), n=n)


def smooth_log(f, values, octave=1/6):
    result = np.empty_like(values)
    for i, freq in enumerate(f):
        mask = (f >= freq*2**(-octave/2)) & (f <= freq*2**(octave/2))
        result[i] = np.mean(values[mask], axis=0)
    return result


def make_direct_filters(dataset, nfft, *, backend, enabled, maximum_boost_db=3.0,
                        maximum_cut_db=12.0, fir_taps=2048, iir_sections=12,
                        low_hz=700.0, high_hz=16000.0, refine=False):
    """Use training direct windows only; do not fit holdout or independently shift H."""
    sr = dataset.sample_rate; train = dataset.train; N = len(dataset.speakers)
    freqs = np.fft.rfftfreq(nfft, 1/sr)
    grid = np.unique(np.rint(np.geomspace(250, 20000, 500)*nfft/sr).astype(int))
    lf = freqs[grid]; spectra = []
    for p in train:
        row = []
        for i in range(N):
            a = dataset.arrivals[p, i]; end = dataset.direct_ends[p, i]
            start = max(0, int(np.floor(a))-32); t = np.arange(start, end)-a
            window = np.where(t < 0, .5+.5*np.cos(np.pi*t/32),
                              .5+.5*np.cos(np.pi*t/(end-a)))
            v = np.zeros(end); v[start:end] = dataset.impulses[p, i, start:end]*window
            row.append(db(response(v, grid, nfft)))
        spectra.append(row)
    direct = np.transpose(np.array(spectra), (0, 2, 1))  # train,frequency,speaker
    direct = np.stack([smooth_log(lf, v) for v in direct])
    reference = (lf >= 800) & (lf <= 4000)
    weights = np.array([dataset.positions[p].get("weight", 1) for p in train], float)
    weights /= weights.sum()
    levels = np.median(direct[:, reference], axis=1)
    speaker_levels = weights @ levels
    target_db = float(np.median(speaker_levels))
    q = []; reports = []
    for i in range(N):
        refinement = None
        measured = weights @ direct[:, :, i]
        desired = np.clip(target_db-measured, -max(0, maximum_cut_db-.5), maximum_boost_db-0.5)
        fade = np.clip(np.log2(lf/(low_hz/2))/np.log2(2), 0, 1)
        fade *= np.clip(np.log2((high_hz*1.3)/lf)/np.log2(1.3), 0, 1)
        desired *= fade
        if not enabled:
            q.append({"kind": "fir", "taps": np.array([1.0])}); reports.append({"enabled": False}); continue
        if backend == "fir":
            logmag = np.interp(freqs, lf, desired, left=0, right=0)*np.log(10)/20
            taps = minimum_phase(logmag)[:fir_taps]
            spec = np.fft.rfft(taps, n=nfft)
            q.append({"kind": "fir", "taps": taps})
        else:
            # Greedy bounded PEQ fitting; stable minimum-phase RBJ sections,
            # followed by realized-response evaluation (no global output scaling).
            sos = []; params = []; achieved = np.zeros(len(lf))
            for _ in range(iir_sections):
                residual = desired-achieved
                candidates = np.flatnonzero((lf >= low_hz/2) & (lf <= high_hz))
                c = candidates[np.argmax(abs(residual[candidates]))]
                fc = lf[c]; best = None
                for qq in (.5, 1, 2, 4):
                    gain = np.clip(residual[c], -6, 6)
                    section = peaking(fc, qq, gain, sr)
                    trial = achieved + db(sos_response([section], lf, sr))
                    score = np.mean((trial-desired)**2)
                    if best is None or score < best[0]: best = score, section, trial, qq, gain
                if np.mean((achieved-desired)**2) <= best[0]: break
                sos.append(best[1]); achieved = best[2]
                params.append([np.log(fc), np.log(best[3]), best[4]])
            sections = np.asarray(sos).reshape(-1, 6)
            if refine:
                from .peq import refine as refine_peq
                sections, refinement = refine_peq(params, lf, desired, sr, low_hz, high_hz,
                                                  maximum_boost_db, maximum_cut_db, freqs,
                                                  direct[:, :, i]-(target_db+levels[:, i]-speaker_levels[i])[:, None])
            spec = sos_response(sections, freqs, sr)
            q.append({"kind": "sos", "sos": sections})
        band = (lf >= low_hz) & (lf <= min(high_hz, 12000))
        after = measured + db(spec[grid]) - target_db
        reports.append({"enabled": True, "maximum_realized_boost_db": float(np.max(db(spec))),
                        "minimum_realized_gain_db": float(np.min(db(spec))),
                        "same_window_fit_rms_db": float(np.sqrt(np.mean(after[band]**2))),
                        "before_rms_db": float(np.sqrt(np.mean((measured[band]-target_db)**2))),
                        "within_boost_limit": bool(np.max(db(spec)) <= maximum_boost_db+.02),
                        "joint_refinement": refinement})
    return q, target_db, speaker_levels, reports


def direct_response(q, f, bins, nfft, sr):
    return np.stack([response(v["taps"], bins, nfft) if v["kind"] == "fir"
                     else sos_response(v["sos"], f, sr) for v in q], axis=1)


def low_basis(kind, f, bins, nfft, sr, cutoff, *, count, stride, lp_taps,
              dataset=None, strategy='logarithmic', max_decay_ms=500):
    lp = np.stack([butterworth(cutoff*.7, sr)]*2)
    if kind == "fir":
        impulse = np.zeros(lp_taps); impulse[0] = 1
        taps = filter_sos(impulse, lp)
        B = response(taps, bins, nfft)[:, None]*np.exp(-2j*np.pi*f[:, None]*np.arange(count)[None, :]*stride/sr)
        return B, {"kind": "fir", "lowpass_taps": taps, "stride": stride, "count": count}
    z = np.exp(-2j*np.pi*f/sr)
    columns = [np.ones(len(f), complex)]; denominators = []; numerators = []
    poles = [(fp, np.exp(-np.pi*(fp/2.5)/sr)) for fp in np.geomspace(16, cutoff*1.5, count)]
    if strategy == 'adaptive':
        from .poles import adaptive_poles
        poles = adaptive_poles(dataset, cutoff, count, max_decay_ms)
    for fp, radius in poles:
        angle = 2*np.pi*fp/sr
        a = np.array([1, -2*radius*np.cos(angle), radius*radius])
        scale = abs(a[0]+a[1]*np.exp(-1j*angle)+a[2]*np.exp(-2j*angle))
        b0 = np.array([scale, 0, 0]); b1 = scale/(2*np.sin(angle/2))*np.array([1, -1, 0])
        den = a[0]+a[1]*z+a[2]*z*z
        columns.extend([scale/den, (b1[0]+b1[1]*z)/den])
        denominators.append(a); numerators.extend([b0, b1])
    B = np.stack(columns, axis=1)*sos_response(lp, f, sr)[:, None]
    return B, {"kind": "iir", "denominators": np.asarray(denominators),
               "basis_numerators": np.asarray(numerators), "lowpass_sos": lp, "count": count,
               "pole_strategy": strategy, "pole_frequencies_hz": [float(v[0]) for v in poles],
               "pole_radii": [float(v[1]) for v in poles], "max_decay_ms": max_decay_ms if strategy == 'adaptive' else 1000}


def basis_response(meta, f, bins, nfft, sr):
    if meta["kind"] == "fir":
        return response(meta["lowpass_taps"], bins, nfft)[:, None]*np.exp(-2j*np.pi*f[:, None]*np.arange(meta["count"])[None, :]*meta["stride"]/sr)
    z = np.exp(-2j*np.pi*f/sr); cols = [np.ones(len(f), complex)]
    for k, a in enumerate(meta["denominators"]):
        den = a[0]+a[1]*z+a[2]*z*z
        for b in meta["basis_numerators"][2*k:2*k+2]:
            cols.append((b[0]+b[1]*z+b[2]*z*z)/den)
    return np.stack(cols, axis=1)*sos_response(meta["lowpass_sos"], f, sr)[:, None]


def project_matrix(values, caps, row_limit):
    """Euclidean projection onto per-cell disks intersected with complex row L1 balls."""
    mag = abs(values); clipped = np.minimum(mag, caps)
    over = clipped.sum(axis=2) > row_limit
    if over.any():
        r = mag[over]; bounds = caps[over]
        lo = np.zeros(len(r)); hi = r.max(axis=1)
        for _ in range(32):
            mid = (lo+hi)/2
            total = np.minimum(np.maximum(r-mid[:, None], 0), bounds).sum(axis=1)
            above = total > row_limit
            lo = np.where(above, mid, lo); hi = np.where(above, hi, mid)
        clipped[over] = np.minimum(np.maximum(r-hi[:, None], 0), bounds)
    return values * (clipped/np.maximum(mag, 1e-300))
