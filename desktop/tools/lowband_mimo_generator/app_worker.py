# SPDX-License-Identifier: AGPL-3.0-only
"""App-local worker. No device API; requests/results live in app-owned jobs."""
from __future__ import annotations

import argparse
from dataclasses import asdict, fields
from typing import get_type_hints
import hashlib
import json
import os
from pathlib import Path
import sys
import time
import traceback

os.environ['OPENBLAS_NUM_THREADS'] = '2'
if os.name == 'nt':
    import ctypes
    ctypes.windll.kernel32.GetCurrentProcess.restype = ctypes.c_void_p
    ctypes.windll.kernel32.SetPriorityClass.argtypes = [ctypes.c_void_p, ctypes.c_uint]
    ctypes.windll.kernel32.SetPriorityClass(ctypes.windll.kernel32.GetCurrentProcess(), 0x4000)

# The app starts this file directly with -I -B, from an unrelated working directory.
if not __package__:
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
    __package__ = 'lowband_mimo_generator'


def schema():
    from .generator import Settings
    # Presentation only. Settings.parse remains the single validation authority.
    groups = [
        ('Matrix and target', [
            ('backend', 'Filter type', ['fir', 'iir']),
            ('design_domain', 'Design destination (managed by page)', ['physical', 'source']),
            ('support_high_hz', 'MIMO upper transition (Hz)', 50, 300),
            ('correction_low_hz', 'Correction lower edge (Hz)', 10, 100),
            ('target_rolloff_hz', 'Target bass roll-off (Hz)', 1, 40),
            ('regularization', 'Regularization', .000001, 100)]),
        ('Timing', [
            ('reference_delay_ms', 'Baked reference delay (ms)', 0, 15),
            ('new_runtime_latency_ms', 'New processing buffer budget (ms)', 0, 15),
            ('max_additional_delay_ms', 'Total added delay limit (ms)', 0, 15),
            ('helper_extra_ms', 'Helper path additional delay (ms)', 0, 30)]),
        ('Drive limits', [
            ('max_row_gain_db', 'Coherent row sum limit (dB)', 0, 18),
            ('max_path_gain_db', 'Individual path limit (dB)', 0, 18),
            ('max_helper_gain_db', 'Helper path limit (dB)', -36, 6),
            ('helper_stopband_db', 'Helper stop-band limit (dB)', -80, -12)]),
        ('FIR / IIR realization', [
            ('fir_basis_count', 'FIR basis count', 8, 96),
            ('fir_stride', 'FIR basis spacing (samples)', 1, 96),
            ('lowpass_taps', 'Correction low-pass taps', 1024, 16384),
            ('iir_sections', 'Parallel IIR sections', 4, 32),
            ('iir_pole_strategy', 'IIR pole placement', ['logarithmic', 'adaptive']),
            ('iir_max_decay_ms', 'Maximum IIR decay (ms)', 80, 1000)]),
        ('Direct sound EQ', [
            ('direct_enabled', 'Include direct-sound EQ'),
            ('direct_max_boost_db', 'Maximum EQ boost (dB)', .5, 12),
            ('direct_max_cut_db', 'Maximum EQ cut (dB)', 0, 30),
            ('direct_low_hz', 'Direct EQ lower edge (Hz)', 250, 4000),
            ('direct_high_hz', 'Direct EQ upper edge (Hz)', 4000, 20000),
            ('direct_fir_taps', 'Direct EQ FIR taps', 128, 8192),
            ('direct_iir_sections', 'Direct EQ IIR sections', 1, 32),
            ('direct_peq_refine', 'Joint direct PEQ refinement')]),
        ('Early / late objectives', [
            ('early_start_ms', 'Early window start from arrival (ms)', -50, 0),
            ('early_end_ms', 'Early window end (ms)', 1, 80),
            ('late_start_ms', 'Late window start (ms)', 20, 300),
            ('late_end_ms', 'Late window end (ms)', 100, 600),
            ('early_weight', 'Early window objective weight', 0, 20),
            ('late_weight', 'Late window objective weight', 0, 20)]),
        ('Position protection', [
            ('seat_normalize', 'Normalize objective across measured positions'),
            ('seat_protection', 'Protect worst training position'),
            ('seat_max_regression_db', 'Maximum position regression (dB)', 0, 3)]),
        ('Solver', [
            ('admm_rho', 'ADMM penalty', .001, 100),
            ('iterations', 'Maximum solver iterations', 1, 1000),
            ('solver_tolerance', 'Solver stopping tolerance', .000001, .02)]),
        ('Acceptance criteria', [
            ('max_magnitude_rms_db', 'Maximum magnitude RMS error (dB)', .1, 12),
            ('max_phase_rms_deg', 'Maximum phase RMS error (degrees)', 1, 90),
            ('max_position_worsening_db', 'Maximum position worsening (dB)', 0, 6),
            ('max_direct_rms_db', 'Maximum direct EQ RMS error (dB)', .1, 12)])]
    defaults = asdict(Settings())
    result = []
    for group, entries in groups:
        for entry in entries:
            key, label, *bounds = entry
            default = defaults[key]
            annotation = get_type_hints(Settings)[key]
            kind = 'bool' if annotation is bool else 'integer' if annotation is int else 'number'
            spec = dict(key=key, label=label, group=group, default=default, kind=kind)
            if len(bounds) == 1:
                spec.update(kind='enum', choices=bounds[0])
            elif bounds:
                spec.update(minimum=bounds[0], maximum=bounds[1])
            if key == 'iir_max_decay_ms':
                spec['active_when'] = dict(backend='iir', iir_pole_strategy='adaptive')
            if key in ('reference_delay_ms', 'new_runtime_latency_ms', 'max_additional_delay_ms'):
                spec['display_scale'] = 48
                spec['label'] = label.replace('(ms)', '(48 kHz samples)')
            result.append(spec)
    assert {r['key'] for r in result} == {f.name for f in fields(Settings)}
    return dict(version=1, fields=result)


