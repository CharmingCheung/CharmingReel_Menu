"""Dependency lock, tampering and archive traversal checks; no playback claims."""
import io
import json
from pathlib import Path
import tarfile
import tempfile
import unittest
from unittest.mock import patch
import release_dependency as rd


def lock():
    runtime={'schema':1,'component':'bdj-runtime','repository':'example/runtime','tag':'v1.0.0','source_commit':'a'*40,
        'abis':{abi:{'schema':1,'component':'bdj-runtime','abi':abi,'source_commit':'a'*40,'ndk':'27.2.12479018','api':24,
          'asset':f'bdj-runtime-{abi}.tar.gz','sha256':'b'*64,'source_lock_sha256':'e'*64,'builder_sha256':'f'*64} for abi in rd.ABIS}}
    return {'schema':1,'component':'menu','repository':'example/menu','tag':'v1.0.0','source_commit':'a'*40,
        'abis':{abi:{'schema':1,'component':'menu','abi':abi,'source_commit':'a'*40,'ndk':'27.2.12479018','api':24,'protocol':4,
          'asset':f'menu-{abi}.tar.gz','sha256':'b'*64,'manifest_sha256':'c'*64,'runtime_zip_sha256':'d'*64,
          'source_lock_sha256':'e'*64,'platform_lock_sha256':'f'*64,'runtime_dependency':runtime} for abi in rd.ABIS}}



class ReleaseChecks(unittest.TestCase):
    def test_exact_abi_version_protocol_and_digests(self):
        rd.validate(lock())
        independent_runtime = lock()
        for abi in rd.ABIS:
            independent_runtime['abis'][abi]['runtime_dependency']['tag'] = 'v0.9.9'
        rd.validate(independent_runtime)
        for change in ('tag','runtime_tag','commit','abi','protocol','checksum','path'):
            value=lock()
            if change=='tag': value['tag']='latest'
            if change=='runtime_tag': value['abis']['arm64-v8a']['runtime_dependency']['tag']='latest'
            if change=='commit': value['source_commit']='main'
            if change=='abi': del value['abis']['armeabi-v7a']
            if change=='protocol': value['abis']['arm64-v8a']['protocol']=5
            if change=='checksum': value['abis']['arm64-v8a']['sha256']=''
            if change=='path': value['abis']['arm64-v8a']['asset']='../../a.tar.gz'
            with self.subTest(change=change), self.assertRaises(ValueError): rd.validate(value)

    def test_archive_rejects_traversal_links_and_duplicates(self):
        for name,kind,duplicate in (('../escape',tarfile.REGTYPE,False),('/escape',tarfile.REGTYPE,False),
                                   ('link',tarfile.SYMTYPE,False),('a',tarfile.REGTYPE,True)):
            with tempfile.TemporaryDirectory() as directory:
                root=Path(directory); archive=root/'input.tar.gz'
                with tarfile.open(archive,'w:gz') as output:
                    info=tarfile.TarInfo(name); info.type=kind
                    if kind==tarfile.SYMTYPE: info.linkname='/tmp/escape'
                    output.addfile(info)
                    if duplicate: output.addfile(info)
                with self.assertRaises(ValueError): rd.safe_extract(archive,root/'out')
                self.assertFalse((root/'out').exists())

    def test_download_checks_before_atomic_install(self):
        with tempfile.TemporaryDirectory() as directory:
            root=Path(directory); value=lock(); abi='arm64-v8a'
            manifest=b'{}'; runtime=b'synthetic runtime'
            archive=root/'source.tar.gz'
            with tarfile.open(archive,'w:gz') as output:
                for name,data in (('manifest.json',manifest),('runtime.zip',runtime)):
                    info=tarfile.TarInfo(f'bdj/{abi}/{name}');info.size=len(data);output.addfile(info,io.BytesIO(data))
            import hashlib,shutil
            spec=value['abis'][abi];spec.update(sha256=rd.digest(archive),manifest_sha256=hashlib.sha256(manifest).hexdigest(),runtime_zip_sha256=hashlib.sha256(runtime).hexdigest())
            def download(*args): shutil.copy2(archive,Path(args[-1])/spec['asset'])
            with patch.object(rd,'gh',side_effect=download):
                rd.fetch(value,abi,root/'success')
                self.assertEqual(runtime,(root/f'success/bdj/{abi}/runtime.zip').read_bytes())
                spec['sha256']='f'*64
                with self.assertRaisesRegex(ValueError,'checksum'):rd.fetch(value,abi,root/'failed')
                self.assertFalse((root/'failed').exists())
                with self.assertRaisesRegex(ValueError,'fresh'):rd.fetch(value,abi,root/'success')

if __name__=='__main__':unittest.main()
