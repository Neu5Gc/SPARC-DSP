# SPDX-License-Identifier: AGPL-3.0-only
"""Export an exact research package to the bounded native .sparcmimo v1 container.

No fitting, resampling, trim, makeup or qualification promotion occurs here.
"""
import argparse
import hashlib
import json
from pathlib import Path
import struct
import numpy as np
from .generator import reload_model

GATES = ('solver', 'realized_drive_grid', 'numeric', 'direct_gain_limits',
         'direct_acoustic_target', 'acoustic_target', 'measured_multipoint_qualification',
         'realized_seat_protection')


def write_native(metadata, payload, destination):
    destination = Path(destination)
    if destination.exists(): raise ValueError('Native artifact destination already exists.')
    raw = json.dumps(metadata, ensure_ascii=False, allow_nan=False, sort_keys=True, separators=(',', ':')).encode('utf-8')
    if len(raw) > 1024**2 or len(payload) > 128*1024**2: raise ValueError('Native artifact exceeds byte budgets.')
    prefix = struct.pack('<8sIIQ', b'SPMIMO01', 1, len(raw), len(payload))
    digest = hashlib.sha256(prefix+raw+payload).digest()
    with destination.open('xb') as output: output.write(prefix+digest+raw+payload)
    return hashlib.sha256(destination.read_bytes()).hexdigest()