def atomic_json(path, value):
    temporary = path.with_suffix('.writing')
    temporary.write_text(json.dumps(value, ensure_ascii=False, allow_nan=False), encoding='utf-8')
    # Windows readers/indexers can temporarily hold the destination. The
    # retry is bounded and stays in the private control worker, never audio/UI.
    for attempt in range(8):
        try:
            os.replace(temporary, path)
            return
        except PermissionError:
            if attempt == 7:
                raise
            time.sleep(.01*(attempt+1))


def watch_parent():
    """Exit only this owned worker if its launching app terminates or crashes."""
    if os.name != 'nt':
        return
    import ctypes
    import threading
    kernel = ctypes.windll.kernel32
    kernel.OpenProcess.argtypes = [ctypes.c_uint, ctypes.c_int, ctypes.c_uint]
    kernel.OpenProcess.restype = ctypes.c_void_p
    kernel.WaitForSingleObject.argtypes = [ctypes.c_void_p, ctypes.c_uint]
    kernel.WaitForSingleObject.restype = ctypes.c_uint
    parent = kernel.OpenProcess(0x100000, False, os.getppid())  # SYNCHRONIZE only
    if not parent:
        os._exit(2)
    def wait():
        while kernel.WaitForSingleObject(parent, 500) == 258:  # WAIT_TIMEOUT
            pass
        os._exit(2)
    threading.Thread(target=wait, name='SPARC MIMO owner', daemon=True).start()


