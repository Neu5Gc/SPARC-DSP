# SPDX-License-Identifier: AGPL-3.0-only
"""Offline full-matrix generator: causal FIR / fixed-pole IIR with ADMM drive bounds.

This tool has no audio device or installation API. Final acceptance is distinct
from solver convergence, and is evaluated using exported/reloaded realizations.
"""
from __future__ import annotations

from dataclasses import asdict, dataclass, fields
import hashlib
import json
from pathlib import Path
import time

import numpy as np

from . import dsp
from .optimizer import optimize
from .measurement import Dataset, finite_number, integer


@dataclass
class Settings:
    backend: str = "fir"
    design_domain: str = "physical"
    support_high_hz: float = 120
    correction_low_hz: float = 25
    target_rolloff_hz: float = 10
    reference_delay_ms: float = 9.666666666666666
    new_runtime_latency_ms: float = 5.333333333333333
    max_additional_delay_ms: float = 15
    fir_basis_count: int = 48
    fir_stride: int = 64
    lowpass_taps: int = 8192
    iir_sections: int = 16
    helper_extra_ms: float = 1
    max_row_gain_db: float = 6
    max_path_gain_db: float = 6
    max_helper_gain_db: float = -6
    helper_stopband_db: float = -35
    regularization: float = .01
    admm_rho: float = 1
    iterations: int = 800
    solver_tolerance: float = .002
    direct_enabled: bool = True
    direct_max_boost_db: float = 3
    direct_max_cut_db: float = 12
    direct_low_hz: float = 700
    direct_high_hz: float = 16000
    direct_fir_taps: int = 2048
    direct_iir_sections: int = 12
    max_magnitude_rms_db: float = 3
    max_phase_rms_deg: float = 30
    max_position_worsening_db: float = 1
    max_direct_rms_db: float = 3
    late_start_ms: float = 80
    early_weight: float = 0
    late_weight: float = 0
    early_start_ms: float = -10
    early_end_ms: float = 20
    late_end_ms: float = 300
    seat_normalize: bool = False
    seat_protection: bool = False
    seat_max_regression_db: float = 0
    direct_peq_refine: bool = False
    iir_pole_strategy: str = "logarithmic"
    iir_max_decay_ms: float = 500

    @classmethod
    def parse(cls, values):
        unknown = set(values)-{f.name for f in fields(cls)}
        if unknown: raise ValueError(f"Unknown settings: {sorted(unknown)}")
        values = dict(values)
        if values.get("backend") == "iir":
            for key in ("reference_delay_ms", "new_runtime_latency_ms", "helper_extra_ms"):
                values.setdefault(key, 0)
                if values[key] != 0:
                    raise ValueError("IIR zero-added-delay contract requires all explicit delays to be zero.")
        s = cls(**values)
        if s.backend not in ("fir", "iir"): raise ValueError("backend must be fir or iir.")
        if s.design_domain not in ('physical', 'source'):
            raise ValueError('design_domain must be physical or source.')
        booleans = ('direct_enabled', 'seat_normalize', 'seat_protection', 'direct_peq_refine')
        for key in booleans:
            if not isinstance(getattr(s, key), bool): raise ValueError(f"{key} must be boolean.")
        if s.iir_pole_strategy not in ('logarithmic', 'adaptive'):
            raise ValueError('iir_pole_strategy must be logarithmic or adaptive.')
        for f in fields(cls):
            if f.name not in ("backend", "iir_pole_strategy", "design_domain")+booleans:
                finite_number(getattr(s, f.name), f.name)
        if not isinstance(s.direct_enabled, bool): raise ValueError("direct_enabled must be boolean.")
        for k, lo, hi in [("fir_basis_count", 8, 96), ("fir_stride", 1, 96),
                          ("lowpass_taps", 1024, 16384), ("iir_sections", 4, 32),
                          ("iterations", 1, 1000), ("direct_fir_taps", 128, 8192),
                          ("direct_iir_sections", 1, 32)]:
            setattr(s, k, integer(getattr(s, k), k, lo, hi))
        for k, lo, hi in [("support_high_hz", 50, 300), ("correction_low_hz", 10, 100),
                          ("target_rolloff_hz", 1, 40), ("helper_extra_ms", 0, 30),
                          ("max_row_gain_db", 0, 18), ("max_path_gain_db", 0, 18),
                          ("max_helper_gain_db", -36, 6), ("helper_stopband_db", -80, -12),
                          ("regularization", 1e-6, 100), ("admm_rho", .001, 100),
                          ("solver_tolerance", 1e-6, .02), ("direct_max_boost_db", .5, 12),
                          ("direct_max_cut_db", 0, 30), ("direct_low_hz", 250, 4000),
                          ("direct_high_hz", 4000, 20000), ("max_magnitude_rms_db", .1, 12),
                          ("max_phase_rms_deg", 1, 90), ("max_position_worsening_db", 0, 6),
                          ("max_direct_rms_db", .1, 12),
                          ("late_start_ms", 20, 300), ('late_end_ms', 100, 600),
                          ('early_start_ms', -50, 0), ('early_end_ms', 1, 80),
                          ('early_weight', 0, 20), ('late_weight', 0, 20),
                          ('seat_max_regression_db', 0, 3), ('iir_max_decay_ms', 80, 1000)]:
            finite_number(getattr(s, k), k, lo, hi)
        if s.early_end_ms >= s.late_start_ms or s.late_start_ms >= s.late_end_ms:
            raise ValueError('Early/late windows must be ordered and nonoverlapping.')
        if s.correction_low_hz >= .65*s.support_high_hz:
            raise ValueError("No usable correction passband below the transition.")
        finite_number(s.max_additional_delay_ms, "max_additional_delay_ms", 0, 15)
        finite_number(s.reference_delay_ms, "reference_delay_ms", 0, 15)
        finite_number(s.new_runtime_latency_ms, "new_runtime_latency_ms", 0, 15)
        if s.reference_delay_ms+s.new_runtime_latency_ms > s.max_additional_delay_ms+1e-9:
            raise ValueError("Reference + newly added runtime delay exceeds the 15 ms budget.")
        # A full-rate kernel is exported; no unaccounted multirate buffering.
        if s.reference_delay_ms*48 != round(s.reference_delay_ms*48):
            raise ValueError("Reference delay must be an integer number of 48 kHz samples.")
        return s