def export_native(package, destination, *, origin_kind='measurement', spatial_source=False):
    package = Path(package)
    for name, maximum in (('model.json', 16*1024**2), ('diagnostics.json', 64*1024**2), ('fir_matrix.npy', 256*1024**2)):
        path = package/name
        if path.exists() and path.stat().st_size > maximum: raise ValueError('Research package exceeds export read budget.')
    model = reload_model(package)
    report = json.loads((package/'diagnostics.json').read_text(encoding='utf-8'))
    if model['sample_rate'] != 48000 or model['backend'] != report['backend']: raise ValueError('Source rate/backend mismatch.')
    inputs = [v['id'] for v in model['inputs']]; outputs = [v['id'] for v in model['speakers']]
    n, k = len(outputs), len(inputs)
    if not 1 <= k <= n <= 24 or len(set(inputs)) != k or len(set(outputs)) != n: raise ValueError('Invalid native channel identity/dimensions.')
    gates = {key: report.get('gates', {}).get(key) for key in GATES}
    if any(not isinstance(v, bool) for v in gates.values()): raise ValueError('Source gate evidence is incomplete.')
    timing = bool(model['timing_qualified'])
    status = report['status']
    qualified = timing and all(gates.values()) and status == 'offline_validated_pending_physical_acceptance'
    s = model['settings']
    source_policy = s.get('design_domain', 'physical') == 'source'
    if source_policy and not spatial_source:
        raise ValueError('Source-domain coefficients cannot be exported as a physical speaker correction.')
    qualified = qualified and not source_policy
    reference = int(model['reference_delay_samples']); new_buffer = s['new_runtime_latency_ms']*48
    maximum = s['max_additional_delay_ms']*48
    if new_buffer != round(new_buffer) or maximum != round(maximum): raise ValueError('Native timing must use whole 48 kHz samples.')
    path_delays = np.asarray(model['path_delays'])
    if path_delays.shape != (n, k) or not np.array_equal(path_delays, path_delays.astype(np.int64)): raise ValueError('Invalid path delays.')
    meta = {'format': 'sparc.mimo.native.v1', 'backend': model['backend'], 'sample_rate': 48000,
            'payload_endian': 'little', 'input_ids': inputs, 'output_ids': outputs,
            'input_role': 'pre_output_correction_programme', 'output_role': 'measured_speaker_actuator',
            'primary_outputs': [int(v) for v in model['primary']], 'reference_delay_samples': reference,
            'path_delays_samples': path_delays.astype(int).reshape(-1).tolist(),
            'declared_new_buffer_samples': int(new_buffer), 'maximum_additional_samples': int(maximum),
            'reference_baked_in': True, 'contains_direct_eq': True, 'contains_lowband_mimo': True,
            'makeup_gain_db': 0.0, 'offline_qualified': qualified, 'timing_qualified': timing,
            'status': status, 'origin_kind': origin_kind, 'gates': gates,
            'physical_acceptance': report.get('physical_acceptance', 'not_run'),
            'source_package_sha256': hashlib.sha256((package/'sha256.json').read_bytes()).hexdigest(),
            'source_diagnostics_sha256': hashlib.sha256((package/'diagnostics.json').read_bytes()).hexdigest(),
            'source_generator_hashes': report.get('tool_source_sha256', {}),
            'source_measurements': model.get('source_measurements', []),
            'generator_settings': model['settings']}
    if spatial_source:
        source_gates = [v for key,v in gates.items() if key != 'measured_multipoint_qualification']
        meta['spatial_source'] = {'scope': 'source_orir_only', 'qualified': bool(timing and all(source_gates)),
                                  'physical_multipoint_qualified': bool(gates['measured_multipoint_qualification']),
                                  'binaural_acceptance': 'not_run'}
    if model['backend'] == 'fir':
        fir = np.asarray(model['fir'])
        if fir.ndim != 3 or fir.shape[:2] != (n, k) or not 1 <= fir.shape[2] <= 524288: raise ValueError('Invalid native FIR dimensions.')
        quantized = np.asarray(fir, dtype='<f4')
        if not np.isfinite(quantized).all() or not np.array_equal(fir, quantized.astype(np.float64)): raise ValueError('FIR is not the exact float32 export realization.')
        payload = quantized.tobytes(order='C'); meta['fir_length'] = fir.shape[2]; meta['payload_layout'] = 'output-input-tap-f32le'
    else:
        if reference or new_buffer or np.any(path_delays): raise ValueError('Native IIR requires zero explicit delays/buffering.')
        parallel = np.asarray(model['parallel_sos'], dtype='<f8'); feed = np.asarray(model['parallel_feedthrough'], dtype='<f8')
        lp = np.asarray(model['basis']['lowpass_sos'], dtype='<f8').reshape(-1, 6)
        if parallel.ndim != 4 or parallel.shape[:2] != (n, k) or parallel.shape[3] != 6 or feed.shape != (n, k): raise ValueError('Invalid IIR dimensions.')
        direct = []
        for v in model['direct']:
            if v['kind'] == 'sos': direct.append(np.asarray(v['sos'], dtype='<f8').reshape(-1, 6))
            elif v['kind'] == 'fir' and np.array_equal(v['taps'], [1.]): direct.append(np.empty((0, 6), dtype='<f8'))
            else: raise ValueError('Native IIR supports SOS direct EQ or unity, not a second FIR.')
        arrays = [feed, parallel, lp, *direct]
        if any(not np.isfinite(a).all() for a in arrays): raise ValueError('Nonfinite IIR export.')
        payload = b''.join(a.tobytes(order='C') for a in arrays)
        meta.update(payload_layout='feed-parallel-lp-direct-f64le', parallel_sections=parallel.shape[2],
                    lowpass_sections=len(lp), direct_section_counts=[len(v) for v in direct])
    meta['stage_id'] = 'lowband:'+hashlib.sha256(payload).hexdigest()
    return write_native(meta, payload, destination)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('package', type=Path); parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--spatial-source', action='store_true', help='Add source-only qualification; all acoustic/drive/solver gates remain mandatory. Physical multipoint status is unchanged.')
    parser.add_argument('--synthetic-fixture', action='store_true', help='Truthful fixture provenance; never changes qualification gates.')
    args = parser.parse_args()
    try:
        digest = export_native(args.package, args.output, origin_kind='synthetic_fixture' if args.synthetic_fixture else 'measurement', spatial_source=args.spatial_source)
        print(json.dumps({'output': str(args.output.resolve()), 'sha256': digest})); return 0
    except (ValueError, OSError, KeyError, TypeError) as error:
        print(f'Cannot export native MIMO: {error}'); return 1

if __name__ == '__main__': raise SystemExit(main())