def run(request_path):
    from .generator import Settings
    import numpy as np
    from .measurement import load_dataset
    from .generator import solve, export_model, reload_model, evaluate, matrix_response, target_response
    from .native_artifact import export_native, GATES
    root = request_path.resolve().parent
    status = root / 'status.json'
    def progress(value):
        atomic_json(status, dict(state='running', progress=value))
    try:
        if request_path.stat().st_size > 2*1024**2:
            raise ValueError('App request exceeds 2 MiB.')
        request = json.loads(request_path.read_text(encoding='utf-8-sig'))
        if request.get('domain') not in ('source', 'physical'):
            raise ValueError('Unknown app MIMO destination.')
        config = request['measurement']
        # Destination belongs to the app page, never an editable drive-limit bypass.
        config.setdefault('settings', {})['design_domain'] = request['domain']
        settings = Settings.parse(config.get('settings', {}))
        dataset = load_dataset(config, root, diagnostic=True)
        if request['domain'] == 'source':
            originals = {(m['position'], m['speaker']): m for m in config['measurements']}
            for source in dataset.sources:
                original = originals[(source['position'], source['speaker'])]
                for key in ('sha256', 'channel', 'path'):
                    if 'original_' + key not in original:
                        raise ValueError('Missing original ORIR provenance.')
                    source['snapshot_' + key] = source[key]
                    source[key] = original['original_' + key]
                source['crop_start_sample'] = 0
                source['common_padding_samples'] = original['common_padding_samples']
                # Raw acquisition identity and the effective edited plant are separate.
                # Missing legacy identity remains non-admissible to current playback.
                if 'effective_source_preparation_sha256' in original:
                    source['effective_source_preparation_sha256'] = original['effective_source_preparation_sha256']
                for key in ('source_virtual_reference', 'source_virtual_reference_sha256',
                            'source_virtual_reference_binding_json', 'source_virtual_reference_binding_sha256',
                            'original_brir_sha256', 'original_brir_left', 'original_brir_right'):
                    if key in original:
                        source[key] = original[key]
        if request['domain'] == 'physical':
            captures = {(m['position'], m['speaker']): m for m in config['measurements']}
            for source in dataset.sources:
                source['app_capture'] = captures[(source['position'], source['speaker'])].get('app_capture', {})
        hashes = {p.name: hashlib.sha256(p.read_bytes()).hexdigest() for p in Path(__file__).parent.glob('*.py')}
        progress(dict(phase='Solving complete matrix'))
        model, stats = solve(dataset, settings, progress=progress)
        if any(hashlib.sha256((Path(__file__).parent / name).read_bytes()).hexdigest() != digest for name, digest in hashes.items()):
            raise ValueError('Generator changed during calculation; generate again.')
        output = root / 'result'
        export_model(model, output)
        model = reload_model(output)
        progress(dict(phase='Validating final exported coefficients'))
        report = evaluate(dataset, model, stats)
        report['tool_source_sha256'] = hashes
        (output / 'diagnostics.json').write_text(json.dumps(report, allow_nan=False), encoding='utf-8')
        artifact = output / 'candidate.sparcmimo'
        digest = export_native(output, artifact, spatial_source=request['domain'] == 'source')
        required = [name for name in GATES if request['domain'] != 'source' or name != 'measured_multipoint_qualification']
        eligible = bool(model['timing_qualified'] and all(report['gates'][name] for name in required))
        # Display curves are decimated; acceptance above uses complete existing grids.
        nfft = model['nfft']
        bins = np.unique(np.clip(np.rint(np.geomspace(12, 22000, min(256, max(32, 40000//(len(dataset.positions)*len(dataset.inputs)))))*nfft/48000).astype(int), 0, nfft//2))
        bins *= report['evaluation_fft_size']//nfft
        nfft = report['evaluation_fft_size']
        f = bins*48000/nfft
        h = np.fft.rfft(dataset.impulses, nfft, axis=2)[:, :, bins].transpose(0, 2, 1)
        g = matrix_response(model, bins, nfft)
        after = np.einsum('pfi,fij->pfj', h, g)
        from .dsp import direct_response
        q = direct_response(model['direct'], f, bins, nfft, 48000)
        target = target_response(dataset, h, f, q, model['target_level_db'], model['reference_delay_samples'], settings)
        curves = []
        for p, position in enumerate(dataset.positions):
            for j, entry in enumerate(dataset.inputs):
                before = h[p, :, model['primary'][j]]
                values = [before, after[p, :, j], target[p, :, j]]
                curves.append(dict(position=position['id'], input=entry['id'], frequency=f.tolist(),
                                   magnitude=[(20*np.log10(np.maximum(abs(x), 1e-12))).tolist() for x in values],
                                   phase=[np.angle(x, deg=True).tolist() for x in values],
                                   phase_error=[np.angle(x*np.conj(target[p, :, j]), deg=True).tolist() for x in
                                                (before*np.exp(-2j*np.pi*f*model['reference_delay_samples']/48000), after[p, :, j], target[p, :, j])]))
        summary = dict(domain=request['domain'], eligible=eligible, physical_status=report['status'],
                       artifact=str(artifact), sha256=digest, gates=report['gates'], settings=asdict(settings),
                       warnings=dataset.warnings, magnitude_rms_db=report['worst_position_magnitude_rms_db'],
                       phase_rms_deg=report.get('worst_position_phase_rms_deg'),
                       maximum_row_gain_db=report['maximum_coherent_row_gain_db'],
                       added_delay_ms=report['additional_reference_delay_ms'],
                       reserved_delay_ms=report['reserved_delay_ms'],
                       processing_latency_samples=report['processing_latency_samples'],
                       iir_decay_limit_active=report['iir_decay_limit_active'],
                       curves=curves, late_energy=report.get('late_energy', []),
                       selected_solver=stats.get('selected_solver','linear constrained ADMM'),
                       source_acoustic_refinement=stats.get('source_acoustic_refinement'),
                       timing_qualified=bool(model['timing_qualified']), coefficients_reloaded=True)
        atomic_json(root / 'review.json', summary)
        atomic_json(status, dict(state='complete', eligible=eligible))
        return 0
    except Exception as error:
        (root / 'error.log').write_text(traceback.format_exc(), encoding='utf-8')
        atomic_json(status, dict(state='failed', message=str(error)[:8000]))
        return 1


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--schema', type=Path)
    parser.add_argument('--request', type=Path)
    args = parser.parse_args()
    if args.schema:
        args.schema.write_text(json.dumps(schema(), indent=2), encoding='utf-8')
        return 0
    if not args.request:
        parser.error('An app-owned request is required.')
    watch_parent()
    return run(args.request)


if __name__ == '__main__':
    raise SystemExit(main())
