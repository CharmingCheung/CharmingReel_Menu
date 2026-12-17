"""Menu packaging regressions; static fixtures do not imply runtime acceptance."""
import argparse
from pathlib import Path
import tempfile
import unittest
import zipfile
from package_bdj_runtime import DEVELOPMENT_FILES, write_bundle
from check_disc_menu_apk import inspect_bundle
from build_bdj_disc import patch_bdj_jvm_options


class PackagingChecks(unittest.TestCase):
    def test_development_data_is_removed_but_runtime_and_licenses_survive(self):
        with tempfile.TemporaryDirectory() as directory:
            root=Path(directory)
            (root/'ndk/toolchains/llvm/prebuilt/host').mkdir(parents=True)
            args=argparse.Namespace(ndk=root/'ndk',output=root/'assets',abi='arm64-v8a')
            payload={'jre/lib/modules':b'modules','jre/legal/java.base/LICENSE':b'license',
                     **{name:b'development' for name in DEVELOPMENT_FILES}}
            write_bundle(payload,args)
            with zipfile.ZipFile(args.output/'bdj/arm64-v8a/runtime.zip') as archive:
                self.assertFalse(DEVELOPMENT_FILES & set(archive.namelist()))
                self.assertEqual(b'modules',archive.read('jre/lib/modules'))
                self.assertEqual(b'license',archive.read('jre/legal/java.base/LICENSE'))
    def test_corrupt_or_wrong_abi_bundle_is_rejected(self):
        manifest={'schema':1,'abi':'arm64-v8a','status':'experimental-bundled','archive_sha256':'invalid'}
        with self.assertRaisesRegex(ValueError,'checksum'):inspect_bundle(manifest,b'bad','arm64-v8a')
        with self.assertRaisesRegex(ValueError,'ABI'):inspect_bundle(manifest,b'','armeabi-v7a')
    def test_bdj_jvm_option_patch_adds_tmpdir_and_c1_jit_flags(self):
        with tempfile.TemporaryDirectory() as directory:
            bdj = Path(directory) / 'bdj.c'
            bdj.write_text(
                '    option[n++].optionString = str_dup   ("-Djava.awt.headless=false");\n'
                '    if (getenv("BDJ_JVM_DISABLE_JIT")) {\n'
                '        BD_DEBUG(DBG_CRIT | DBG_BDJ, "Disabling BD-J JIT\\n");\n'
                '        option[n++].optionString = str_dup("-Xint");\n'
                '    }\n'
            )
            patch_bdj_jvm_options(bdj)
            patched = bdj.read_text()
            self.assertIn('-Djava.io.tmpdir=%s', patched)
            self.assertIn('else if (getenv("BDJ_JVM_C1_ONLY"))', patched)
            self.assertIn('-XX:TieredStopAtLevel=1', patched)
            self.assertIn('-XX:ReservedCodeCacheSize=32m', patched)
            self.assertIn('-XX:CICompilerCount=2', patched)

if __name__=='__main__':unittest.main()
