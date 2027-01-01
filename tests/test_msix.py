import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path, PureWindowsPath
import unittest
from unittest.mock import patch
import xml.etree.ElementTree as ET
import zipfile

from tools.build.build_msix import manifest, package_version, stage_package, find_makeappx, NS
from pdfeditor.meta import APP_VERSION


class MsixTests(unittest.TestCase):
    def test_reader_and_editor_are_distinct_launch_entries_with_fixed_workspace(self):
        from tools.build.build_msix import UAP10
        root = ET.fromstring(manifest(APP_VERSION, 'Example.sPDF', 'CN=Example', 'Example'))
        apps = root.findall('{'+NS+'}Applications/{'+NS+'}Application')
        self.assertEqual([app.get('Id') for app in apps], ['sPDF', 'LeafletEditor'])
        self.assertEqual([app.get('{'+UAP10+'}Parameters') for app in apps],
                         ['--workspace reader', '--workspace editor'])
        self.assertTrue(all(app.get('Executable') == r'app\Leaflet.exe' for app in apps))
        self.assertIsNone(apps[1].find('{'+NS+'}Extensions'))

    def test_file_types_have_distinct_logos(self):
        from tools.build.build_msix import COM, DESKTOP2, DESKTOP5, DESKTOP7, PDF_THUMBNAIL_CLSID, UAP
        root = ET.fromstring(manifest(APP_VERSION, 'Example.sPDF', 'CN=Example', 'Example'))
        associations = root.findall('.//{' + UAP + '}FileTypeAssociation')
        found = {}
        for association in associations:
            extension = association.find('.//{' + UAP + '}FileType').text
            found[extension] = association.find('{' + UAP + '}Logo').text
            self.assertEqual(association.find('{' + DESKTOP7 + '}Logo').text,
                             str(PureWindowsPath(found[extension]).with_suffix('.ico')))
            handler = association.find('{' + DESKTOP2 + '}ThumbnailHandler')
            self.assertEqual(association.get('{' + DESKTOP5 + '}ThumbnailTypeOverlay'),
                             found[extension].replace('Logo', 'Overlay'))
            if extension in ('.pdf', '.ai'):
                self.assertEqual(handler.get('Clsid'), PDF_THUMBNAIL_CLSID)
            else:
                self.assertIsNone(handler)
        thumbnail_class = root.find('.//{' + COM + '}Class')
        self.assertEqual(thumbnail_class.get('Id'), PDF_THUMBNAIL_CLSID)
        self.assertEqual(thumbnail_class.get('Path'), r'app\_internal\native\leaflet_pdf_thumbnail.dll')
        self.assertEqual(found, {'.pdf': r'Assets\PdfLogo.png',
                                 '.ai': r'Assets\AiLogo.png',
                                 '.eps': r'Assets\EpsLogo.png',
                                 '.hwp': r'Assets\HwpLogo.png',
                                 '.hwpx': r'Assets\HwpxLogo.png',
                                 '.epub': r'Assets\EpubLogo.png'})

    def test_manifest_identity_is_escaped_and_preserves_version(self):
        root=ET.fromstring(manifest(APP_VERSION,'Example.sPDF','CN=Example & Co','Example & Co'))
        identity=root.find('{'+NS+'}Identity')
        self.assertEqual(identity.get('Publisher'),'CN=Example & Co')
        self.assertEqual(identity.get('Version'),APP_VERSION+'.0')
        self.assertEqual(identity.get('ProcessorArchitecture'),'x64')
        for bad in ('1.2','1.2.3.4','1.2.65536'):
            with self.assertRaises(ValueError):
                package_version(bad)

    def make_source(self, root):
        source=root/'dist'
        for path in ('Leaflet.exe','leaflet-editor.exe','mupdfcpp64.dll',
                     'ocr/leaflet-ocr.exe','ocr/onnxruntime.dll',
                     '_internal/native/spdf_d2d_renderer.dll',
                     '_internal/native/leaflet_pdf_thumbnail.dll',
                     '_internal/LICENSE','_internal/LICENSES.md','_internal/SOURCE_CODE.md'):
            file=source/path
            file.parent.mkdir(parents=True,exist_ok=True)
            file.write_bytes(b'fixture')
        inventory=source/'_internal/third-party/build-environment.json'
        inventory.parent.mkdir(parents=True)
        inventory.write_text(json.dumps({'app_version':APP_VERSION,'architecture':'AMD64'}))
        return source

    def stage(self, source, target):
        return stage_package(source,target,version=APP_VERSION,name='Example.sPDF',
            publisher='CN=Example',display_name='Example',icon=Path('assets/spdf.ico'))

    def test_staging_preserves_workers_and_rejects_stale_build_and_overwrite(self):
        with tempfile.TemporaryDirectory() as tmp:
            root=Path(tmp)
            source=self.make_source(root)
            target=self.stage(source,root/'package')
            self.assertTrue((target/'app/ocr/leaflet-ocr.exe').is_file())
            self.assertTrue((target/'app/_internal/native/spdf_d2d_renderer.dll').is_file())
            self.assertTrue((target/'app/_internal/native/leaflet_pdf_thumbnail.dll').is_file())
            self.assertTrue((target/'Assets/Square150x150Logo.png').is_file())
            from PIL import Image
            with Image.open(target/'Assets/PdfLogo.png') as logo:
                self.assertEqual(logo.size, (96, 96))
            self.assertTrue((target/'Assets/HwpLogo.png').is_file())
            self.assertTrue((target/'Assets/HwpxLogo.png').is_file())
            self.assertTrue((target/'Assets/EpubLogo.png').is_file())
            colors = set()
            for suffix in ('Pdf', 'Ai', 'Eps', 'Hwp', 'Hwpx', 'Epub'):
                with Image.open(target/'Assets'/(suffix+'Overlay.png')) as icon:
                    colors.add(icon.getpixel((128, 28)))
            self.assertEqual(len(colors), 6)
            with self.assertRaises(FileExistsError):
                self.stage(source,target)
            inventory=source/'_internal/third-party/build-environment.json'
            inventory.write_text(json.dumps({'app_version':'0.0.0'}))
            with self.assertRaisesRegex(ValueError,'different version'):
                self.stage(source,root/'stale')
            self.assertFalse((root/'stale').exists())

    @unittest.skipUnless(sys.platform=='win32','Windows SDK integration')
    def test_windows_sdk_accepts_manifest_and_package(self):
        try:
            tool=find_makeappx()
        except FileNotFoundError:
            self.skipTest('Windows SDK unavailable')
        with tempfile.TemporaryDirectory() as tmp:
            root=Path(tmp)
            source=self.make_source(root)
            shutil.copyfile(sys.executable,source/'Leaflet.exe')
            shutil.copyfile(sys.executable,source/'ocr/leaflet-ocr.exe')
            target=self.stage(source,root/'package')
            from tools.build.build_msix import index_icons
            from PIL import Image
            index_icons(target, tool)
            self.assertGreater((target/'resources.pri').stat().st_size, 0)
            for style in ('unplated', 'lightunplated'):
                for size in (16, 24, 32, 48, 256):
                    with Image.open(target/'Assets'/f'Square44x44Logo.targetsize-{size}_altform-{style}.png') as icon:
                        self.assertEqual(icon.size, (size, size))
                        self.assertLess(icon.getpixel((0, 0))[3], 10)
            output=root/'fixture.msix'
            result=subprocess.run([tool,'pack','/d',str(target),'/p',str(output),'/no'],
                capture_output=True,text=True,timeout=60)
            self.assertEqual(result.returncode,0,result.stdout+result.stderr)
            with zipfile.ZipFile(output) as archive:
                self.assertIn('AppxManifest.xml',archive.namelist())
                self.assertIn('app/ocr/leaflet-ocr.exe',archive.namelist())
                self.assertEqual(archive.read('Assets/PdfLogo.ico'),
                                 Path('assets/spdf_doc.ico').read_bytes())

    def test_packaged_identity_does_not_set_legacy_app_id(self):
        from pdfeditor.windows_integration import set_current_process_app_id
        with patch('pdfeditor.paths.is_packaged',return_value=True):
            self.assertFalse(set_current_process_app_id())

    def test_installers_and_sources_share_one_release(self):
        workflow=Path('.github/workflows/release.yml').read_text(encoding='utf-8')
        normal=workflow.split('- name: Publish GitHub release',1)[1]
        self.assertIn('gh release upload $tag $installer $latestInstaller $releaseFiles --clobber',normal)
        self.assertNotIn('$legacyInstaller',normal)
        self.assertNotIn('$compatInstaller',normal)
        self.assertNotIn('$dependencySources',normal)
        self.assertIn('Leaflet_Release_Files_$version.zip',normal)
        self.assertNotIn('sources-v$version',workflow)
        self.assertNotIn('--prerelease',workflow)


if __name__=='__main__':
    unittest.main()
