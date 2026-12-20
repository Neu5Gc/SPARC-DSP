# SPDX-License-Identifier: AGPL-3.0-only
"""Offline band ETC diagnostics and process resource evidence, never audio runtime."""
import ctypes
import os
import platform
import time
import numpy as np
from . import dsp


def resources():
    result = {"logical_processors": os.cpu_count(), "processor": os.environ.get("PROCESSOR_IDENTIFIER", platform.processor()),
              "blas_threads_requested": os.environ.get("OPENBLAS_NUM_THREADS", "unspecified"),
              "process_cpu_seconds": time.process_time()}
    if os.name == "nt":
        class Memory(ctypes.Structure):
            _fields_ = [("cb", ctypes.c_ulong), ("faults", ctypes.c_ulong)]+[
                (name, ctypes.c_size_t) for name in ("peak", "working", "peak_paged", "paged", "peak_nonpaged", "nonpaged", "pagefile", "peak_pagefile")]
        memory = Memory(); memory.cb = ctypes.sizeof(memory)
        kernel = ctypes.WinDLL("kernel32"); kernel.GetCurrentProcess.restype = ctypes.c_void_p
        psapi = ctypes.WinDLL("psapi")
        psapi.GetProcessMemoryInfo.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_ulong]
        if psapi.GetProcessMemoryInfo(kernel.GetCurrentProcess(), ctypes.byref(memory), memory.cb):
            result.update({"peak_working_set_bytes": memory.peak, "working_set_bytes": memory.working})
    return result


