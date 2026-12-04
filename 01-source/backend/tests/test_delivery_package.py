import io
import json
import os
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
os.environ['ONTOTWIN_STORE'] = 'json'
from project_store import ProjectStore
from dataset_package.delivery import DeliveryPackageService, digest
from dataset_package import service as pkg_service
from dataset_package.service import DatasetPackageError
from dataset_package.api import register_dataset_package_routes
from flask import Flask


class DeliveryTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)
        self.source = ProjectStore(str(self.root/'source'), str(self.root/'source-active.json'))
        self.target = ProjectStore(str(self.root/'target'), str(self.root/'target-active.json'))
        self.source.create_project('Source', project_id='source')
        self.target.create_project('Target', project_id='target')
        target = self.target.read_project('target')
        target['dataset'] = {'id':'target','name':'Target','graph_data':{'nodes':[], 'links':[]}}
        self.target.write_project('target', target)
        p = self.source.read_project('source')
        p['dataset'] = {'id':'source','name':'Source','graph_data':{'nodes':[], 'links':[]}}
        p['frames'] = [{'id':'frame-one', 'kind':'image', 'image':{'storage_name':'plan.png'}, 'to_ue':{'matrix':[[1,0,0],[0,1,0],[0,0,1]]}}]
        p['web_interactions']['published'] = {'pages':[{'page_id':'monitor','base_url':'http://127.0.0.1:5000/monitor.html?camera_id=18'}], 'web_policy':{'allowed_hosts':['127.0.0.1']}}
        self.source.write_project('source', p)
        self.src_assets = self.root/'source-assets'
        self.dst_assets = self.root/'target-assets'
        spatial = self.src_assets/'source'/'spatial_frames'
        spatial.mkdir(parents=True)
        (spatial/'plan.png').write_bytes(b'fixture-png')
        web = self.root/'frontend'
        web.mkdir()
        (web/'monitor.html').write_text('<link href="/style.css"><script src="/app.js"></script>', encoding='utf-8')
        (web/'style.css').write_text('body {background:transparent}', encoding='utf-8')
        (web/'app.js').write_text('const href="/monitor.html?camera_id=18";', encoding='utf-8')
        self.exporter = DeliveryPackageService(self.source, asset_root=self.src_assets, frontend_root=web)
        self.importer = DeliveryPackageService(self.target, asset_root=self.dst_assets, frontend_root=web)
        self.package = self.exporter.export_package('source')[0]

    def tearDown(self):
        self.tmp.cleanup()

    def test_copy_restores_images_web_and_keeps_active(self):
        result = self.importer.import_delivery(self.package, 'Copy', origin='http://new-host:5000')
        pid = result['project_id']
        self.assertEqual('target', self.target.get_active_id())
        self.assertEqual(b'fixture-png', (self.dst_assets/pid/'spatial_frames/plan.png').read_bytes())
        project = self.target.read_project(pid)
        url = project['web_interactions']['published']['pages'][0]['base_url']
        self.assertEqual(f'http://new-host:5000/api/v2/project-assets/{pid}/web/monitor.html?camera_id=18', url)
        self.assertIn(f'/api/v2/project-assets/{pid}/web/style.css', (self.dst_assets/pid/'web/monitor.html').read_text())
        self.assertEqual(4, result['attachments_restored'])

    def test_update_preserves_binding_and_rollback(self):
        original = self.target.read_project('target')
        original.setdefault('dataset', {}).update(id='target',name='Target',bound_ue_project_id='ue-test',bound_ue_project_name='UE Test')
        self.target.write_project('target',original)
        assets = self.dst_assets/'target'
        assets.mkdir(parents=True)
        (assets/'old.txt').write_text('old')
        preview = self.importer.target_preview(self.package, 'target')
        self.importer.import_delivery(self.package,target_id='target',expected=preview['target']['fingerprint'],stopped=True)
        updated = self.target.read_project('target')
        self.assertEqual('ue-test',updated['dataset']['bound_ue_project_id'])
        self.assertEqual('Target',updated['name'])
        self.assertFalse((assets/'old.txt').exists())
        self.importer.rollback('target',stopped=True)
        self.assertEqual(original,self.target.read_project('target'))
        self.assertEqual('old',(assets/'old.txt').read_text())

    def test_digest_ignores_instance_liveness_fields_but_detects_content_changes(self):
        base = {'id': 'p1', 'name': 'A', 'instances': {'I1': {'id': 'I1', 'raw_state': {'rpm': 10}}}}
        with_runtime = {'id': 'p1', 'name': 'A', 'instances': {'I1': {'id': 'I1', 'raw_state': {'rpm': 10}, 'last_seen': None, 'last_seen_at': '2026-11-24T00:00:00Z', 'status': 'online'}}}
        edited = {'id': 'p1', 'name': 'A', 'instances': {'I1': {'id': 'I1', 'raw_state': {'rpm': 20}, 'last_seen': None, 'status': 'online'}}}
        self.assertEqual(digest(base), digest(with_runtime))
        self.assertNotEqual(digest(base), digest(edited))

    def test_missing_attachment_blocks_full_export(self):
        (self.src_assets/'source/spatial_frames/plan.png').unlink()
        with self.assertRaises(DatasetPackageError): self.exporter.export_package('source')
        package = self.exporter.export_package('source', data_only=True)[0]
        self.assertEqual('data_only',self.importer.preflight(package)['attachments']['mode'])

    def test_partial_attachment_copy_keeps_intact_floorplans_when_another_is_missing(self):
        p = self.source.read_project('source')
        p['frames'].append({'id':'frame-two', 'kind':'image', 'image':{'storage_name':'missing_plan.png'}, 'to_ue':{'matrix':[[1,0,0],[0,1,0],[0,0,1]]}})
        self.source.write_project('source', p)
        with self.assertRaises(DatasetPackageError):
            self.exporter.export_package('source')
        package, _, manifest = self.exporter.export_package('source', allow_missing_attachments=True)
        self.assertEqual(['spatial_frames/missing_plan.png'], manifest['missing_attachments'])
        self.assertEqual('partial_assets', manifest['delivery_mode'])
        copied = self.importer.import_delivery(package, 'PartialCopy', origin='http://new-host:5000')
        pid = copied['project_id']
        self.assertEqual(b'fixture-png', (self.dst_assets/pid/'spatial_frames/plan.png').read_bytes())
        self.assertFalse((self.dst_assets/pid/'spatial_frames/missing_plan.png').exists())
        self.assertTrue((self.dst_assets/pid/'web/monitor.html').exists())

    def test_stale_preview_and_unconfirmed_stop_rejected(self):
        with self.assertRaises(DatasetPackageError):
            self.importer.import_delivery(self.package,target_id='target',expected='stale',stopped=True)
        with self.assertRaises(DatasetPackageError):
            self.importer.import_delivery(self.package,target_id='target',expected=digest(self.target.read_project('target')))

    def test_failed_update_restores_data_and_attachments(self):
        old = self.target.read_project('target')
        assets = self.dst_assets/'target'
        assets.mkdir(parents=True)
        (assets/'old.txt').write_text('old')
        original_write = self.target.write_project
        calls = []
        def fail_once(pid, project):
            calls.append(pid)
            if len(calls) == 1: raise OSError('injected write failure')
            return original_write(pid, project)
        with patch.object(self.target,'write_project',side_effect=fail_once):
            with self.assertRaises(OSError):
                self.importer.import_delivery(self.package,target_id='target',expected=digest(old),stopped=True)
        self.assertEqual(old,self.target.read_project('target'))
        self.assertEqual('old',(assets/'old.txt').read_text())

    def test_corrupt_attachment_rejected_before_write(self):
        out = io.BytesIO()
        with zipfile.ZipFile(io.BytesIO(self.package)) as source, zipfile.ZipFile(out,'w') as dest:
            for name in source.namelist():
                dest.writestr(name, b'corrupt' if name.endswith('plan.png') else source.read(name))
        with self.assertRaises(DatasetPackageError): self.importer.import_delivery(out.getvalue(),'Corrupt')

    def test_extra_path_rejected(self):
        out = io.BytesIO(self.package)
        with zipfile.ZipFile(out,'a') as archive: archive.writestr('../escape.txt',b'bad')
        with self.assertRaises(DatasetPackageError): self.importer.preflight(out.getvalue())

    def test_online_runtime_blocks_update(self):
        with patch('scene_interaction.service.get_runtime_status',return_value={'online':True}):
            with self.assertRaises(DatasetPackageError):
                self.importer.import_delivery(self.package,target_id='target',expected=digest(self.target.read_project('target')),stopped=True)

    def test_reexport_imported_web_remaps_again(self):
        first = self.importer.import_delivery(self.package,'First')
        exported = self.importer.export_package(first['project_id'])[0]
        second = self.importer.import_delivery(exported,'Second',origin='http://second:5000')
        pid = second['project_id']
        project = self.target.read_project(pid)
        self.assertTrue(project['web_interactions']['published']['pages'][0]['base_url'].startswith('http://second:5000/'))
        self.assertIn(f'/api/v2/project-assets/{pid}/web/',(self.dst_assets/pid/'web/app.js').read_text())
        self.assertNotIn(first['project_id'],(self.dst_assets/pid/'web/app.js').read_text())

    def test_http_preflight_import_update_rollback_and_web(self):
        app = Flask(__name__)
        register_dataset_package_routes(app,self.target,asset_root=self.dst_assets)
        client = app.test_client()
        def form(**kwargs):
            return {'file':(io.BytesIO(self.package),'test.otdataset'),**kwargs}
        preview = client.post('/api/v2/ontology/dataset-packages/preflight',data=form(target_id='target')).json
        imported = client.post('/api/v2/ontology/dataset-packages/import',data=form(target_id='target',expected=preview['target']['fingerprint'],stopped='true'))
        self.assertEqual(201,imported.status_code,imported.json)
        page = client.get('/api/v2/project-assets/target/web/monitor.html')
        self.assertEqual(200,page.status_code)
        page.close()
        response = client.post('/api/v2/ontology/datasets/target/package-rollback',json={'stopped':True})
        self.assertEqual(200,response.status_code,response.json)

    def test_v1_legacy_package_copy_allowed_update_blocked(self):
        from tests.test_dataset_package import DatasetPackageTests
        package = self.exporter.export_package('source',data_only=True)[0]
        def legacy(manifest, project):
            manifest['format_version'] = 1
            manifest.pop('delivery_mode',None)
            manifest.pop('attachments',None)
        old = DatasetPackageTests.rebuild_package(package, legacy)
        self.assertEqual('legacy',self.importer.preflight(old)['attachments']['mode'])
        self.importer.import_delivery(old,'Legacy')
        with self.assertRaises(DatasetPackageError):
            self.importer.import_delivery(old,target_id='target',expected=digest(self.target.read_project('target')),stopped=True)

    def test_http_binding_switch_keeps_active_and_old_project(self):
        from ue_project_binding import rebuild_index, index_lookup
        self.target.create_project('Other',project_id='other')
        old = self.target.read_project('target')
        old.setdefault('dataset',{}).update(id='target',name='Target',bound_ue_project_id='ue-test',bound_ue_project_name='UE Test')
        self.target.write_project('target',old)
        active = self.target.get_active_id()
        app = Flask(__name__)
        register_dataset_package_routes(app,self.target,asset_root=self.dst_assets)
        response = app.test_client().post('/api/v2/ontology/datasets/other/package-bind',json={'ue_id':'ue-test','expected_previous':'target','replace':True,'stopped':True})
        self.assertEqual(200,response.status_code,response.json)
        self.assertEqual(active,self.target.get_active_id())
        self.assertEqual('',self.target.read_project('target')['dataset']['bound_ue_project_id'])
        self.assertEqual('other',index_lookup('ue-test'))

    @unittest.skipUnless(os.environ.get('ONTOTWIN_TEST_PG_URL'), 'requires isolated PostgreSQL')
    def test_postgresql_attachments_update_and_rollback(self):
        from db import pg
        pg.DATABASE_URL = os.environ['ONTOTWIN_TEST_PG_URL']
        from project_store_pg import ProjectStorePG
        store = object.__new__(ProjectStorePG)
        ProjectStorePG.__init__(store)
        original = self.target.read_project('target')
        original['id'] = 'delivery-pg-target'
        original['dataset'].update(id='delivery-pg-target',bound_ue_project_id='ue-delivery-pg')
        store.write_project(original['id'],original)
        before = store.read_project(original['id'])
        service = DeliveryPackageService(store,asset_root=self.dst_assets)
        service.import_delivery(self.package,target_id=original['id'],expected=digest(before),stopped=True)
        self.assertEqual('ue-delivery-pg',store.read_project(original['id'])['dataset']['bound_ue_project_id'])
        self.assertTrue((self.dst_assets/original['id']/'spatial_frames/plan.png').exists())
        service.rollback(original['id'],stopped=True)
        self.assertEqual(before,store.read_project(original['id']))

    def test_default_limits_and_env_parsing(self):
        self.assertEqual(512 * 1024 * 1024, pkg_service.DEFAULT_MAX_PACKAGE_MB * 1024 * 1024)
        self.assertEqual(2048 * 1024 * 1024, pkg_service.DEFAULT_MAX_UNCOMPRESSED_MB * 1024 * 1024)
        self.assertEqual('512 MB', pkg_service.format_limit(512 * 1024 * 1024))
        self.assertEqual('2 GB', pkg_service.format_limit(2048 * 1024 * 1024))
        with patch.dict(os.environ, {'ONTOTWIN_TEST_LIMIT_MB': '1024'}):
            self.assertEqual(1024 * 1024 * 1024, pkg_service._env_limit_bytes('ONTOTWIN_TEST_LIMIT_MB', 512))
        with patch.dict(os.environ, {'ONTOTWIN_TEST_LIMIT_MB': 'invalid'}):
            self.assertEqual(512 * 1024 * 1024, pkg_service._env_limit_bytes('ONTOTWIN_TEST_LIMIT_MB', 512))
        with patch.dict(os.environ, {'ONTOTWIN_TEST_LIMIT_MB': '0'}):
            self.assertEqual(1024 * 1024, pkg_service._env_limit_bytes('ONTOTWIN_TEST_LIMIT_MB', 512))

    def test_excludes_type_scan_cache_orphans_and_staging_dirs(self):
        src_dir = self.src_assets / 'source'
        cache = src_dir / 'spatial_frames' / 'type_scan_cache'
        cache.mkdir(parents=True)
        (cache / 'frame-one_deadbeef.json').write_text('{"cached":true}', encoding='utf-8')
        (src_dir / 'spatial_frames' / 'orphan_old.dxf').write_bytes(b'0\nSECTION\n' + b'X' * 4096)
        staging = src_dir / 'migration_staging'
        staging.mkdir()
        (staging / 'dump.json').write_text('{"temp":1}', encoding='utf-8')

        summary = self.exporter.export_summary('source')
        self.assertEqual(4, summary['attachments']['count'])
        package_path = self.root / 'scoped.otdataset'
        _, manifest = self.exporter.export_package_to_file('source', package_path)
        bundled = {item['file'] for item in manifest['attachments']}
        self.assertIn('attachments/spatial_frames/plan.png', bundled)
        self.assertNotIn('attachments/spatial_frames/orphan_old.dxf', bundled)
        self.assertFalse(any('type_scan_cache' in name for name in bundled))
        self.assertFalse(any('migration_staging' in name for name in bundled))
        result = self.importer.import_delivery(package_path, 'ScopedCopy')
        self.assertEqual(4, result['attachments_restored'])

    def test_compressed_and_uncompressed_limits_are_enforced_independently(self):
        p = self.source.read_project('source')
        p['frames'].append({
            'id': 'frame-cad',
            'kind': 'cad',
            'cad': {'storage_name': 'large.dxf'},
        })
        self.source.write_project('source', p)
        # Highly compressible 256 KB text compresses to < 2 KB in ZIP.
        (self.src_assets / 'source' / 'spatial_frames' / 'large.dxf').write_bytes(b'0\nSECTION\n' + b'A' * (256 * 1024))

        with patch.object(pkg_service, 'MAX_PACKAGE_BYTES', 64 * 1024), \
             patch.object(pkg_service, 'MAX_UNCOMPRESSED_BYTES', 512 * 1024):
            pkg_path = self.root / 'compressible.otdataset'
            _, manifest = self.exporter.export_package_to_file('source', pkg_path)
            self.assertLess(pkg_path.stat().st_size, 64 * 1024)
            self.assertGreater(sum(i['size_bytes'] for i in manifest['attachments']), 256 * 1024)
            report = self.importer.preflight(pkg_path)
            self.assertTrue(report['can_import'])

        # Uncompressed limit exceeded on export removes partial file and returns 413 with dynamic message.
        with patch.object(pkg_service, 'MAX_PACKAGE_BYTES', 64 * 1024), \
             patch.object(pkg_service, 'MAX_UNCOMPRESSED_BYTES', 128 * 1024):
            too_big = self.root / 'too-big-uncompressed.otdataset'
            with self.assertRaises(DatasetPackageError) as caught:
                self.exporter.export_package_to_file('source', too_big)
            self.assertEqual(413, caught.exception.status)
            self.assertEqual('package_too_large', caught.exception.code)
            self.assertFalse(too_big.exists())

        # Incompressible payload exceeding compressed MAX_PACKAGE_BYTES fails on export & HTTP upload.
        (self.src_assets / 'source' / 'spatial_frames' / 'large.dxf').write_bytes(os.urandom(128 * 1024))
        with patch.object(pkg_service, 'MAX_PACKAGE_BYTES', 64 * 1024), \
             patch.object(pkg_service, 'MAX_UNCOMPRESSED_BYTES', 512 * 1024):
            too_big_zip = self.root / 'too-big-zip.otdataset'
            with self.assertRaises(DatasetPackageError) as caught:
                self.exporter.export_package_to_file('source', too_big_zip)
            self.assertEqual(413, caught.exception.status)
            self.assertFalse(too_big_zip.exists())

            app = Flask(__name__)
            register_dataset_package_routes(app, self.target, asset_root=self.dst_assets)
            client = app.test_client()
            resp = client.post(
                '/api/v2/ontology/dataset-packages/preflight',
                data={'file': (io.BytesIO(b'X' * (70 * 1024)), 'huge.otdataset')},
                content_type='multipart/form-data',
            )
            self.assertEqual(413, resp.status_code)
            self.assertEqual('package_too_large', resp.get_json()['error'])

    def test_streaming_http_export_sets_content_length_and_cleans_temp_file(self):
        app = Flask(__name__)
        svc = register_dataset_package_routes(app, self.source, asset_root=self.src_assets)
        svc.frontend_root = str(self.root / 'frontend')
        client = app.test_client()
        created_paths = []
        real_mkstemp = tempfile.mkstemp

        def track_mkstemp(*args, **kwargs):
            fd, path = real_mkstemp(*args, **kwargs)
            created_paths.append(Path(path))
            return fd, path

        with patch('dataset_package.api.tempfile.mkstemp', side_effect=track_mkstemp):
            response = client.get('/api/v2/ontology/datasets/source/package')
            self.assertEqual(200, response.status_code)
            body = response.get_data()
            self.assertEqual(str(len(body)), response.headers.get('Content-Length'))
            response.close()
        self.assertTrue(created_paths)
        for path in created_paths:
            self.assertFalse(path.exists(), f'temp file leaked: {path}')

    def test_new_copy_import_preflights_only_once(self):
        with patch.object(self.importer, '_preflight', wraps=self.importer._preflight) as spy:
            self.importer.import_delivery(self.package, 'SinglePreflightCopy')
        self.assertEqual(1, spy.call_count)
