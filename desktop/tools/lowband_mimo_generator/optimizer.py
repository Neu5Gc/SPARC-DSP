# SPDX-License-Identifier: AGPL-3.0-only
"""Cap-scaled, rank-revealing ADMM for a real-coefficient complex plant.

Whitening is per path: normalized drive caps vary with input/primary mapping.
The physical effort penalty is transformed, not replaced by an identity penalty.
"""
import time
import numpy as np
from .objectives import quadratic_value, ellipsoid_setup, project_ellipsoid


def project_normalized(value, cap, row_limit, mask=None):
    """Euclidean projection onto unit disks and weighted physical row L1 balls."""
    magnitude = abs(value)
    radius = np.minimum(magnitude, 1) if mask is None else np.where(mask, np.minimum(magnitude, 1), magnitude)
    active = np.sum(cap*radius, axis=2) > row_limit
    if np.any(active):
        a, w = magnitude[active], cap[active]
        lo = np.zeros(len(a)); hi = np.max(a/w, axis=1)
        for _ in range(36):
            mid = (lo+hi)/2
            r = np.clip(a-mid[:, None]*w, 0, 1)
            excess = np.sum(w*r, axis=1) > row_limit
            lo = np.where(excess, mid, lo); hi = np.where(excess, hi, mid)
        radius[active] = np.clip(a-hi[:, None]*w, 0, 1)
    return value*(radius/np.maximum(magnitude, 1e-300))