def analytic_power(signal):
    """Hilbert envelope power on padded causal responses (no acausal band filter)."""
    n = len(signal); h = np.zeros(n); h[0] = h[n//2] = 1; h[1:n//2] = 2
    return abs(np.fft.ifft(np.fft.fft(signal)*h))**2


def band_etc(dataset, model, matrix_response, evaluation_fft, drive_callback=None):
    sr = dataset.sample_rate; nfft = evaluation_fft(dataset, model)
    f = np.fft.rfftfreq(nfft, 1/sr); bins = np.arange(len(f))
    centers = [v for v in (31.5, 63, 125, 250, 500, 1000, 2000, 4000, 8000) if v*2**.5 < sr/2]
    analyses = []
    for center in centers:
        sos = [dsp.butterworth(center/2**.5, sr, True)]*2+[dsp.butterworth(center*2**.5, sr)]*2
        analysis = dsp.sos_response(sos, f, sr)
        ff = np.array([center-.01, center+.01])
        delay = -float(np.angle(dsp.sos_response(sos, ff, sr)[1]/dsp.sos_response(sos, ff, sr)[0]))/(2*np.pi*.02)*sr
        analyses.append((center, analysis, delay))
    reports = []; lowband_late = []
    low_analysis = dsp.sos_response([dsp.butterworth(model['settings']['support_high_hz'], sr)]*2, f, sr)
    for p, position in enumerate(dataset.positions):
        H = np.fft.rfft(dataset.impulses[p], n=nfft, axis=1).T
        Y = np.zeros((len(f), len(dataset.inputs)), complex)
        if model["backend"] == "fir":
            for i in range(len(dataset.speakers)):
                g = np.fft.rfft(model["fir"][i], n=nfft, axis=1).T
                Y += H[:, i, None]*g
                if p == 0 and drive_callback is not None: drive_callback(g[:, None], f, i)
        else:
            for first in range(0, len(f), 2048):
                b = bins[first:first+2048]
                g = matrix_response(model, b, nfft)
                Y[b] = np.einsum('fn,fnk->fk', H[b], g)
                if p == 0 and drive_callback is not None: drive_callback(g, f[b], 0)
        for j, primary in enumerate(dataset.primary):
            baseline = H[:, primary]*np.exp(-2j*np.pi*f*model["reference_delay_samples"]/sr)
            pre = np.fft.irfft(baseline*low_analysis, n=nfft)
            post = np.fft.irfft(Y[:, j]*low_analysis, n=nfft)
            at = int(dataset.arrivals[p, primary])+model['reference_delay_samples']+round(model['settings']['late_start_ms']*sr/1000)
            eb = float(pre[at:]@pre[at:]); ea = float(post[at:]@post[at:])
            lowband_late.append({'position': position['id'], 'split': position['split'], 'input': dataset.inputs[j]['id'],
                                 'start_after_arrival_ms': model['settings']['late_start_ms'],
                                 'absolute_energy_change_db': float(10*np.log10(max(ea, 1e-30)/max(eb, 1e-30)))})
            for center, analysis, delay in analyses:
                before = np.fft.irfft(baseline*analysis, n=nfft)
                after = np.fft.irfft(Y[:, j]*analysis, n=nfft)
                origin = dataset.arrivals[p, primary]+model["reference_delay_samples"]+delay
                # Acquisition truncation limits room evidence even if filters ring longer.
                observed_ms = (dataset.lengths[p, primary]-dataset.arrivals[p, primary])/sr*1000
                windows = []
                for lo, hi in ((-80, 0), (0, 20), (20, 80), (80, 300), (300, 500)):
                    left = max(0, round(origin+lo*sr/1000)); right = min(nfft, round(origin+hi*sr/1000))
                    eb = float(np.dot(before[left:right], before[left:right])); ea = float(np.dot(after[left:right], after[left:right]))
                    windows.append({"window_ms": [lo, hi], "before_energy": eb, "after_energy": ea,
                                    "change_db": float(10*np.log10(max(ea, 1e-30)/max(eb, 1e-30))),
                                    "complete_measured_window": bool(origin+lo*sr/1000 >= 0 and hi <= observed_ms),
                                    "near_digital_floor": bool(eb < max(float(np.dot(before, before))*1e-10, 1e-30))})
                total_b = float(np.dot(before, before)); total_a = float(np.dot(after, after))
                late = windows[3]
                fraction_change = late["change_db"]-10*np.log10(max(total_a, 1e-30)/max(total_b, 1e-30))
                eb = analytic_power(before); ea = analytic_power(after)
                peak = max(float(np.max(eb)), 1e-30)
                curves = []
                for t in range(-40, 501, 5):
                    a = max(0, round(origin+t*sr/1000)); b = min(nfft, a+round(.005*sr))
                    curves.append([t, float(10*np.log10(max(float(np.mean(eb[a:b])), 1e-30)/peak)),
                                   float(10*np.log10(max(float(np.mean(ea[a:b])), 1e-30)/peak))])
                reports.append({"position": position["id"], "split": position["split"], "input": dataset.inputs[j]["id"],
                                "center_hz": center, "analysis_group_delay_ms": delay/sr*1000,
                                "origin": "primary arrival + reference + causal analysis center group delay",
                                "arrival_qualified": dataset.timing_qualified, "observed_after_arrival_ms": observed_ms,
                                "windows": windows, "late_80_300_fraction_change_db": float(fraction_change),
                                "total_energy_change_db": float(10*np.log10(max(total_a, 1e-30)/max(total_b, 1e-30))),
                                "etc_5ms_db_relative_before_peak": curves})
    summary = []
    for center in centers:
        rows = [r for r in reports if r["center_hz"] == center]
        values = [r["windows"][3]["change_db"] for r in rows]
        fractions = [r["late_80_300_fraction_change_db"] for r in rows]
        summary.append({"center_hz": center, "late_80_300_change_median_db": float(np.median(values)),
                        "late_80_300_change_worst_db": float(max(values)),
                        "late_fraction_change_median_db": float(np.median(fractions))})
    return {"bands": summary, "per_position_input": reports, "lowband_late_energy": lowband_late,
            "notes": ["Negative energy change means less predicted energy; it is not a measured T60 reduction.",
                      "Same causal fourth-order HP and LP analysis for before/after; center group delay aligns gates approximately, not all frequencies exactly.",
                      "5 ms Hilbert-envelope ETC bins use the same before peak; causal signal-square energy is used for window integrals.",
                      "Finite recordings and unknown noise floors limit decay claims; Hilbert envelopes have analysis boundary leakage.",
                      "Fraction-normalized late energy distinguishes total attenuation from a change in temporal distribution."]}
