# SPDX-License-Identifier: AGPL-3.0-only
"""Real app request -> final coefficient review, without device or user files."""
import json
import tempfile
import unittest
from pathlib import Path
from dataclasses import asdict, fields
from .test_generator import fixture, settings
from .app_worker import schema, run


class AppWorker(unittest.TestCase):
    def test_review_uses_full_holdout_and_runtime_latency(self):
        import numpy as np
        from .test_generator import wav
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            config = fixture(root, positions=2, speakers=1)
            echo = np.zeros(70000)
            echo[104] = 1
            echo[104+65536] = .5
            wav(root/'p1.wav', echo)
            config['settings'] = dict(reference_delay_ms=400/48, new_runtime_latency_ms=320/48,
                                      fir_basis_count=8, iterations=1, direct_enabled=False)
            request = root/'request.json'
            request.write_text(json.dumps(dict(domain='physical', measurement=config)))
            self.assertEqual(run(request), 0, (root/'status.json').read_text())
            review = json.loads((root/'review.json').read_text())
            with self.subTest('holdout'):
                self.assertAlmostEqual(review['curves'][1]['magnitude'][0][0], 20*np.log10(1.5))
            with self.subTest('latency'):
                self.assertAlmostEqual(review['added_delay_ms']*48, 656)
                self.assertAlmostEqual(review['reserved_delay_ms']*48, 720)
            with self.subTest('decay'):
                self.assertIs(review.get('iir_decay_limit_active'), False)

    def test_isolated_worker_matches_shipped_schema(self):
        import subprocess
        import sys

        package = Path(__file__).resolve().parent
        with tempfile.TemporaryDirectory() as temp:
            output = Path(temp) / 'generated schema.json'
            subprocess.run(
                [sys.executable, '-I', '-B', str(package / 'app_worker.py'), '--schema', str(output)],
                cwd=temp, check=True, timeout=30,
            )
            self.assertEqual(json.loads(output.read_text(encoding='utf-8')),
                             json.loads((package / 'app_schema.json').read_text(encoding='utf-8')))

    def test_schema_covers_typed_settings_and_sample_precision(self):
        specs = {v['key']: v for v in schema()['fields']}
        self.assertEqual(set(specs), {f.name for f in fields(type(settings('fir')))})
        self.assertEqual(specs['max_row_gain_db']['kind'], 'number')
        self.assertEqual(specs['fir_basis_count']['kind'], 'integer')
        self.assertEqual(specs['new_runtime_latency_ms']['default'] * 48, 256)
        self.assertEqual(specs['iir_max_decay_ms']['active_when'], dict(backend='iir', iir_pole_strategy='adaptive'))

    def test_real_source_and_physical_review_keep_qualification_separate(self):
        for source in (True, False):
            with self.subTest(source=source), tempfile.TemporaryDirectory() as temporary:
                root = Path(temporary)
                config = fixture(root, positions=1 if source else 4)
                if source:
                    config['positions'][0]['split'] = 'train'
                    for cell in config['measurements']:
                        import hashlib
                        cell.update(original_path=cell['path'], original_channel=cell['channel'],
                                    original_sha256=hashlib.sha256((root/cell['path']).read_bytes()).hexdigest(),
                                    common_padding_samples=0)
                config['settings'] = asdict(settings('fir'))
                request = root/'request.json'
                request.write_text(json.dumps(dict(domain='source' if source else 'physical', measurement=config)))
                self.assertEqual(run(request), 0, (root/'status.json').read_text())
                report = json.loads((root/'review.json').read_text())
                self.assertTrue(Path(report['artifact']).exists())
                self.assertEqual(len(report['curves']), len(config['positions'])*len(config['inputs']))
                self.assertTrue(report['coefficients_reloaded'])
                self.assertEqual(report['settings']['design_domain'], 'source' if source else 'physical')
                self.assertEqual(report['gates']['measured_multipoint_qualification'], not source)
                for curve in report['curves']:
                    self.assertEqual(len(curve['magnitude']), 3)
                    self.assertEqual(len(curve['phase']), 3)
                    self.assertEqual(len(curve['frequency']), len(curve['magnitude'][0]))

    def test_atomic_status_retries_transient_permission_but_not_permanent_failure(self):
        from unittest.mock import patch
        import os
        from .app_worker import atomic_json
        with tempfile.TemporaryDirectory() as temporary:
            path=Path(temporary)/'status.json';replace=os.replace;attempts=0
            def transient(source,destination):
                nonlocal attempts
                attempts+=1
                if attempts<4:
                    raise PermissionError('injected Windows reader contention')
                return replace(source,destination)
            with patch.object(os, 'replace', side_effect=transient):
                atomic_json(path,dict(state='complete'))
            self.assertEqual(attempts,4)
            self.assertEqual(json.loads(path.read_text())['state'],'complete')
            with patch.object(os, 'replace', side_effect=PermissionError('permanent')) as blocked:
                with self.assertRaises(PermissionError):
                    atomic_json(path,dict(state='failed'))
                self.assertEqual(blocked.call_count,8)
            self.assertEqual(json.loads(path.read_text())['state'],'complete')

    @unittest.skipUnless(__import__('os').name=='nt','Windows owner lifecycle')
    def test_owned_worker_exits_when_its_parent_ends(self):
        import ctypes,subprocess,sys,os
        repo=str(Path(__file__).resolve().parents[1])
        code=f"import sys,time;sys.path.insert(0,{repo!r});from lowband_mimo_generator.app_worker import watch_parent;watch_parent();time.sleep(30)"
        parent=f"import subprocess,sys,time;p=subprocess.Popen([sys.executable,'-I','-B','-c',{code!r}],stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL);print(p.pid,flush=True);time.sleep(.5)"
        owned=subprocess.run([sys.executable,'-I','-B','-c',parent],capture_output=True,text=True,timeout=5,check=True)
        pid=int(owned.stdout.strip());kernel=ctypes.windll.kernel32
        kernel.OpenProcess.argtypes=[ctypes.c_uint,ctypes.c_int,ctypes.c_uint];kernel.OpenProcess.restype=ctypes.c_void_p
        handle=kernel.OpenProcess(0x100001,False,pid)  # own created child: synchronize + terminate on test failure
        if not handle:
            return  # already exited
        kernel.WaitForSingleObject.argtypes=[ctypes.c_void_p,ctypes.c_uint];kernel.WaitForSingleObject.restype=ctypes.c_uint
        kernel.CloseHandle.argtypes=[ctypes.c_void_p];kernel.TerminateProcess.argtypes=[ctypes.c_void_p,ctypes.c_uint]
        try:
            status=kernel.WaitForSingleObject(handle,4000)
            if status==258:
                kernel.TerminateProcess(handle,2)
            self.assertEqual(status,0,'The owned worker outlived its exited parent.')
        finally:
            kernel.CloseHandle(handle)

    def test_common_guard_does_not_change_the_designed_matrix(self):
        import numpy as np
        from .measurement import load_dataset, read_wav_bytes
        from .test_generator import wav
        from .generator import solve
        with tempfile.TemporaryDirectory() as temporary:
            base=Path(temporary);config=fixture(base,positions=1);config['positions'][0]['split']='train'
            before,_=solve(load_dataset(config,base),settings('fir'))
            for path in base.glob('p*.wav'):
                _,values=read_wav_bytes(path.read_bytes());wav(path,np.pad(values,((64,0),(0,0))))
            for cell in config['measurements']:
                cell['arrival_sample']+=64;cell['direct_end_sample']+=64
            after,_=solve(load_dataset(config,base),settings('fir'))
            self.assertLess(float(np.max(np.abs(before['fir']-after['fir']))),1e-10)

    def test_malformed_input_reports_failure_without_candidate(self):
        with tempfile.TemporaryDirectory() as temporary:
            root=Path(temporary); request=root/'request.json'
            request.write_text(json.dumps(dict(domain='physical',measurement={})))
            self.assertEqual(run(request),1)
            self.assertEqual(json.loads((root/'status.json').read_text())['state'],'failed')
            self.assertFalse((root/'review.json').exists())


if __name__ == '__main__':
    unittest.main()
