# SPDX-License-Identifier: AGPL-3.0-only
"""Numerical / data-contract regressions. No devices and no personal test fixtures."""
import copy
import hashlib
import json
from pathlib import Path
import struct
import tempfile
import unittest

import numpy as np

from .measurement import load_dataset, read_wav_bytes
from .generator import Settings, solve, matrix_response, export_model, reload_model, evaluate
from .dsp import project_matrix


def wav(path, values, sr=48000):
    v = np.asarray(values, dtype='<f8')
    if v.ndim == 1: v = v[:, None]
    channels = v.shape[1]; data = v.tobytes()
    fmt = struct.pack('<HHIIHH', 3, channels, sr, sr*channels*8, channels*8, 64)
    path.write_bytes(b'RIFF'+struct.pack('<I', 36+len(data))+b'WAVEfmt '+struct.pack('<I', 16)+fmt+b'data'+struct.pack('<I', len(data))+data)


def fixture(folder, *, positions=4, speakers=2, inputs=None):
    names = ["L", "R"][:speakers]+[f"S{i}" for i in range(2, speakers)]
    inputs = speakers if inputs is None else inputs
    config = {"schema_version": 1, "sample_rate": 48000, "timing_reference": "shared_clock",
              "positions": [{"id": f"p{p}", "split": "train" if p < positions-1 else "holdout"} for p in range(positions)],
              "speakers": [{"id": name, "low_hz": 15, "high_hz": 22000} for name in names],
              "inputs": [{"id": name, "primary_speaker": name} for name in names[-inputs:]], "measurements": []}
    for p in range(positions):
        ir = np.zeros((12288, speakers))
        for i, name in enumerate(names):
            at = 96+p*8+i*24
            ir[at, i] = 1+.05*i+.02*p
            t = np.arange(len(ir)-at-16)
            ir[at+16:, i] += (.003 if i == 0 else -.0025)*(1+.07*p)*np.exp(-t/(48000*.07))*np.sin(2*np.pi*65*t/48000)
            config['measurements'].append({"position": f"p{p}", "speaker": name, "path": f"p{p}.wav", "channel": i,
                                            "arrival_sample": at, "direct_end_sample": at+96, "arrival_kind": "verified_direct"})
        wav(folder/f'p{p}.wav', ir)
    return config


def settings(backend):
    return Settings.parse({"backend": backend, "fir_basis_count": 16, "fir_stride": 96,
                           "iir_sections": 6, "iterations": 800, "solver_tolerance": .002,
                           "regularization": .02, "direct_enabled": True,
                           "direct_iir_sections": 6, "direct_fir_taps": 1024,
                           "reference_delay_ms": 10 if backend == 'fir' else 0, "helper_extra_ms": 1 if backend == 'fir' else 0, "new_runtime_latency_ms": 5 if backend == 'fir' else 0})