def optimize(B, Bc, Q, Qc, H, T, f, fc, train, weights, blend, fweight,
             primary, path_delays, delay, sr, cap, row_limit, settings, temporal=None, progress=None):
    start = time.monotonic()
    F, N, K = cap.shape; M = B.shape[1]
    # The remaining source constraint is signal isolation above the low-band
    # transition. It is independent of speaker load, excursion or durability.
    mask = None if settings.design_domain == 'physical' else (
        (fc[:, None, None] >= 2*settings.support_high_hz) &
        (np.arange(N)[None, :, None] != np.asarray(primary)[None, None, :]))
    base = np.zeros_like(cap, dtype=complex)
    columns = []; conditioning = []; map_cache = {}
    # No F x N x K x M tensor: retain only per-input coefficient maps.
    for j, p in enumerate(primary):
        base[:, p, j] = Qc[:, p]*np.exp(-2j*np.pi*fc*delay/sr)
        phase = np.exp(-2j*np.pi*f[:, None]*path_delays[:, j]/sr)
        uc = Qc*np.exp(-2j*np.pi*fc[:, None]*path_delays[:, j]/sr)
        maps, blocks, efforts, ranks = [], [], [], []
        for i in range(N):
            key = (i, i == p)
            if key not in map_cache:
                physical = Bc*Qc[:, i, None]
                normalized = physical/cap[:, i, j, None]
                gram = (normalized.conj().T@normalized).real/F
                eig, vec = np.linalg.eigh(gram)
                keep = eig > max(float(eig[-1])*1e-9, 1e-18)
                R = vec[:, keep]/np.sqrt(eig[keep])
                pg = (physical.conj().T@physical).real/F
                map_cache[key] = (R, R.T@pg@R, float(eig[keep][-1]/eig[keep][0]),
                                  float(np.max(abs(R.T@gram@R-np.eye(R.shape[1])))))
            R, effort, condition, error = map_cache[key]
            rank = R.shape[1]; maps.append(R); ranks.append(rank)
            blocks.append(H[train, :, i, None]*
                          ((B*(Q[:, i]*phase[:, i])[:, None])@R)[None])
            efforts.append(effort)
            conditioning.append({"output": i, "input": j, "rank": rank, "basis_count": M,
                                 "retained_condition": condition, "whitening_error": error})
        offsets = np.r_[0, np.cumsum(ranks)]
        A = np.concatenate(blocks, axis=2)
        baseline = H[train, :, p]*Q[:, p]*np.exp(-2j*np.pi*f*delay/sr)
        y = blend[None]*(T[train, :, j]-baseline)
        objective = np.zeros((int(offsets[-1]), int(offsets[-1]))); rhs = np.zeros(len(objective))
        seats = []
        w = fweight/np.sqrt(len(f))
        for seat, position in enumerate(train):
            a = A[seat]*w[:, None]; yy = y[seat]*w
            h = (a.conj().T@a).real; r = (a.conj().T@yy).real; constant = float(np.vdot(yy, yy).real)
            if temporal is not None:
                ht, rt, ct = temporal.terms(position, j, maps, path_delays[:, j])
                h += ht; r += rt; constant += ct
            normalization = max(constant, 1e-8) if settings.seat_normalize else 1.
            h /= normalization; r /= normalization; constant /= normalization
            objective += weights[seat]*h; rhs += weights[seat]*r
            seats.append((h, r, constant))
        for i, effort in enumerate(efforts):
            sl = slice(offsets[i], offsets[i+1])
            objective[sl, sl] += settings.regularization*effort
        # Nonnegative Hessian to roundoff; no unreported physical regularizer.
        eig, vec = np.linalg.eigh(objective); eig = np.maximum(eig, 0)
        columns.append({"maps": maps, "offsets": offsets, "uc": uc,
                        "eig": eig, "vec": vec, "rhs": rhs, "x": np.zeros(len(rhs)),
                        "seats": seats, "constraints": [], "active_seats": [],
                        "seat_z": np.zeros((0, len(rhs))),
                        "seat_dual": np.zeros((0, len(rhs)))})
    setup_seconds = time.monotonic()-start

    def adjoint(j, value):
        col = columns[j]
        physical = (Bc.conj().T@(col["uc"].conj()*value/cap[:, :, j])).real.T/F
        return np.concatenate([R.T@physical[i] for i, R in enumerate(col["maps"])])

    projected = project_normalized(base/cap, cap, row_limit, mask)
    dual = np.zeros_like(base); history = []; rho = settings.admm_rho
    c = np.zeros((N, K, M)); rho_updates = 0
    for iteration in range(settings.iterations):
        realized = base/cap
        for j, col in enumerate(columns):
            rhs = col["rhs"]+rho*adjoint(j, projected[:, :, j]-dual[:, :, j]-base[:, :, j]/cap[:, :, j])
            rhs += rho*np.sum(col['seat_z']-col['seat_dual'], axis=0)
            x = col["vec"]@((col["vec"].T@rhs)/(col["eig"]+rho*(1+len(col['constraints'])))); col["x"] = x
            for i, R in enumerate(col["maps"]):
                c[i, j] = R@x[col["offsets"][i]:col["offsets"][i+1]]
            realized[:, :, j] += (Bc@c[:, j].T)*col["uc"]/cap[:, :, j]
        old = projected
        relaxed = 1.7*realized-.7*old
        projected = project_normalized(relaxed+dual, cap, row_limit, mask)
        dual += relaxed-projected
        check = iteration == 0 or (iteration+1) % 5 == 0 or iteration == settings.iterations-1
        primal = float(np.max(abs(realized-projected))) if check else 0.
        dual_error = 0.; stationarity = 0.; seat_excess = 0.
        for j, col in enumerate(columns):
            seat_delta = np.zeros(len(col['rhs']))
            for seat, constraint in enumerate(col['constraints']):
                old_seat = col['seat_z'][seat].copy()
                relaxed_seat = 1.7*col['x']-.7*old_seat
                new_seat = project_ellipsoid(relaxed_seat+col['seat_dual'][seat], constraint)
                col['seat_z'][seat] = new_seat
                col['seat_dual'][seat] += relaxed_seat-new_seat
                if check: primal = max(primal, float(np.max(abs(col['x']-new_seat))))
                seat_delta += new_seat-old_seat
                if not check: continue
                h, rr, constant = col['seats'][col['active_seats'][seat]]
                value = quadratic_value(h, rr, constant, col['x'])
                seat_excess = max(seat_excess, (value-constraint['limit'])/max(constant, 1e-8))
            if not check: continue
            dual_error = max(dual_error, float(np.max(abs(rho*(adjoint(j, projected[:, :, j]-old[:, :, j])+seat_delta)))))
            hx = col["vec"]@(col["eig"]*(col["vec"].T@col["x"]))
            du = rho*(adjoint(j, dual[:, :, j])+np.sum(col['seat_dual'], axis=0))
            scale = max(np.linalg.norm(hx), np.linalg.norm(col["rhs"]), np.linalg.norm(du), 1e-20)
            stationarity = max(stationarity, float(np.linalg.norm(hx-col["rhs"]+du)/scale))
        if not check: continue
        physical = realized*cap
        violations = abs(physical)-cap/.97
        cap_ok = bool(np.max(violations if mask is None else violations[mask], initial=0.) <= 1e-8)
        row_ok = bool(np.max(np.sum(abs(physical), axis=2)) <= row_limit/.97+1e-8)
        seat_ok = seat_excess <= settings.solver_tolerance
        converged = (max(primal, dual_error, stationarity) <= settings.solver_tolerance and cap_ok and row_ok and seat_ok)
        # Constraint generation: no inactive seat eigensystems/consensus copies.
        # Every training seat must pass before convergence can be declared.
        if converged and settings.seat_protection:
            added = False
            for col in columns:
                for seat, (h, rr, constant) in enumerate(col['seats']):
                    limit = constant*10**(settings.seat_max_regression_db/10)
                    excess = (quadratic_value(h, rr, constant, col['x'])-limit)/max(constant, 1e-8)
                    seat_excess = max(seat_excess, excess)
                    if excess > settings.solver_tolerance and seat not in col['active_seats']:
                        constraint = ellipsoid_setup(h, rr, constant, limit)
                        z = project_ellipsoid(col['x'], constraint)
                        col['constraints'].append(constraint); col['active_seats'].append(seat)
                        col['seat_z'] = np.vstack([col['seat_z'], z])
                        col['seat_dual'] = np.vstack([col['seat_dual'], np.zeros_like(z)])
                        added = True
            seat_ok = seat_excess <= settings.solver_tolerance
            converged = converged and seat_ok and not added
        if iteration == 0 or (iteration+1) % 10 == 0 or converged or iteration == settings.iterations-1:
            history.append({"iteration": iteration+1, "primal_max": primal, "dual_adjoint_max": dual_error,
                            "stationarity_relative": stationarity, "seat_relative_excess": seat_excess, "rho": rho})
        if progress is not None and (iteration == 0 or (iteration+1) % 100 == 0 or converged or iteration == settings.iterations-1):
            progress({**history[-1], 'elapsed_seconds': time.monotonic()-start})
        if converged: break
        if (iteration+1) % 25 == 0:
            newrho = rho
            if primal > 5*dual_error: newrho = min(rho*2, 1000)
            elif dual_error > 5*primal: newrho = max(rho/2, .001)
            if newrho != rho:
                ratio = rho/newrho
                dual *= ratio
                for col in columns: col['seat_dual'] *= ratio
                rho = newrho; rho_updates += 1
    if settings.seat_protection:
        seat_excess = max(0., max((quadratic_value(h, r, v, col['x'])-v*10**(settings.seat_max_regression_db/10))/max(v, 1e-8)
                                 for col in columns for h, r, v in col['seats']))
        seat_ok = seat_excess <= settings.solver_tolerance
        converged = converged and seat_ok
    return c, {"iterations": iteration+1, "primal_max": primal, "dual_max": dual_error,
               "stationarity_relative": stationarity, "converged": bool(converged),
               "design_grid_path_feasible": cap_ok, "design_grid_row_feasible": row_ok,
               "history": history, "conditioning": conditioning, "rho_updates": rho_updates,
               "final_rho": rho, "setup_seconds": setup_seconds,
               "seat_relative_excess": seat_excess, "seat_protection_feasible": seat_ok,
               "whitening_cache_entries": len(map_cache),
               "convergence_check_interval": 5,
               "active_seat_constraints_per_input": [len(v['constraints']) for v in columns],
               "modeled_seat_losses": [{"position_index": int(train[p]), "input_index": j,
                                         "loss_ratio": quadratic_value(h, r, v, col['x'])/max(v, 1e-8)}
                                        for j, col in enumerate(columns) for p, (h, r, v) in enumerate(col['seats'])],
               "optimization_seconds": time.monotonic()-start,
               "effective_variables_per_input": [len(v["rhs"]) for v in columns],
               "factor_storage_bytes": sum(v["vec"].nbytes+sum(c['vec'].nbytes for c in v['constraints']) for v in columns)}
