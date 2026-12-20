# SPDX-License-Identifier: AGPL-3.0-only
"""Low-band design-only time operators and convex per-seat loss constraints.

Only the operator is evaluated on a lower-rate Fourier grid. Exported filters
stay at 48 kHz; this adds no playback buffering or IIR delay.
"""
import numpy as np
from . import dsp


class TimeObjective:
    def __init__(self, dataset, Hfull, allf, q, basis, norm, target, delay, settings):
        self.dataset = dataset; self.settings = settings; self.sr = dataset.sample_rate
        self.stride = 2**max(0, int(np.floor(np.log2(self.sr/max(1500, 8*settings.support_high_hz)))))
        self.length = (len(allf)-1)*2//self.stride
        self.bins = np.arange(self.length//2+1); self.f = allf[self.bins]
        self.H = Hfull[:, self.bins]
        self.Q = dsp.direct_response(q, self.f, self.bins, (len(allf)-1)*2, self.sr)
        self.B = dsp.basis_response(basis, self.f, self.bins, (len(allf)-1)*2, self.sr)/norm
        self.analysis = dsp.sos_response([dsp.butterworth(settings.support_high_hz, self.sr)]*2, self.f, self.sr)
        self.target = target; self.delay = delay

    def windows(self, p, j):
        s = self.settings; primary = self.dataset.primary[j]
        origin = (self.dataset.arrivals[p, primary]+self.delay)/self.stride
        rate = self.sr/self.stride
        times = (np.arange(self.length)-origin)/rate*1000
        early = (times >= s.early_start_ms) & (times < s.early_end_ms)
        late = (times >= s.late_start_ms) & (times < s.late_end_ms)
        baseline = self.H[p, :, primary]*self.Q[:, primary]*np.exp(-2j*np.pi*self.f*self.delay/self.sr)
        before = np.fft.irfft(baseline*self.analysis, n=self.length)
        desired = np.fft.irfft(self.target[p, :, j]*self.analysis, n=self.length)
        energy = max(float(np.dot(desired[early], desired[early])),
                     float(np.dot(before[early], before[early]))*.01, 1e-20)
        return early, late, before, desired, energy

    def terms(self, p, j, maps, path_delays):
        early, late, before, desired, energy = self.windows(p, j)
        early_blocks = []; late_blocks = []
        for i, R in enumerate(maps):
            spectrum = self.H[p, :, i]*self.Q[:, i]*self.analysis
            spectrum *= np.exp(-2j*np.pi*self.f*path_delays[i]/self.sr)
            block = np.fft.irfft((self.B@R)*spectrum[:, None], n=self.length, axis=0)
            early_blocks.append(block[early]); late_blocks.append(block[late])
        s = self.settings
        a = np.r_[np.concatenate(early_blocks, axis=1)*np.sqrt(s.early_weight/energy),
                  np.concatenate(late_blocks, axis=1)*np.sqrt(s.late_weight/energy)]
        y = np.r_[(desired[early]-before[early])*np.sqrt(s.early_weight/energy),
                  -before[late]*np.sqrt(s.late_weight/energy)]
        return a.T@a, a.T@y, float(y@y)

    def loss(self, p, j, spectrum):
        early, late, before, desired, energy = self.windows(p, j)
        after = np.fft.irfft(spectrum*self.analysis, n=self.length)
        e0 = before[early]-desired[early]; e1 = after[early]-desired[early]
        l0 = before[late]; l1 = after[late]
        return {"early_before": float(e0@e0/energy), "early_after": float(e1@e1/energy),
                "late_before": float(l0@l0/energy), "late_after": float(l1@l1/energy)}


def quadratic_value(matrix, rhs, constant, x):
    return max(float(x@matrix@x-2*rhs@x+constant), 0.)


def ellipsoid_setup(matrix, rhs, constant, limit):
    eig, vec = np.linalg.eigh(matrix)
    eig = np.maximum(eig, 0)
    return {"eig": eig, "vec": vec, "rhs": vec.T@rhs, "constant": constant, "limit": limit}


def project_ellipsoid(value, constraint):
    """Exact Euclidean quadratic-sublevel projection to bisection precision."""
    eig, vec, rhs = constraint['eig'], constraint['vec'], constraint['rhs']
    v = vec.T@value; constant = constraint['constant']; limit = constraint['limit']
    def point(t): return (v+t*rhs)/(1+t*eig)
    def loss(x): return float(np.sum(eig*x*x-2*rhs*x)+constant)
    if loss(v) <= limit: return value.copy()
    lo = 0.; hi = 1.
    for _ in range(60):
        if loss(point(hi)) <= limit: break
        hi *= 2
    else: raise ValueError("Seat protection projection has no bounded feasible point.")
    for _ in range(40):
        mid = (lo+hi)/2
        if loss(point(mid)) > limit: lo = mid
        else: hi = mid
    return vec@point(hi)


def evaluate_objective(dataset, model):
    """Same design criterion, using the exact reloaded realization, no refitting."""
    from .generator import Settings, grids, target_response, matrix_response
    s = Settings.parse(model['settings']); nfft = model['nfft']; sr = dataset.sample_rate
    allf, bins, _ = grids(nfft, sr); f = allf[bins]
    H = np.fft.rfft(dataset.impulses, n=nfft, axis=2).transpose(0, 2, 1)/10**(model['target_level_db']/20)
    Q = dsp.direct_response(model['direct'], f, bins, nfft, sr)
    T = target_response(dataset, H[:, bins], f, Q, model['target_level_db'], model['reference_delay_samples'], s)/10**(model['target_level_db']/20)
    baseline = np.stack([H[:, bins, p]*Q[:, p]*np.exp(-2j*np.pi*f*model['reference_delay_samples']/sr) for p in dataset.primary], axis=2)
    blend = np.clip(np.log(s.support_high_hz/np.maximum(f, .1))/np.log(1/.65), 0, 1)
    blend *= np.clip((f-s.correction_low_hz/2)/(s.correction_low_hz/2), 0, 1)
    weight = np.where((f >= s.correction_low_hz) & (f <= s.support_high_hz), 1, .3)
    Y = np.einsum('pfn,fnk->pfk', H[:, bins], matrix_response(model, bins, nfft))
    desired = baseline+blend[None, :, None]*(T-baseline)
    before = np.mean(abs((baseline-desired)*weight[None, :, None])**2, axis=1)
    after = np.mean(abs((Y-desired)*weight[None, :, None])**2, axis=1)
    temporal = None; yt = None
    if s.early_weight or s.late_weight:
        stride = 2**max(0, int(np.floor(np.log2(sr/max(1500, 8*s.support_high_hz)))))
        tb = np.arange(nfft//stride//2+1); tf = allf[tb]
        tq = dsp.direct_response(model['direct'], tf, tb, nfft, sr)
        tt = target_response(dataset, H[:, tb], tf, tq, model['target_level_db'], model['reference_delay_samples'], s)/10**(model['target_level_db']/20)
        temporal = TimeObjective(dataset, H, allf, model['direct'], model['basis'], np.ones(model['coefficients'].shape[2]), tt, model['reference_delay_samples'], s)
        yt = np.einsum('pfn,fnk->pfk', H[:, tb], matrix_response(model, tb, nfft))
    rows = []
    for p, position in enumerate(dataset.positions):
        for j, inp in enumerate(dataset.inputs):
            time = temporal.loss(p, j, yt[p, :, j]) if temporal else {}
            b, a = float(before[p, j]), float(after[p, j])
            if temporal:
                b += s.early_weight*time['early_before']+s.late_weight*time['late_before']
                a += s.early_weight*time['early_after']+s.late_weight*time['late_after']
            rows.append({'position': position['id'], 'split': position['split'], 'input': inp['id'],
                         'baseline_loss': b, 'realized_loss': a, 'loss_ratio': a/max(b, 1e-8), **time})
    train_rows = [r for r in rows if r['split'] == 'train']
    worst = max(r['loss_ratio'] for r in train_rows)
    return {'per_position_input': rows, 'maximum_train_loss_ratio': worst,
            'protection_enabled': s.seat_protection, 'maximum_regression_db': s.seat_max_regression_db,
            'protection_pass': bool(not s.seat_protection or worst <= 10**(s.seat_max_regression_db/10)+s.solver_tolerance),
            'design_time_sample_rate': sr/temporal.stride if temporal else None,
            'notes': ['Hard protection is on this composite modeled loss per training seat/input, relative to the primary path after direct EQ.',
                      'Holdout does not enter fitting or protection; its losses are reported separately.',
                      'Low-rate Fourier time operator is design-only; full-rate octave ETC remains separate evidence.',
                      'Composite loss protection does not imply that every band or every magnitude/phase metric improves.']}