class Contracts(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(); self.base = Path(self.tmp.name)
        self.config = fixture(self.base)

    def tearDown(self): self.tmp.cleanup()

    def test_missing_duplicate_invalid_timing(self):
        c = copy.deepcopy(self.config); c['measurements'].pop()
        with self.assertRaisesRegex(ValueError, 'Incomplete'): load_dataset(c, self.base)
        c = copy.deepcopy(self.config); c['measurements'].append(c['measurements'][0])
        with self.assertRaisesRegex(ValueError, 'Duplicate measurement'): load_dataset(c, self.base)
        c = copy.deepcopy(self.config); c['timing_reference'] = 'unknown'
        with self.assertRaisesRegex(ValueError, 'Unqualified'): load_dataset(c, self.base)
        self.assertFalse(load_dataset(c, self.base, diagnostic=True).timing_qualified)
        c = copy.deepcopy(self.config); c['measurements'][0]['crop_start_sample'] = 1
        with self.assertRaisesRegex(ValueError, 'Independent speaker crops'): load_dataset(c, self.base)

    def test_virtual_reference_is_source_only(self):
        c=copy.deepcopy(self.config)
        c['timing_reference']='paired_virtual_alignment'
        c['settings']={'design_domain':'source'}
        data=load_dataset(c,self.base)
        self.assertTrue(data.timing_qualified)
        self.assertTrue(any('physical propagation' in v for v in data.warnings))
        self.assertTrue(all(v['reference_kind']=='paired_virtual_alignment' for v in data.sources))
        c['settings']['design_domain']='physical'
        with self.assertRaisesRegex(ValueError,'source-only'):load_dataset(c,self.base,diagnostic=True)

    def test_digital_head_centre_reference_binds_actual_snapshot(self):
        c=copy.deepcopy(self.config);c['positions']=c['positions'][:1]
        c['measurements']=[m for m in c['measurements'] if m['position']=='p0']
        c['timing_reference']='source_virtual_head_centre_v1';c['settings']={'design_domain':'source'}
        _,recorded=read_wav_bytes((self.base/'p0.wav').read_bytes());directions=[]
        for row in c['measurements']:
            samples=np.asarray(recorded[:,row['channel']],dtype='<f4');old=row['arrival_sample'];offset=110-old
            directions.append(dict(speaker=row['speaker'],head_centre_sample=110,orir_peak_sample=old,
                                   orir_relative_shift_samples=offset,orir_sha256=hashlib.sha256(samples.tobytes()).hexdigest()))
            target=self.base/f"digital-{row['speaker']}.wav";wav(target,np.pad(samples,(64+10+offset,0)))
            row.update(path=target.name,sha256=hashlib.sha256(target.read_bytes()).hexdigest(),channel=0,crop_start_sample=0,
                       arrival_sample=184,direct_end_sample=280,common_padding_samples=64,original_sha256='a'*64,
                       original_channel=0,original_brir_sha256='b'*64,original_brir_left=0,original_brir_right=1,
                       effective_source_preparation_sha256='c'*64)
        cert=dict(model='source-virtual-head-centre-integer-v1',sample_rate=48000,common_guard_samples=10,
                  effective_source_preparation_sha256='c'*64,directions=directions)
        canonical=json.dumps(cert,separators=(',',':'));cert.update(canonical_json=canonical,sha256=hashlib.sha256(canonical.encode()).hexdigest())
        c['source_virtual_reference']=cert
        fields=('position','speaker','sha256','channel','crop_start_sample','arrival_sample','direct_end_sample','arrival_kind',
                'original_sha256','original_channel','original_brir_sha256','original_brir_left','original_brir_right',
                'common_padding_samples','effective_source_preparation_sha256','source_virtual_reference_sha256')
        def bind(row):
            text=json.dumps({key:row.get(key) for key in fields},separators=(',',':'))
            row.update(source_virtual_reference_binding_json=text,source_virtual_reference_binding_sha256=hashlib.sha256(text.encode()).hexdigest())
        for row in c['measurements']:
            row.update(source_virtual_reference=cert,source_virtual_reference_sha256=cert['sha256']);bind(row)
        data=load_dataset(c,self.base)
        self.assertTrue(data.timing_qualified);self.assertTrue(any('Physical capture clock' in w for w in data.warnings))
        physical=copy.deepcopy(c);physical['settings']['design_domain']='physical'
        with self.assertRaisesRegex(ValueError,'source-only'):load_dataset(physical,self.base)
        physical['timing_reference']='shared_clock'
        with self.assertRaisesRegex(ValueError,'source-only'):load_dataset(physical,self.base)
        edited=copy.deepcopy(c);edited['measurements'][0]['arrival_sample']+=1
        with self.assertRaisesRegex(ValueError,'Edited/stale'):load_dataset(edited,self.base)
        tampered=copy.deepcopy(c);row=tampered['measurements'][0];target=self.base/row['path']
        _,samples=read_wav_bytes(target.read_bytes());samples[200,0]+=.25;wav(target,samples)
        row['sha256']=hashlib.sha256(target.read_bytes()).hexdigest();bind(row)
        with self.assertRaisesRegex(ValueError,'replay'):load_dataset(tampered,self.base)

    def test_hash_nonfinite_and_identical_speakers(self):
        c = copy.deepcopy(self.config); c['measurements'][0]['sha256'] = '0'*64
        with self.assertRaisesRegex(ValueError, 'SHA256'): load_dataset(c, self.base)
        for p in range(4):
            _, data = read_wav_bytes((self.base/f'p{p}.wav').read_bytes())
            data[:, 1] = data[:, 0]; wav(self.base/f'p{p}.wav', data)
        with self.assertRaisesRegex(ValueError, 'Duplicate speaker responses'): load_dataset(self.config, self.base)
        data[0, 0] = np.nan; wav(self.base/'bad.wav', data)
        with self.assertRaisesRegex(ValueError, 'finite'): read_wav_bytes((self.base/'bad.wav').read_bytes())

    def test_shared_virtual_response_aliases(self):
        c = copy.deepcopy(self.config)
        c['settings'] = {'design_domain': 'source'}
        names = [s['id'] for s in c['speakers']]
        for p in range(4):
            _, data = read_wav_bytes((self.base/f'p{p}.wav').read_bytes())
            data[:, 1] = data[:, 0]; wav(self.base/f'p{p}.wav', data)
            cells = [m for m in c['measurements'] if m['position'] == f'p{p}']
            for key in ('arrival_sample', 'direct_end_sample'):
                cells[1][key] = cells[0][key]
        with self.assertRaisesRegex(ValueError, 'Duplicate speaker'): load_dataset(c, self.base)
        c['speakers'][1]['shared_response_of'] = names[0]
        result = load_dataset(c, self.base)
        self.assertEqual(len(result.speakers), len(c['speakers']))
        self.assertTrue(any('not an independent' in v for v in result.warnings))
        c['settings']['design_domain'] = 'physical'
        with self.assertRaisesRegex(ValueError, 'source-only'): load_dataset(c, self.base)
        c['settings']['design_domain'] = 'source'
        c['measurements'][1]['arrival_sample'] += 1
        with self.assertRaisesRegex(ValueError, 'alias differs'): load_dataset(c, self.base)
        c['speakers'][1]['shared_response_of'] = names[1]
        with self.assertRaisesRegex(ValueError, 'non-aliased'): load_dataset(c, self.base)

    def test_reused_capture_cannot_qualify_holdout(self):
        c = copy.deepcopy(self.config)
        for m in c['measurements']:
            if m['position'] == 'p3': m['path'] = 'p0.wav'
        with self.assertRaisesRegex(ValueError, 'Reused capture'): load_dataset(c, self.base)

    def test_delay_budget_and_unknown_settings(self):
        with self.assertRaisesRegex(ValueError, 'budget'): Settings.parse({'reference_delay_ms': 15})
        with self.assertRaisesRegex(ValueError, 'Unknown'): Settings.parse({'delay_mss': 10})
        s = Settings.parse({'reference_delay_ms': 15, 'new_runtime_latency_ms': 0})
        self.assertEqual(s.reference_delay_ms, 15)
        s = Settings.parse({'backend': 'iir'})
        self.assertEqual((s.reference_delay_ms, s.new_runtime_latency_ms, s.helper_extra_ms), (0, 0, 0))
        for key in ('reference_delay_ms', 'new_runtime_latency_ms', 'helper_extra_ms'):
            with self.assertRaisesRegex(ValueError, 'zero-added-delay'):
                Settings.parse({'backend': 'iir', key: 1})

    def test_normalized_weighted_projection(self):
        from .optimizer import project_normalized
        x = np.array([[[2j, 2., -3j]]]); cap = np.array([[[1., .1, .3]]])
        y = project_normalized(x, cap, .5)
        self.assertLessEqual(float(np.sum(cap*abs(y))), .5+1e-10)
        self.assertLessEqual(float(np.max(abs(y))), 1+1e-12)
        self.assertLess(float(np.max(abs((y/x).imag))), 1e-12)
        # Idempotence also exercises the inactive weighted row branch.
        np.testing.assert_allclose(project_normalized(y, cap, .5), y, atol=1e-10)

    def test_source_acoustic_jacobian_matches_independent_difference(self):
        from .generator import _acoustic_residual
        rng=np.random.default_rng(923)
        z=np.ones((2,9),complex)+.1*(rng.normal(size=(2,9))+1j*rng.normal(size=(2,9)))
        derivative=.03*(rng.normal(size=(2,9,4))+1j*rng.normal(size=(2,9,4)))
        weight=np.sqrt(np.array([.3,.7])[:,None]/9)
        residual,jacobian=_acoustic_residual(z,derivative,weight,3,np.pi/6)
        for k in range(4):
            plus,_=_acoustic_residual(z+1e-6*derivative[:,:,k],derivative,weight,3,np.pi/6)
            minus,_=_acoustic_residual(z-1e-6*derivative[:,:,k],derivative,weight,3,np.pi/6)
            np.testing.assert_allclose(jacobian[:,k],(plus-minus)/2e-6,rtol=2e-6,atol=2e-9)
        self.assertTrue(np.isfinite(residual).all())

    def test_source_acoustic_stationarity_holdout_and_failed_iteration(self):
        from types import SimpleNamespace
        from .generator import source_acoustic_refinement
        ds=SimpleNamespace(train=np.array([0]),sample_rate=48000,primary=[0],inputs=[{'id':'a'}])
        s=Settings.parse({'backend':'iir','design_domain':'source','solver_tolerance':1e-6})
        f=np.linspace(0,500,101);h=np.full((2,len(f),1),2.,complex);target=np.ones_like(h)
        basis=np.ones((len(f),1),complex);q=np.ones((len(f),1),complex);c=np.zeros((1,1,1))
        stats=dict(converged=True,stationarity_relative=0.,primal_max=0.,dual_max=0.)
        args=(ds,s,h,target,f,basis,q,c,np.zeros((1,1),int),0,np.array([1.]),stats)
        first,report=source_acoustic_refinement(*args)
        self.assertTrue(report['converged']);row=report['source_acoustic_refinement']['columns'][0]
        self.assertTrue(row['selected']);self.assertLessEqual(row['stationarity_scaled'],s.solver_tolerance)
        self.assertLess(abs(1+first[0,0,0]-.5),.01)
        h[1]*=1e4*np.exp(2j);target[1]*=.001
        second,_=source_acoustic_refinement(*args)
        np.testing.assert_array_equal(first,second)
        h2=np.concatenate([h,.25*h],axis=2);q2=np.ones((len(f),2),complex)
        seeded=np.zeros((2,1,1));seeded[1,0,0]=-.01
        refined,seed_report=source_acoustic_refinement(ds,s,h2,target,f,basis,q2,seeded,np.zeros((2,1),int),0,np.array([1.]),stats)
        np.testing.assert_array_equal(refined[1],seeded[1])
        self.assertTrue(seed_report['source_acoustic_refinement']['helpers_preserved'])
        self.assertTrue(seed_report['source_acoustic_refinement']['columns'][0]['selected'])
        self.assertLessEqual(seed_report['source_acoustic_refinement']['columns'][0]['magnitude_rms_db'][0],s.max_magnitude_rms_db)
        self.assertLessEqual(seed_report['source_acoustic_refinement']['columns'][0]['phase_rms_deg'][0],s.max_phase_rms_deg)
        short=copy.copy(s);short.iterations=1
        failed,failed_report=source_acoustic_refinement(ds,short,h,target,f,basis,q,c,np.zeros((1,1),int),0,np.array([1.]),stats)
        self.assertFalse(failed_report['source_acoustic_refinement']['columns'][0]['converged'])
        np.testing.assert_array_equal(failed,c)

    def test_quadratic_seat_projection(self):
        from .objectives import ellipsoid_setup, project_ellipsoid, quadratic_value
        h = np.eye(2); r = np.zeros(2)
        projection = project_ellipsoid(np.array([3., 4.]), ellipsoid_setup(h, r, 0, 1))
        np.testing.assert_allclose(projection, [.6, .8], atol=1e-9)
        h = np.diag([1., 4.]); r = np.array([1., 0.])
        point = project_ellipsoid(np.array([5., 1.]), ellipsoid_setup(h, r, 1, .5))
        self.assertLessEqual(quadratic_value(h, r, 1, point), .5+1e-9)

    def test_analytic_peq_jacobian_and_joint_fit(self):
        from .peq import response_jacobian, refine
        f = np.geomspace(250, 20000, 400)
        x = np.array([[np.log(2300), np.log(1.7), -4.2]])
        _, jac = response_jacobian(x, f, 48000)
        for i in range(3):
            a = x.copy(); b = x.copy(); a[0, i] += 1e-5; b[0, i] -= 1e-5
            numeric = (response_jacobian(a, f, 48000)[0]-response_jacobian(b, f, 48000)[0])/2e-5
            np.testing.assert_allclose(jac[:, i], numeric, atol=1e-6, rtol=1e-5)
        desired = response_jacobian(x, f, 48000)[0]
        seed = x.copy(); seed[0, 0] += .15; seed[0, 2] = -2
        _, report = refine(seed, f, desired, 48000, 700, 16000, 3, 12, f)
        self.assertLess(report['final_gain_fit_mse_db2'], .001)

    def test_adverse_seat_constraint_is_generated_and_enforced(self):
        from .optimizer import optimize
        f = np.array([40., 60.]); b = np.ones((2, 1), complex); q = np.ones((2, 1), complex)
        h = np.ones((2, 2, 1), complex); target = np.array([[[0.], [0.]], [[2.], [2.]]], complex)
        cap = np.full((2, 1, 1), 1.94); results = []
        for enabled in (False, True):
            s = Settings.parse({'backend': 'iir', 'seat_normalize': True, 'seat_protection': enabled, 'iterations': 1000})
            _, stats = optimize(b, b, q, q, h, target, f, f, np.array([0, 1]), np.array([.99, .01]),
                                np.ones(2), np.ones(2), [0], np.zeros((1, 1), int), 0, 48000, cap, 1.94, s)
            self.assertTrue(stats['converged'], stats)
            results.append(stats)
        self.assertGreater(max(v['loss_ratio'] for v in results[0]['modeled_seat_losses']), 3)
        self.assertLessEqual(max(v['loss_ratio'] for v in results[1]['modeled_seat_losses']), 1.002)
        self.assertGreater(results[1]['active_seat_constraints_per_input'][0], 0)

    def test_complex_projection_coherent_row_limit(self):
        x = np.array([[[2j, 3, -4j], [1j, 1, 1j]]])
        caps = np.ones_like(x.real)
        y = project_matrix(x, caps, 1.5)
        self.assertLessEqual(np.max(np.sum(abs(y), axis=2)), 1.5+1e-12)
        self.assertLessEqual(np.max(abs(y)), 1+1e-12)
        self.assertAlmostEqual(float(np.max(abs((y/x).imag))), 0)


class Generation(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(); cls.base = Path(cls.tmp.name)
        cls.config = fixture(cls.base); cls.dataset = load_dataset(cls.config, cls.base)
        cls.models = {kind: solve(cls.dataset, settings(kind)) for kind in ('fir', 'iir')}

    @classmethod
    def tearDownClass(cls): cls.tmp.cleanup()

    def test_source_export_preserves_all_shared_settings_and_failed_gates(self):
        from .native_artifact import export_native
        from dataclasses import fields
        for backend, (model, stats) in self.models.items():
            destination = self.base / ('source-export-'+backend)
            export_model(model, destination)
            report = evaluate(self.dataset, reload_model(destination), stats)
            (destination/'diagnostics.json').write_text(json.dumps(report))
            output = self.base / ('source-'+backend+'.sparcmimo')
            export_native(destination, output, spatial_source=True)
            raw = output.read_bytes(); size = struct.unpack_from('<I', raw, 12)[0]
            meta = json.loads(raw[56:56+size])
            self.assertEqual(meta['generator_settings'], model['settings'])
            self.assertEqual(set(meta['generator_settings']), {f.name for f in fields(Settings)})
            self.assertEqual(meta['gates'], report['gates'])
            self.assertEqual(meta['status'], report['status'])
            self.assertEqual(meta['source_measurements'], model['source_measurements'])
            expected = bool(model['timing_qualified'] and all(value for name,value in report['gates'].items() if name != 'measured_multipoint_qualification'))
            self.assertEqual(meta['spatial_source']['qualified'], expected)
            report['gates']['acoustic_target'] = False
            report['gates']['measured_multipoint_qualification'] = False
            report['status'] = 'diagnostic_rejected'
            (destination/'diagnostics.json').write_text(json.dumps(report))
            failed = self.base / ('source-failed-'+backend+'.sparcmimo')
            export_native(destination, failed, spatial_source=True)
            raw = failed.read_bytes(); size = struct.unpack_from('<I', raw, 12)[0]
            meta = json.loads(raw[56:56+size])
            self.assertFalse(meta['spatial_source']['qualified'])
            self.assertFalse(meta['offline_qualified'])

    def test_full_matrix_finite_causal_and_direct_composition(self):
        for kind, (model, stats) in self.models.items():
            with self.subTest(kind=kind):
                bins = np.arange(0, model['nfft']//2+1, 50)
                g = matrix_response(model, bins, model['nfft'])
                self.assertEqual(g.shape[1:], (2, 2))
                self.assertTrue(np.isfinite(g).all())
                self.assertGreater(np.max(abs(g[:, 0, 1])), 1e-6)
                self.assertGreater(np.max(abs(g[:, 0, 0]-g[:, 0, 1])), .1)
                self.assertLessEqual(model['settings']['reference_delay_ms']+model['settings']['new_runtime_latency_ms'], 15)
                if kind == 'fir':
                    self.assertTrue(np.isfinite(model['fir']).all())
                    self.assertGreater(model['fir'].shape[2], 720)  # long FIR with small additional delay
                    for i, j in [(0, 1), (1, 0)]:
                        first = int(model['path_delays'][i, j])
                        self.assertLess(np.max(abs(model['fir'][i, j, :first])), 1e-15)
                else:
                    self.assertEqual(model['reference_delay_samples'], 0)
                    self.assertFalse(np.any(model['path_delays']))
                    self.assertEqual(model['settings']['new_runtime_latency_ms'], 0)
                    self.assertTrue(all(max(abs(np.roots(a))) < 1 for a in model['basis']['denominators']))

    def test_exact_roundtrip_final_response_and_tamper_rejection(self):
        for kind, (model, stats) in self.models.items():
            dest = self.base/f'export-{kind}'; export_model(model, dest); restored = reload_model(dest)
            bins = np.arange(0, model['nfft']//2+1, 127)
            np.testing.assert_array_equal(matrix_response(model, bins, model['nfft']), matrix_response(restored, bins, model['nfft']))
            report = evaluate(self.dataset, restored, stats)
            json.dumps(report, allow_nan=False)
            self.assertEqual(len(report['positions']), 4)
            self.assertEqual(len(report['late_energy']), 8)
            self.assertTrue(report['gates']['numeric'])
            self.assertTrue(report['gates']['realized_drive_grid'], report['maximum_cell_cap_excess'])
            self.assertFalse(report['installed'])
            self.assertLess(report['worst_position_magnitude_rms_db'], 3)
            (dest/'model.json').write_text('{}')
            with self.assertRaisesRegex(ValueError, 'hash mismatch'): reload_model(dest)

    def test_holdout_never_changes_coefficients(self):
        h = copy.deepcopy(self.dataset)
        h.impulses = np.pad(h.impulses, ((0, 0), (0, 0), (0, 90000)))
        h.lengths[-1] = h.impulses.shape[2]
        h.impulses[-1] *= 5
        h.impulses[-1, :, 300:500] += .2
        for kind in ('fir', 'iir'):
            altered, _ = solve(h, settings(kind))
            original = self.models[kind][0]
            self.assertEqual(altered['nfft'], original['nfft'])
            np.testing.assert_array_equal(altered['coefficients'], original['coefficients'])
            for a, b in zip(altered['direct'], original['direct']):
                np.testing.assert_array_equal(a.get('taps', a.get('sos')), b.get('taps', b.get('sos')))

    def test_iir_independent_time_domain_execution(self):
        from .dsp import filter_sos
        model = self.models['iir'][0]; length = model['nfft']
        for i, j in [(0, 0), (0, 1)]:
            impulse = np.zeros(length); impulse[0] = 1
            y = impulse*model['parallel_feedthrough'][i, j]
            for section in model['parallel_sos'][i, j]: y += filter_sos(impulse, [section])
            y = filter_sos(y, model['basis']['lowpass_sos'])
            delay = int(model['path_delays'][i, j])
            if delay: y = np.r_[np.zeros(delay), y[:-delay]]
            if i == model['primary'][j]: y[model['reference_delay_samples']] += 1
            y = filter_sos(y, model['direct'][i]['sos'])
            bins = np.arange(10, length//2, 37)
            observed = np.fft.rfft(y)[bins]
            expected = matrix_response(model, bins, length)[:, i, j]
            np.testing.assert_allclose(observed, expected, rtol=1e-7, atol=1e-7)

    def test_direct_holdout_degradation_is_not_hidden(self):
        h = copy.deepcopy(self.dataset)
        for i in range(len(h.speakers)):
            at = int(h.arrivals[-1, i])
            h.impulses[-1, i, at+12] += .95
        for kind, (model, stats) in self.models.items():
            report = evaluate(h, model, stats)
            self.assertFalse(report['gates']['direct_acoustic_target'], kind)
            self.assertFalse(report['offline_gates_pass'])

    def test_band_etc_distinguishes_attenuation_and_decay(self):
        from .diagnostics import band_etc
        from .generator import evaluation_fft
        model = copy.deepcopy(self.models['fir'][0])
        model['fir'][:] = 0
        for j, i in enumerate(model['primary']): model['fir'][i, j, model['reference_delay_samples']] = .5
        report = band_etc(self.dataset, model, matrix_response, evaluation_fft)
        for row in report['per_position_input']:
            self.assertAlmostEqual(row['windows'][3]['change_db'], -6.020599913, places=6)
            self.assertAlmostEqual(row['late_80_300_fraction_change_db'], 0, places=6)

    def test_generalized_rectangular_and_scale(self):
        for n, k, high in ((1, 1, 50), (3, 2, 120), (5, 3, 240)):
            folder = self.base/f'generic-{n}-{k}'; folder.mkdir()
            config = fixture(folder, speakers=n, inputs=k)
            data = load_dataset(config, folder)
            for kind in ('fir', 'iir'):
                with self.subTest(outputs=n, inputs=k, kind=kind):
                    s = settings(kind); s.support_high_hz = high; s.correction_low_hz = 15 if high == 50 else 25
                    model, stats = solve(data, s)
                    bins = np.arange(0, model['nfft']//2+1, 9)
                    g = matrix_response(model, bins, model['nfft'])
                    self.assertEqual(g.shape[1:], (n, k))
                    self.assertTrue(stats['converged'], (stats['primal_max'], stats['dual_max'], stats['stationarity_relative']))
                    self.assertTrue(stats['design_grid_path_feasible'])
                    self.assertTrue(stats['design_grid_row_feasible'])
                    from .generator import caps_for
                    f = np.fft.rfftfreq(model['nfft'], 1/48000)[bins]
                    self.assertLessEqual(float(np.max(abs(g)-caps_for(data, f, s))), 1e-6)
                    scaled = copy.deepcopy(data); scaled.impulses *= .1
                    second, _ = solve(scaled, s)
                    np.testing.assert_allclose(second['coefficients'], model['coefficients'], rtol=1e-5, atol=1e-6)

    def test_permutation_invariance_and_iteration_rejection(self):
        folder = self.base/'permutation'; folder.mkdir()
        data = load_dataset(fixture(folder, speakers=3, inputs=2), folder)
        order = np.array([2, 0, 1]); inverse = np.argsort(order); inp_order = np.array([1, 0])
        permuted = copy.deepcopy(data)
        permuted.speakers = [data.speakers[i] for i in order]
        permuted.inputs = [data.inputs[i] for i in inp_order]
        for key in ('impulses', 'lengths', 'arrivals', 'direct_ends'):
            setattr(permuted, key, getattr(data, key)[:, order].copy())
        for kind in ('fir', 'iir'):
            s = settings(kind); original, _ = solve(data, s); altered, _ = solve(permuted, s)
            bins = np.arange(0, original['nfft']//2, 43)
            a = matrix_response(original, bins, original['nfft'])
            b = matrix_response(altered, bins, altered['nfft'])[:, inverse][:, :, inp_order]
            np.testing.assert_allclose(a, b, rtol=1e-5, atol=1e-6)
            s.iterations = 1; _, stats = solve(data, s)
            self.assertFalse(stats['converged'])

    def test_rank_revealing_correlated_fir_basis(self):
        s = settings('fir'); s.fir_basis_count = 48; s.fir_stride = 1
        model, stats = solve(self.dataset, s)
        self.assertTrue(np.isfinite(model['fir']).all())
        self.assertTrue(any(v['rank'] < 48 for v in stats['conditioning']))
        self.assertLess(max(v['whitening_error'] for v in stats['conditioning']), 1e-5)

    def test_time_and_seat_objective_exact_realization(self):
        for kind in ('fir', 'iir'):
            s = settings(kind); s.early_weight = .5; s.late_weight = 1
            s.seat_protection = True; s.seat_normalize = True; s.iterations = 1000
            if kind == 'iir': s.iir_pole_strategy = 'adaptive'; s.direct_peq_refine = True
            model, stats = solve(self.dataset, s)
            report = evaluate(self.dataset, model, stats)
            self.assertTrue(stats['converged'], (kind, stats['primal_max'], stats['stationarity_relative'], stats['seat_relative_excess']))
            self.assertTrue(report['gates']['realized_seat_protection'], report['objective'])
            self.assertTrue(report['gates']['realized_drive_grid'])
            exact = {(r['position'], r['input']): r for r in report['objective']['per_position_input']}
            for r in stats['modeled_seat_losses']:
                key = (self.dataset.positions[r['position_index']]['id'], self.dataset.inputs[r['input_index']]['id'])
                self.assertAlmostEqual(r['loss_ratio'], exact[key]['loss_ratio'], delta=1e-4)
            changed = copy.deepcopy(self.dataset); changed.impulses[-1] *= 4
            other, _ = solve(changed, s)
            np.testing.assert_array_equal(model['coefficients'], other['coefficients'])

    def test_cached_evaluation_keeps_full_drive_and_late_checks(self):
        from .generator import scan_drive, late_energy, evaluation_fft
        for kind, (model, stats) in self.models.items():
            report = evaluate(self.dataset, model, stats)
            reference = scan_drive(self.dataset, model, Settings.parse(model['settings']), evaluation_fft(self.dataset, model))
            self.assertEqual(report['drive_full_fft_scan'], reference)
            late = late_energy(self.dataset, model, Settings.parse(model['settings']))
            for a, b in zip(late, report['late_energy']):
                self.assertAlmostEqual(a['absolute_energy_change_db'], b['absolute_energy_change_db'], places=10)

    def test_adaptive_pole_decay_bound_and_permutation(self):
        from .poles import adaptive_poles
        poles = adaptive_poles(self.dataset, 120, 8, 80)
        maximum = np.exp(-np.log(1000)/(48000*.08))
        self.assertTrue(all(0 < radius <= maximum+1e-14 for _, radius in poles))
        other = copy.deepcopy(self.dataset)
        other.impulses = other.impulses[:, ::-1]; other.lengths = other.lengths[:, ::-1]
        other.arrivals = other.arrivals[:, ::-1]; other.speakers = other.speakers[::-1]
        np.testing.assert_array_equal(poles, adaptive_poles(other, 120, 8, 80))


class DomainPolicy(unittest.TestCase):
    def test_source_projection_preserves_unbounded_inband_but_enforces_helper_stopband(self):
        from .optimizer import project_normalized
        value=np.array([[[4+3j, -6j]], [[2., 9.]]], dtype=complex)
        caps=np.ones_like(value.real);mask=np.array([[[False,False]],[[False,True]]])
        projected=project_normalized(value,caps,float('inf'),mask)
        np.testing.assert_array_equal(projected[~mask],value[~mask])
        self.assertEqual(abs(projected[mask][0]),1.)
        physical=project_normalized(value,caps,1.5)
        self.assertLessEqual(np.max(np.sum(abs(physical),axis=2)),1.5+1e-9)

    def test_source_caps_ignore_physical_load_options_and_never_qualify_as_physical(self):
        from dataclasses import asdict
        from .generator import caps_for
        from .native_artifact import export_native
        with tempfile.TemporaryDirectory() as directory:
            root=Path(directory);data=load_dataset(fixture(root),root)
            for backend in ('fir','iir'):
                with self.subTest(backend=backend):
                    s=settings(backend);s.design_domain='source'
                    other=Settings.parse({**asdict(s),'max_row_gain_db':18,'max_path_gain_db':18,'max_helper_gain_db':6})
                    f=np.array([30.,70.,120.,240.,1000.])
                    np.testing.assert_array_equal(caps_for(data,f,s),caps_for(data,f,other))
                    model,stats=solve(data,s);report=evaluate(data,model,stats)
                    self.assertTrue(report['gates']['solver'])
                    self.assertTrue(report['gates']['realized_drive_grid'])
                    self.assertFalse(report['constraint_policy']['physical_row_path_helper_caps'])
                    self.assertFalse(report['gates']['measured_multipoint_qualification'])
                    output=root/backend;export_model(model,output)
                    (output/'diagnostics.json').write_text(json.dumps(report))
                    with self.assertRaisesRegex(ValueError,'physical speaker'):
                        export_native(output,root/(backend+'-physical.sparcmimo'))
                    export_native(output,root/(backend+'-source.sparcmimo'),spatial_source=True)
            with self.assertRaises(ValueError):Settings.parse({'design_domain':'unknown'})

if __name__ == '__main__': unittest.main()
