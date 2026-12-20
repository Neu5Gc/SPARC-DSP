# SPDX-License-Identifier: AGPL-3.0-only
"""Bounded joint RBJ-PEQ refinement with analytic realized-response Jacobian."""
import numpy as np
from . import dsp


def response_jacobian(parameters, frequencies, sr):
    z = np.exp(-2j*np.pi*frequencies/sr); z2 = z*z; factor = 20/np.log(10)
    response = np.zeros(len(frequencies)); derivatives = []
    for logf, logq, gain in np.asarray(parameters).reshape(-1, 3):
        w = 2*np.pi*np.exp(logf)/sr; q = np.exp(logq); a = 10**(gain/40)
        alpha = np.sin(w)/(2*q); b = 1-2*np.cos(w)*z+z2
        numerator = b+alpha*a*(1-z2); denominator = b+alpha/a*(1-z2)
        response += dsp.db(numerator/denominator)
        for db, da, dA in ((2*w*np.sin(w)*z, w*np.cos(w)/(2*q), 0),
                           (0, -alpha, 0), (0, 0, np.log(10)/40*a)):
            dn = db+(a*da+alpha*dA)*(1-z2)
            dd = db+(da/a-alpha*dA/a**2)*(1-z2)
            derivatives.append(factor*np.real(dn/numerator-dd/denominator))
    return response, np.array(derivatives).T


def sections(parameters, sr):
    return np.array([dsp.peaking(np.exp(f), np.exp(q), g, sr) for f, q, g in parameters]).reshape(-1, 6)


def refine(parameters, frequencies, desired, sr, low, high, max_boost, max_cut, full_frequencies, seat_errors=None):
    x = np.array(parameters, float).reshape(-1, 3)
    if not len(x): return sections(x, sr), {"steps": 0}
    initial = x.copy(); damping = .01; accepted = 0
    def feasible(v):
        checkf = np.unique(np.r_[frequencies, np.exp(v[:, 0])])
        gains = dsp.db(dsp.sos_response(sections(v, sr), checkf, sr))
        return np.max(gains) <= max_boost-.01 and np.min(gains) >= -max_cut+.01
    response, J = response_jacobian(x, frequencies, sr)
    band = (frequencies >= low) & (frequencies <= min(high, 12000))
    seat_limit = float(np.max(np.mean((seat_errors[:, band]+response[None, band])**2, axis=1))) if seat_errors is not None else float('inf')
    initial_cost = float(np.mean((response-desired)**2)); best = initial_cost
    for _ in range(35):
        residual = response-desired
        normal = J.T@J/len(frequencies)
        delta = np.linalg.solve(normal+damping*np.diag(np.maximum(np.diag(normal), .01)), -J.T@residual/len(frequencies)).reshape(-1, 3)
        delta = np.clip(delta, [-.25, -.4, -2], [.25, .4, 2])
        improvement = False
        for scale in (1, .5, .25, .125, .0625):
            trial = x+delta*scale
            trial = np.clip(trial, [np.log(low/2), np.log(.3), -12], [np.log(high), np.log(8), 12])
            spec, jac = response_jacobian(trial, frequencies, sr)
            cost = float(np.mean((spec-desired)**2))
            seat_ok = seat_errors is None or float(np.max(np.mean((seat_errors[:, band]+spec[None, band])**2, axis=1))) <= seat_limit+1e-8
            if cost < best-1e-9 and seat_ok and feasible(trial):
                x = trial; response = spec; J = jac; best = cost; accepted += 1
                damping = max(damping/2, 1e-6); improvement = True; break
        if not improvement: damping *= 8
        if damping > 1e6 or np.max(abs(delta)) < 1e-5: break
    # Full-rate aggregate check, with seed fallback rather than gain trimming.
    gains = dsp.db(dsp.sos_response(sections(x, sr), full_frequencies, sr))
    fallback = bool(np.max(gains) > max_boost or np.min(gains) < -max_cut)
    if fallback: x = initial
    return sections(x, sr), {"steps": accepted, "initial_gain_fit_mse_db2": initial_cost,
                            "final_gain_fit_mse_db2": initial_cost if fallback else best,
                            "full_grid_seed_fallback": fallback,
                            "worst_train_seed_mse_db2": seat_limit if np.isfinite(seat_limit) else None}