def grids(nfft, sr):
    allf = np.fft.rfftfreq(nfft, 1/sr)
    f = np.unique(np.r_[0, np.geomspace(12, 800, 160), np.arange(20, 400, 5),
                         np.geomspace(850, 23500, 70), sr/2])
    fit = np.unique(np.clip(np.rint(f*nfft/sr).astype(int), 0, nfft//2))
    dense = np.unique(np.r_[np.flatnonzero(allf <= 1000),
                            np.rint(np.geomspace(1001, sr/2, 1100)*nfft/sr).astype(int)])
    return allf, fit, dense


def caps_for(dataset, f, s):
    return np.stack([caps_row(dataset, i, f, s) for i in range(len(dataset.speakers))], axis=1)


def caps_row(dataset, i, f, s):
    if s.design_domain == 'source':
        # Unit scaling for unconstrained low-band coefficients; only helper
        # leakage beyond the transition is a hard constraint. Recorded speaker
        # operating limits do not describe a virtual response basis's load.
        caps = np.ones((len(f), len(dataset.inputs)))
        for j, primary in enumerate(dataset.primary):
            if i != primary: caps[f >= 2*s.support_high_hz, j] = 10**(s.helper_stopband_db/20)
        return caps
    caps = np.full((len(f), len(dataset.inputs)), 10**(s.max_path_gain_db/20))
    floor = 10**(s.helper_stopband_db/20)
    upper = np.clip((s.support_high_hz-f)/(.25*s.support_high_hz), 0, 1)
    speaker = dataset.speakers[i]
    # Own programme path is retained; actuator protection is a separate contract.
    lo, hi = speaker["low_hz"], min(speaker["high_hz"], s.support_high_hz)
    profile = upper*np.clip((f-lo)/max(5, lo*.2), 0, 1)*np.clip((hi-f)/max(5, hi*.15), 0, 1)
    limit = np.maximum(floor, 10**(s.max_helper_gain_db/20)*profile)
    for j, primary in enumerate(dataset.primary):
        if i != primary: caps[:, j] = limit
    return caps


def target_response(dataset, H, f, q, target_db, delays, settings):
    """Geometry-specific primary arrivals; train reference defines position level.

    Evaluation target levels may use the held-out position's broadband level,
    but that data never enters coefficients, EQ, pole selection or normalization.
    """
    # Fixed reference grid independent of optimization/validation grid density.
    rf = np.fft.rfftfreq(32768, 1/48000)
    rh = np.fft.rfft(dataset.impulses, n=32768, axis=2)
    level = np.median(dsp.db(rh[:, :, (rf >= 800) & (rf <= 4000)]), axis=2)
    reference = np.mean(level[dataset.train], axis=0)
    roll = dsp.sos_response([dsp.butterworth(settings.target_rolloff_hz, 48000, True)], f, 48000)
    target = []
    for j, primary in enumerate(dataset.primary):
        amplitude = 10**((target_db+level[:, primary]-reference[primary])/20)
        arrival = dataset.arrivals[:, primary]+delays
        target.append(amplitude[:, None]*roll[None, :]*np.exp(-2j*np.pi*f[None, :]*arrival[:, None]/48000))
    return np.stack(target, axis=2)


def solve(dataset: Dataset, settings: Settings, progress=None):
    settings = Settings.parse(asdict(settings))
    start = time.monotonic(); sr = dataset.sample_rate
    P, N, _ = dataset.impulses.shape; K = len(dataset.inputs)
    d = round(settings.reference_delay_ms*sr/1000)
    train = dataset.train
    length = int(np.max(dataset.lengths[train]))
    # FFT supports linear room * FIR composition plus all explicit helper delays.
    max_spread = int(np.ptp(dataset.arrivals[train]))+d+round(settings.helper_extra_ms*48)
    support = settings.lowpass_taps+settings.fir_stride*settings.fir_basis_count+settings.direct_fir_taps+max_spread
    if settings.backend == "iir":
        support = max(support, sr, round(settings.iir_max_decay_ms*48*3) if settings.iir_pole_strategy == 'adaptive' else 0)
    nfft = 1 << max(16, (length+support-1).bit_length())
    if nfft > 1048576: raise ValueError("Linear prediction FFT exceeds the offline budget.")
    allf, fit, dense = grids(nfft, sr); f = allf[fit]
    raw_m = settings.fir_basis_count if settings.backend == "fir" else 1+2*settings.iir_sections
    raw_d = N*raw_m
    if raw_d > 1600 or K*raw_d*raw_d > 55_000_000:
        raise ValueError("Solver matrix exceeds its 1600-variable / 55M-factor budget; reduce the basis count.")
    # Conservative planning estimate, not a guarantee of a platform's allocator peak.
    estimated = (dataset.impulses.nbytes + P*N*(nfft//2+1)*16 +
                 K*raw_d*raw_d*24 + len(dense)*N*K*152 + N*K*support*16)
    if settings.seat_protection: estimated += len(train)*K*raw_d*raw_d*24
    if estimated > 2*1024**3:
        raise ValueError("Estimated offline working storage exceeds 2 GiB; reduce positions, IR support or basis count.")
    Hfull = np.fft.rfft(dataset.impulses, n=nfft, axis=2).transpose(0, 2, 1)
    q, target_db, _, direct_report = dsp.make_direct_filters(
        dataset, nfft, backend=settings.backend, enabled=settings.direct_enabled,
        maximum_boost_db=settings.direct_max_boost_db, maximum_cut_db=settings.direct_max_cut_db,
        fir_taps=settings.direct_fir_taps, iir_sections=settings.direct_iir_sections,
        low_hz=settings.direct_low_hz, high_hz=settings.direct_high_hz,
        refine=settings.direct_peq_refine)
    Q = dsp.direct_response(q, f, fit, nfft, sr)
    scale = 10**(target_db/20)
    H = Hfull[:, fit]/scale
    T = target_response(dataset, Hfull[:, fit], f, Q, target_db, d, settings)/scale
    B, basis = dsp.low_basis(settings.backend, f, fit, nfft, sr, settings.support_high_hz,
                            count=settings.fir_basis_count if settings.backend == "fir" else settings.iir_sections,
                            stride=settings.fir_stride, lp_taps=settings.lowpass_taps,
                            dataset=dataset, strategy=settings.iir_pole_strategy,
                            max_decay_ms=settings.iir_max_decay_ms)
    norm = np.maximum(np.sqrt(np.mean(abs(B)**2, axis=0)), 1e-8); B /= norm
    weights = np.array([dataset.positions[p].get("weight", 1) for p in train], float)
    weights /= weights.sum()
    blend = np.clip(np.log(np.maximum(settings.support_high_hz, 1)/np.maximum(f, .1))/np.log(1/.65), 0, 1)
    blend *= np.clip((f-settings.correction_low_hz/2)/(settings.correction_low_hz/2), 0, 1)
    fweight = np.where((f >= settings.correction_low_hz) & (f <= settings.support_high_hz), 1, .3)
    fc = allf[dense]
    Qc = dsp.direct_response(q, fc, dense, nfft, sr)
    Bc = dsp.basis_response(basis, fc, dense, nfft, sr)/norm
    path_delays = np.zeros((N, K), int)
    if settings.backend == "fir":
        for j, primary in enumerate(dataset.primary):
            for i in range(N):
                if i != primary:
                    path_delays[i, j] = max(0, int(np.ceil(np.max(dataset.arrivals[train, primary]-dataset.arrivals[train, i])))+d+round(settings.helper_extra_ms*48))
    caps = caps_for(dataset, fc, settings)*.97
    # Source B*G coefficients never drive the measured speakers. Keep inverse
    # regularization and the helper stop band, but no physical effort hard caps.
    row_limit = (10**(settings.max_row_gain_db/20)*.97
                 if settings.design_domain == 'physical' else float('inf'))
    temporal = None
    if settings.early_weight or settings.late_weight:
        from .objectives import TimeObjective
        stride = 2**max(0, int(np.floor(np.log2(sr/max(1500, 8*settings.support_high_hz)))))
        tbins = np.arange(nfft//stride//2+1); tf = allf[tbins]
        tq = dsp.direct_response(q, tf, tbins, nfft, sr)
        tt = target_response(dataset, Hfull[:, tbins], tf, tq, target_db, d, settings)/scale
        temporal = TimeObjective(dataset, Hfull/scale, allf, q, basis, norm, tt, d, settings)
    c, stats = optimize(B, Bc, Q, Qc, H, T, f, fc, train, weights, blend, fweight,
                        dataset.primary, path_delays, d, sr, caps, row_limit, settings, temporal, progress)
    if settings.design_domain == 'source' and temporal is None and not settings.seat_protection:
        tc = target_response(dataset, Hfull[:, dense], fc, Qc, target_db, d, settings)/scale
        c, stats = source_acoustic_refinement(dataset, settings, Hfull[:, dense]/scale, tc,
            fc, Bc, Qc, c, path_delays, d, weights, stats, progress)
    model = {"schema_version": 1, "sample_rate": sr, "backend": settings.backend,
             "speakers": dataset.speakers, "inputs": dataset.inputs,
             "source_measurements": dataset.sources, "timing_qualified": dataset.timing_qualified,
             "coefficient_precision": "float32 FIR / float64 IIR",
             "reference_delay_samples": d, "path_delays": path_delays,
             "coefficients": c/norm[None, None, :], "basis": basis, "direct": q,
             "primary": dataset.primary, "nfft": nfft, "target_level_db": target_db,
             "settings": asdict(settings)}
    stats.update({"elapsed_seconds": time.monotonic()-start, "direct": direct_report,
                  "estimated_working_storage_bytes": estimated, "design_fft_size": nfft,
                  "fit_frequency_count": len(fit), "constraint_frequency_count": len(dense)})
    return realize(model), stats


def _acoustic_residual(z, derivative, weights, magnitude_limit, phase_limit, with_jacobian=True):
    """Dimensionless target-relative dB/phase residual and exact real Jacobian."""
    safe = np.where(abs(z) > 1e-12, z, 1e-12+0j)
    magnitude = (20/np.log(10)/magnitude_limit)*np.log(np.maximum(abs(z), 1e-12))
    phase = np.angle(z)/phase_limit
    residual = np.r_[(weights*magnitude).ravel(), (weights*phase).ravel()]
    if not with_jacobian:return residual,None
    ratio = derivative/safe[:, :, None]
    jacobian = np.concatenate([(weights[:, :, None]*ratio.real*20/np.log(10)/magnitude_limit).reshape(-1, derivative.shape[2]),
                               (weights[:, :, None]*ratio.imag/phase_limit).reshape(-1, derivative.shape[2])])
    return residual, jacobian


def source_acoustic_refinement(dataset, settings, H, target, f, basis, direct,
                               coefficients, path_delays, delay, weights, stats, progress=None):
    """Additional causal SOURCE candidate, fitted only on training positions.

    Complex linear least squares is not a dB/phase fit: a low-pressure answer
    can reduce its complex residual while failing the stated acoustic target.
    This bounded primary-correction subspace keeps the existing full-matrix
    helper seed and minimizes those two acoustic quantities directly. It adds
    no helper gain, output trim, reference shift or constraint
    exemption. The final exported full-grid gates remain the sole acceptance.
    """
    started=time.monotonic()
    train=dataset.train; band=(f >= settings.correction_low_hz)&(f <= .65*settings.support_high_hz)
    if not np.any(band):return coefficients,stats
    # ADMM/PH-R feasibility is approximate. Plan strictly INSIDE the unchanged
    # final limits, so a tolerance-sized squared-RMS excess cannot cross them.
    constraint_margin=.9999/np.sqrt(1+settings.solver_tolerance)
    phase_limit=settings.max_phase_rms_deg*np.pi/180
    phase_bound=phase_limit*constraint_margin
    acoustic_weights=np.sqrt(weights[:, None]/np.count_nonzero(band))
    phase_base=np.exp(-2j*np.pi*f*delay/dataset.sample_rate)
    blend=np.clip(np.log(settings.support_high_hz/np.maximum(f,.1))/np.log(1/.65),0,1)
    blend*=np.clip((f-settings.correction_low_hz/2)/(settings.correction_low_hz/2),0,1)
    result=coefficients.copy(); reports=[]; selected=[]
    original_stats=dict(stats)
    for j,primary in enumerate(dataset.primary):
        if progress:progress(dict(phase='Fitting source acoustic magnitude and phase',input=j+1,inputs=len(dataset.inputs)))
        # Whiten the actual output effort; do not regularize arbitrary basis units.
        effort=basis*direct[:,primary,None]
        gram=(effort.conj().T@effort).real/len(f)
        eigen,vectors=np.linalg.eigh(gram); keep=eigen>max(float(eigen[-1])*1e-9,1e-18)
        if not np.any(keep):reports.append(dict(input=j,converged=False,reason='empty effort rank'));selected.append(False);continue
        mapping=vectors[:,keep]/np.sqrt(eigen[keep])
        x=(vectors[:,keep].T@coefficients[primary,j])*np.sqrt(eigen[keep])
        old=(basis@coefficients[:,j].T)*direct*np.exp(-2j*np.pi*f[:,None]*path_delays[None,:,j]/dataset.sample_rate)
        old[:,primary]+=direct[:,primary]*phase_base
        old_y=np.einsum('pfn,fn->pf',H[train],old)
        own_phase=np.exp(-2j*np.pi*f*path_delays[primary,j]/dataset.sample_rate)
        own_plant=H[train,:,primary]*direct[None,:,primary]*own_phase[None]
        fixed_y=old_y-own_plant*(basis@coefficients[primary,j])[None]
        relative=own_plant[:,band]/target[train,:,j][:,band]
        before=H[train,:,primary][:,band]*phase_base[None,band]/target[train,:,j][:,band]
        before_rms=np.sqrt(np.mean(dsp.db(before)**2,axis=1))
        magnitude_bounds=np.maximum(1e-12,np.minimum(settings.max_magnitude_rms_db,
            before_rms+settings.max_position_worsening_db))
        planned_magnitude_bounds=magnitude_bounds*constraint_margin
        z0=fixed_y[:,band]/target[train,:,j][:,band]
        derivative=relative[:,:,None]*(basis[band]@mapping)[None]
        stop=.3*(1-blend[:,None])*effort/np.sqrt(len(f))
        stop=stop@mapping; stop_gram=(stop.conj().T@stop).real
        multipliers=np.zeros(2*len(train));rho=10.
        def objective(value,with_jacobian=False):
            z=z0+np.einsum('pfm,m->pf',derivative,value)
            residual,jacobian=_acoustic_residual(z,derivative,acoustic_weights,settings.max_magnitude_rms_db,phase_limit,with_jacobian)
            loss=.5*(float(residual@residual)+settings.regularization*float(value@value)+float(value@stop_gram@value))
            if with_jacobian:
                penalty=settings.regularization*value+stop_gram@value
                acoustic_gradient=jacobian.T@residual;gradient=acoustic_gradient+penalty
                hessian=jacobian.T@jacobian+settings.regularization*np.eye(len(value))+stop_gram
            constraints=[];count=np.count_nonzero(band)
            # Actual per-position RMS bounds, rather than an arbitrary phase
            # trade-off. PH-R multipliers are nonnegative and the line search
            # sees the SAME augmented objective as its analytic derivative.
            for kind in range(2):
                for seat,weight in enumerate(weights):
                    start=(kind*len(train)+seat)*count;end=start+count
                    rr=residual[start:end]
                    normalization=weight*((planned_magnitude_bounds[seat]/settings.max_magnitude_rms_db)**2 if kind==0 else (phase_bound/phase_limit)**2)
                    violation=float(rr@rr/normalization-1);constraints.append(violation)
                    k=kind*len(train)+seat;active=max(0.,multipliers[k]+rho*violation)
                    loss+=(active*active-multipliers[k]*multipliers[k])/(2*rho)
                    if with_jacobian and active:
                        jj=jacobian[start:end]
                        dg=2*(jj.T@rr)/normalization
                        gradient+=active*dg
                        hessian+=2*active/normalization*(jj.T@jj)+rho*np.outer(dg,dg)
            if not with_jacobian:return loss
            stationarity=float(np.max(abs(gradient))/max(1.,float(np.max(abs(acoustic_gradient))),float(np.max(abs(penalty)))))
            return loss,gradient,hessian,stationarity,np.asarray(constraints)
        if objective(np.zeros_like(x))<objective(x):x=np.zeros_like(x)
        converged=False;reason='acoustic feasibility not established';initial_loss=objective(x)
        iterations=0;previous_excess=float('inf');outer=0
        while iterations<settings.iterations and outer<8:
            outer+=1
            for _ in range(min(100,settings.iterations-iterations)):
                iterations+=1;loss,gradient,hessian,stationarity,constraints=objective(x,True)
                if stationarity<=settings.solver_tolerance:break
                step=np.linalg.solve(hessian,-gradient);slope=float(gradient@step);alpha=1.;accepted=False
                for _ in range(32):
                    trial=x+alpha*step;trial_loss=objective(trial)
                    if np.isfinite(trial_loss) and trial_loss<=loss+1e-4*alpha*slope:
                        x=trial;accepted=True;break
                    alpha*=.5
                if not accepted:reason='line search retained previous candidate';break
            loss,_,_,stationarity,constraints=objective(x,True)
            excess=max(0.,float(np.max(constraints)))
            complementarity=float(np.max(abs(multipliers*constraints)))
            if stationarity<=settings.solver_tolerance and max(excess,complementarity)<=settings.solver_tolerance:
                converged=True;reason='feasibility, complementarity and gradient stationarity';break
            multipliers=np.maximum(0,multipliers+rho*constraints)
            if excess>.5*previous_excess:rho=min(1e6,rho*10)
            previous_excess=excess
        loss,_,_,stationarity,constraints=objective(x,True)
        excess=max(0.,float(np.max(constraints)));complementarity=float(np.max(abs(multipliers*constraints)))
        converged=bool(converged and max(stationarity,excess,complementarity)<=settings.solver_tolerance)
        candidate=mapping@x
        new_y=fixed_y+own_plant*(basis@candidate)[None]
        def score(y):
            ratio=y[:,band]/target[train,:,j][:,band]
            mag=np.sqrt(np.mean(dsp.db(ratio)**2,axis=1))
            phase=np.sqrt(np.mean((np.angle(ratio)*180/np.pi)**2,axis=1))
            return float(max(np.max(mag/magnitude_bounds),np.max(phase/settings.max_phase_rms_deg)))
        old_score=score(old_y);new_score=score(new_y)
        use=converged and stats['converged'] and np.isfinite(candidate).all() and new_score<=1 and new_score<old_score
        if use:result[primary,j]=candidate
        selected.append(bool(use));reports.append(dict(input=j,converged=converged,selected=bool(use),iterations=iterations,
            stationarity_scaled=stationarity,initial_objective=initial_loss,objective=loss,reason=reason,
            acoustic_relative_excess=excess,complementarity=complementarity,outer_iterations=outer,final_penalty=rho,
            magnitude_rms_db=(np.sqrt(np.maximum(0,1+constraints[:len(train)]))*planned_magnitude_bounds).tolist(),
            training_magnitude_limits_db=magnitude_bounds.tolist(),
            phase_rms_deg=(np.sqrt(np.maximum(0,1+constraints[len(train):]))*phase_bound*180/np.pi).tolist(),
            training_gate_ratio_before=old_score,training_gate_ratio_after=new_score,rank=int(np.count_nonzero(keep))))
    updated=dict(stats);updated['source_acoustic_refinement']=dict(method='fixed full-matrix helpers + primary causal acoustic RMS constraints / PH-R augmented Lagrangian / Gauss-Newton Armijo',
        training_only=True,reference_delay_unchanged=True,regularization=settings.regularization,
        helpers_preserved=True,constraint_planning_margin=constraint_margin,
        outside_band_identity_weight=.3,stationarity_tolerance=settings.solver_tolerance,
        elapsed_seconds=time.monotonic()-started,columns=reports)
    if any(selected):
        updated['initial_linear_admm']=original_stats
        updated['converged']=bool(original_stats['converged'] and all(row['converged'] for row,chosen in zip(reports,selected) if chosen))
        updated['selected_solver']='source acoustic Gauss-Newton / retained linear ADMM columns'
        updated['history_scope']='initial linear ADMM; nonlinear convergence is recorded per source column'
        updated['iterations']=original_stats.get('iterations',0)+sum(row.get('iterations',0) for row in reports)
        updated['stationarity_relative']=max([row['stationarity_scaled'] for row,chosen in zip(reports,selected) if chosen]
            +([original_stats['stationarity_relative']] if not all(selected) else []))
    return result,updated


def realize(model):
    """Produce the exact export realization; predictions must use these coefficients."""
    result = dict(model); c = model["coefficients"]; N, K, M = c.shape
    if model["backend"] == "fir":
        paths = []
        for i in range(N):
            row = []
            for j in range(K):
                sparse = np.zeros((M-1)*model["basis"]["stride"]+1)
                sparse[::model["basis"]["stride"]] = c[i, j]
                low = np.convolve(sparse, model["basis"]["lowpass_taps"])
                delay = int(model["path_delays"][i, j]); low = np.r_[np.zeros(delay), low]
                if i == model["primary"][j]:
                    if len(low) <= model["reference_delay_samples"]:
                        low = np.pad(low, (0, model["reference_delay_samples"]+1-len(low)))
                    low[model["reference_delay_samples"]] += 1
                row.append(np.convolve(low, model["direct"][i]["taps"]))
            paths.append(row)
        length = max(len(v) for row in paths for v in row)
        fir = np.zeros((N, K, length), dtype=np.float64)
        for i in range(N):
            for j in range(K): fir[i, j, :len(paths[i][j])] = paths[i][j]
        # Match the product's float coefficient storage; validate this exact
        # realization, rather than treating a double design as the exported FIR.
        result["fir"] = fir.astype(np.float32).astype(np.float64)
    else:
        # Export actual parallel SOS numerators, not an ideal FIR fit. The main
        # identity branch remains separate from the low-pass correction branch.
        den = model["basis"]["denominators"]
        numer = model["basis"]["basis_numerators"]
        parallel = np.zeros((N, K, len(den), 6))
        for i in range(N):
            for j in range(K):
                for k, a in enumerate(den):
                    b = c[i, j, 1+2*k]*numer[2*k]+c[i, j, 2+2*k]*numer[2*k+1]
                    parallel[i, j, k] = np.r_[b, a]
        result["parallel_sos"] = parallel
        result["parallel_feedthrough"] = c[:, :, 0].copy()
    return result


def matrix_response(model, bins, nfft):
    if model["backend"] == "fir":
        N, K, _ = model["fir"].shape
        result = np.empty((len(bins), N, K), complex)
        for i in range(N):
            result[:, i] = np.fft.rfft(model["fir"][i], n=nfft, axis=1)[:, bins].T
        return result
    f = np.fft.rfftfreq(nfft, 1/model["sample_rate"])[bins]
    Q = dsp.direct_response(model["direct"], f, bins, nfft, model["sample_rate"])
    z = np.exp(-2j*np.pi*f/model["sample_rate"])
    sections = model["parallel_sos"]
    G = np.broadcast_to(model["parallel_feedthrough"], (len(f),)+model["parallel_feedthrough"].shape).astype(complex).copy()
    for k in range(sections.shape[2]):
        sec = sections[:, :, k]
        a = np.asarray(model['basis']['denominators'][k])
        if not np.array_equal(sec[:, :, 3:], np.broadcast_to(a, sec[:, :, 3:].shape)):
            raise ValueError('IIR sections must share their declared denominator.')
        numerator = sec[None, :, :, 0]+sec[None, :, :, 1]*z[:, None, None]+sec[None, :, :, 2]*z[:, None, None]**2
        inverse_denominator = 1/(a[0]+a[1]*z+a[2]*z*z)
        G += numerator*inverse_denominator[:, None, None]
    G *= dsp.sos_response(model["basis"]["lowpass_sos"], f, model["sample_rate"])[:, None, None]
    G *= np.exp(-2j*np.pi*f[:, None, None]*model["path_delays"][None]/model["sample_rate"])
    for j, primary in enumerate(model["primary"]):
        G[:, primary, j] += np.exp(-2j*np.pi*f*model["reference_delay_samples"]/model["sample_rate"])
    return G*Q[:, :, None]


def evaluate(dataset, model, stats):
    s = Settings.parse(model["settings"]); sr = dataset.sample_rate
    nfft = evaluation_fft(dataset, model)
    allf, _, bins = grids(nfft, sr); f = allf[bins]
    H = np.fft.rfft(dataset.impulses, n=nfft, axis=2)[:, :, bins].transpose(0, 2, 1)
    G = matrix_response(model, bins, nfft)
    Q = dsp.direct_response(model["direct"], f, bins, nfft, sr)
    T = target_response(dataset, H, f, Q, model["target_level_db"], model["reference_delay_samples"], s)
    Y = np.einsum('pfn,fnk->pfk', H, G)
    baseline = np.stack([H[:, :, i] for i in dataset.primary], axis=2)
    # Preserve the same electronic delay in the comparison baseline.
    baseline *= np.exp(-2j*np.pi*f[None, :, None]*model["reference_delay_samples"]/sr)
    band = (f >= s.correction_low_hz) & (f <= .65*s.support_high_hz)
    errors = dsp.db(Y[:, band])-dsp.db(T[:, band])
    before = dsp.db(baseline[:, band])-dsp.db(T[:, band])
    phase = np.angle(Y[:, band]*T[:, band].conj())*180/np.pi
    seats = []
    for p, position in enumerate(dataset.positions):
        per_input = []
        for j, inp in enumerate(dataset.inputs):
            per_input.append({"input": inp["id"], "magnitude_rms_db": float(np.sqrt(np.mean(errors[p, :, j]**2))),
                              "before_rms_db": float(np.sqrt(np.mean(before[p, :, j]**2))),
                              "phase_rms_deg": float(np.sqrt(np.mean(phase[p, :, j]**2)))})
        seats.append({"position": position["id"], "split": position["split"], "inputs": per_input})
    inspect, finish = scan_drive(dataset, model, s, nfft, inspection_only=True)
    def inspect_response(g, frequencies, output):
        cap = caps_row(dataset, output, frequencies, s)[:, None] if g.shape[1] == 1 else caps_for(dataset, frequencies, s)
        inspect(g, cap, frequencies, output)
    from .diagnostics import band_etc
    etc = band_etc(dataset, model, matrix_response, evaluation_fft, inspect_response)
    late = etc.pop('lowband_late_energy')
    drive = finish()
    worst_row = drive['maximum_row_gain_linear']; worst_cell_excess = drive['maximum_cell_cap_excess']
    poles = []
    if s.backend == "iir":
        for a in model["basis"]["denominators"]: poles.extend(abs(np.roots(a)).tolist())
        for v in model["direct"]:
            if v["kind"] == "sos":
                for section in v["sos"]: poles.extend(abs(np.roots(section[3:])).tolist())
        for section in model["basis"]["lowpass_sos"]: poles.extend(abs(np.roots(section[3:])).tolist())
    worst_mag = max(v["magnitude_rms_db"] for p in seats for v in p["inputs"])
    worst_phase = max(v["phase_rms_deg"] for p in seats for v in p["inputs"])
    worst_worsening = max(v["magnitude_rms_db"]-v["before_rms_db"] for p in seats for v in p["inputs"])
    drive_ok = (worst_row <= 10**(s.max_row_gain_db/20)+1e-6 and worst_cell_excess <= 1e-6
                if s.design_domain == 'physical' else drive['maximum_helper_stopband_excess'] <= 1e-6)
    numeric_ok = np.isfinite(G).all() and drive['finite'] and all(p < 1 for p in poles)
    direct_metrics, direct_acoustic_ok = evaluate_direct(dataset, model, s, nfft)
    direct_max = -float('inf'); direct_min = float('inf')
    df = np.fft.rfftfreq(nfft, 1/sr); dbins = np.arange(len(df))
    for direct in model['direct']:
        gain = dsp.db(dsp.direct_response([direct], df, dbins, nfft, sr))
        direct_max = max(direct_max, float(np.max(gain))); direct_min = min(direct_min, float(np.min(gain)))
    direct_ok = direct_max <= s.direct_max_boost_db+.02 and direct_min >= -s.direct_max_cut_db-.02
    acoustic_ok = worst_mag <= s.max_magnitude_rms_db and worst_phase <= s.max_phase_rms_deg and worst_worsening <= s.max_position_worsening_db
    has_holdout = any(p["split"] == "holdout" for p in dataset.positions)
    qualified = s.design_domain == 'physical' and dataset.timing_qualified and len(dataset.train) >= 3 and has_holdout
    from .objectives import evaluate_objective
    objective_report = evaluate_objective(dataset, model)
    partitioned = s.backend == 'fir' and s.design_domain == 'physical' and np.any(model['fir'][:, :, 1:])
    buffer = 256 if partitioned else 0
    result = {"format": "sparc-offline-mimo-v1", "backend": s.backend, "source": dataset.sources,
              "settings": asdict(s), "positions": seats, "warnings": dataset.warnings,
              "solver": stats, "additional_reference_delay_ms": (model['reference_delay_samples']+buffer)*1000/sr,
              "reserved_delay_ms": s.reference_delay_ms+s.new_runtime_latency_ms,
              "processing_latency_samples": buffer, "evaluation_fft_size": nfft,
              "iir_decay_limit_active": s.backend == 'iir' and s.iir_pole_strategy == 'adaptive',
              "evaluation_band_hz": [s.correction_low_hz, .65*s.support_high_hz],
              "target_level_db": model["target_level_db"], "worst_position_magnitude_rms_db": worst_mag,
              "worst_position_phase_rms_deg": worst_phase, "worst_position_worsening_db": worst_worsening,
              "maximum_coherent_row_gain_db": float(dsp.db(worst_row)), "maximum_cell_cap_excess": worst_cell_excess,
              "drive_full_fft_scan": drive,
              "constraint_policy": {"domain": s.design_domain,
                                    "physical_row_path_helper_caps": s.design_domain == 'physical',
                                    "helper_stopband_start_hz": 2*s.support_high_hz,
                                    "regularization_retained": True},
              "maximum_pole_radius": max(poles, default=0), "late_energy": late, "band_etc": etc,
              "direct_per_position": direct_metrics,
              "direct_full_grid_gain_db": [direct_min, direct_max],
              "objective": objective_report,
              "gates": {"solver": stats["converged"], "realized_drive_grid": bool(drive_ok),
                        "numeric": bool(numeric_ok), "direct_gain_limits": bool(direct_ok),
                        "direct_acoustic_target": direct_acoustic_ok,
                        "acoustic_target": acoustic_ok, "measured_multipoint_qualification": qualified,
                        "realized_seat_protection": objective_report['protection_pass']},
              "physical_acceptance": "not_run", "installed": False,
              "notes": ["Frequency row sum bounds coherent sinusoids on the evaluated grid; broadband peak and actuator safety need separate checks.",
                        "Phase metric is target-relative, not a minimum-phase zero proof.",
                        "Late energy is absolute band-limited energy, not T60 or room-wide absorption.",
                        "No holdout data is used in fitting, pole selection or automatic target level."]}
    result["offline_gates_pass"] = all(result["gates"].values())
    result["status"] = "offline_validated_pending_physical_acceptance" if result["offline_gates_pass"] else "diagnostic_rejected"
    if s.backend == "fir":
        result["fir_samples_per_path"] = model["fir"].shape[2]
        result["worst_broadband_l1_bound_db"] = float(dsp.db(np.max(np.sum(abs(model["fir"]), axis=(1, 2)))))
    return result


def scan_drive(dataset, model, settings, nfft, inspection_only=False):
    """All evaluation FFT bins, streaming FIR rows / IIR frequency chunks."""
    f = np.fft.rfftfreq(nfft, 1/dataset.sample_rate)
    row_max = 0.; excess = -float('inf'); stop_excess = 0.; finite = True
    worst_cell = None; worst_row = None
    def inspect(g, cap, frequencies, output_offset=0):
        nonlocal row_max, excess, stop_excess, finite, worst_cell, worst_row
        finite &= bool(np.isfinite(g).all())
        cells = abs(g)-cap
        helper = np.arange(g.shape[1])[:, None]+output_offset != np.asarray(dataset.primary)[None, :]
        stop = (frequencies[:, None, None] >= 2*settings.support_high_hz) & helper[None, :, :]
        if np.any(stop):
            stop_excess = max(stop_excess, float(np.max((abs(g)-10**(settings.helper_stopband_db/20))[stop])))
        at = np.unravel_index(np.argmax(cells), cells.shape)
        if cells[at] > excess:
            excess = float(cells[at]); worst_cell = {"frequency_hz": float(frequencies[at[0]]),
                       "output": dataset.speakers[at[1]+output_offset]['id'], "input": dataset.inputs[at[2]]['id']}
        rows = np.sum(abs(g), axis=2); at = np.unravel_index(np.argmax(rows), rows.shape)
        if rows[at] > row_max:
            row_max = float(rows[at]); worst_row = {"frequency_hz": float(frequencies[at[0]]),
                       "output": dataset.speakers[at[1]+output_offset]['id']}
    def finish():
        return {"frequency_bins": len(f), "maximum_row_gain_linear": row_max, "maximum_cell_cap_excess": excess,
                "maximum_helper_stopband_excess": stop_excess,
                "worst_cell": worst_cell, "worst_row": worst_row, "finite": bool(finite),
                "continuous_frequency_proof": False}
    if inspection_only: return inspect, finish
    if model['backend'] == 'fir':
        for i in range(len(dataset.speakers)):
            g = np.fft.rfft(model['fir'][i], n=nfft, axis=1).T
            inspect(g[:, None], caps_row(dataset, i, f, settings)[:, None], f, i)
    else:
        for first in range(0, len(f), 2048):
            bins = np.arange(first, min(first+2048, len(f)))
            inspect(matrix_response(model, bins, nfft), caps_for(dataset, f[bins], settings), f[bins])
    return finish()


def evaluate_direct(dataset, model, settings, nfft):
    if not settings.direct_enabled: return [], True
    f = np.fft.rfftfreq(nfft, 1/dataset.sample_rate)
    bins = np.unique(np.rint(np.geomspace(settings.direct_low_hz,
                                        min(12000, settings.direct_high_hz), 360)*nfft/dataset.sample_rate).astype(int))
    Q = dsp.direct_response(model["direct"], f[bins], bins, nfft, dataset.sample_rate)
    spectra = []
    for p in range(len(dataset.positions)):
        row = []
        for i in range(len(dataset.speakers)):
            a = dataset.arrivals[p, i]; end = dataset.direct_ends[p, i]
            start = max(0, int(np.floor(a))-32); t = np.arange(start, end)-a
            window = np.where(t < 0, .5+.5*np.cos(np.pi*t/32), .5+.5*np.cos(np.pi*t/(end-a)))
            v = np.zeros(end); v[start:end] = dataset.impulses[p, i, start:end]*window
            row.append(dsp.db(dsp.response(v, bins, nfft)))
        spectra.append(row)
    spectra = np.asarray(spectra)  # position,speaker,frequency
    # Remove only the geometric position-level offset for evaluation, using a
    # fixed broadband statistic; no holdout-dependent alteration to coefficients.
    levels = np.median(spectra, axis=2)
    train_levels = np.mean(levels[dataset.train], axis=0)
    reports = []; passed = True
    for p, pos in enumerate(dataset.positions):
        values = []
        for i, speaker in enumerate(dataset.speakers):
            target = model["target_level_db"]+levels[p, i]-train_levels[i]
            before = spectra[p, i]-target
            after = before+dsp.db(Q[:, i])
            a = float(np.sqrt(np.mean(after**2))); b = float(np.sqrt(np.mean(before**2)))
            passed &= a <= settings.max_direct_rms_db and a-b <= settings.max_position_worsening_db
            values.append({"speaker": speaker["id"], "before_rms_db": b, "after_rms_db": a})
        reports.append({"position": pos["id"], "split": pos["split"], "speakers": values})
    return reports, bool(passed)


def late_energy(dataset, model, settings):
    """Per-position, per-input late absolute LF energy. Do not label this ΔT60."""
    sr = dataset.sample_rate; nfft = evaluation_fft(dataset, model); f = np.fft.rfftfreq(nfft, 1/sr)
    # Same causal LF analysis filter in before and after; its delay is part of
    # the diagnostic time gate and never part of the playback latency contract.
    analysis = dsp.sos_response([dsp.butterworth(settings.support_high_hz, sr)]*2, f, sr)
    allbins = np.arange(len(f)); report = []
    for p, position in enumerate(dataset.positions):
        H = np.fft.rfft(dataset.impulses[p], n=nfft, axis=1).T
        Y = np.zeros((len(f), len(dataset.inputs)), complex)
        if model["backend"] == "fir":
            # Stream output rows; avoid a dense frequency x 24 x 24 allocation.
            for i in range(len(dataset.speakers)):
                g = np.fft.rfft(model["fir"][i], n=nfft, axis=1).T
                Y += H[:, i, None]*g
        else:
            for first in range(0, len(f), 2048):
                b = allbins[first:first+2048]
                g = matrix_response(model, b, nfft)
                Y[b] = np.einsum('fn,fnk->fk', H[b], g)
        for j, primary in enumerate(dataset.primary):
            before = H[:, primary]*np.exp(-2j*np.pi*f*model["reference_delay_samples"]/sr)
            pre = np.fft.irfft(before*analysis, n=nfft)
            post = np.fft.irfft(Y[:, j]*analysis, n=nfft)
            at = int(dataset.arrivals[p, primary])+model["reference_delay_samples"]+round(settings.late_start_ms*sr/1000)
            eb = float(np.dot(pre[at:], pre[at:])); ea = float(np.dot(post[at:], post[at:]))
            report.append({"position": position["id"], "split": position["split"], "input": dataset.inputs[j]["id"],
                           "start_after_arrival_ms": settings.late_start_ms,
                           "absolute_energy_change_db": float(10*np.log10(max(ea, 1e-30)/max(eb, 1e-30)))})
    return report


def evaluation_fft(dataset, model):
    support = model["fir"].shape[2] if model["backend"] == "fir" else max(
        model["sample_rate"], int(np.max(model["path_delays"]))+model["sample_rate"])
    if model['backend'] == 'iir' and model['settings'].get('iir_pole_strategy', 'logarithmic') == 'adaptive':
        support = max(support, round(model['settings']['iir_max_decay_ms']*48*3))
    needed = int(np.max(dataset.lengths))+support-1
    nfft = max(model["nfft"], 1 << (needed-1).bit_length())
    if nfft > 1048576: raise ValueError("Evaluation convolution exceeds its linear FFT budget.")
    return nfft


def _jsonable(value):
    if isinstance(value, np.ndarray): return {"array": value.tolist()}
    if isinstance(value, dict): return {k: _jsonable(v) for k, v in value.items()}
    if isinstance(value, list): return [_jsonable(v) for v in value]
    return value


def _restore(value):
    if isinstance(value, dict):
        if set(value) == {"array"}: return np.asarray(value["array"], dtype=np.float64)
        return {k: _restore(v) for k, v in value.items()}
    if isinstance(value, list): return [_restore(v) for v in value]
    return value


def export_model(model, destination: Path):
    # Never overwrite an earlier result. The package is inert and has no device config.
    destination.mkdir(parents=True, exist_ok=False)
    metadata = {k: v for k, v in model.items() if k != "fir"}
    if model["backend"] == "fir":
        np.save(destination/"fir_matrix.npy", model["fir"], allow_pickle=False)
    text = json.dumps(_jsonable(metadata), ensure_ascii=False, allow_nan=False, separators=(",", ":"))
    (destination/"model.json").write_text(text, encoding="utf-8")
    hashes = {p.name: hashlib.sha256(p.read_bytes()).hexdigest() for p in destination.iterdir() if p.is_file()}
    (destination/"sha256.json").write_text(json.dumps(hashes, indent=2), encoding="utf-8")


def reload_model(destination: Path):
    hashes = json.loads((destination/"sha256.json").read_text())
    for name, sha in hashes.items():
        if Path(name).name != name or hashlib.sha256((destination/name).read_bytes()).hexdigest() != sha:
            raise ValueError("Exported artifact hash mismatch.")
    model = _restore(json.loads((destination/"model.json").read_text(encoding="utf-8")))
    model["path_delays"] = model["path_delays"].astype(int)
    if model["backend"] == "fir": model["fir"] = np.load(destination/"fir_matrix.npy", allow_pickle=False)
    return model
