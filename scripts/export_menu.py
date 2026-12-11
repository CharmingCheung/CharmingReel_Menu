"""Package menus with a pinned JVM Release; no runtime compiler is available here."""
import argparse
import json
from pathlib import Path
import subprocess
import sys
import tarfile
from runtime_common import ROOT, digest
from release_dependency import fetch
from check_disc_menu_apk import inspect_bundle, verify_native


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    for name in ('ndk','work-dir','output'):
        parser.add_argument('--'+name,type=Path,required=True)
    parser.add_argument('--abi',choices=('arm64-v8a','armeabi-v7a'),required=True)
    parser.add_argument('--expected-tag',help='Require pinned bdj-runtime.lock.json tag to match this menu release tag')
    args=parser.parse_args()
    work=args.work_dir.resolve()
    lock=json.loads((ROOT/'dependencies/bdj-runtime.lock.json').read_text())
    if args.expected_tag and lock.get('tag') != args.expected_tag:
        raise ValueError(f"Menu tag {args.expected_tag} must match pinned bdj-runtime tag {lock.get('tag')}")
    fetch(lock,args.abi,work/'downloaded-runtime')
    runtime=work/'downloaded-runtime/runtime'
    record=json.loads((runtime/'provenance.json').read_text())
    spec=lock['abis'][args.abi]
    if (record.get('abi')!=args.abi or record.get('source_lock_sha256')!=spec['source_lock_sha256'] or
            record.get('builder_sha256')!=spec['builder_sha256']):
        raise ValueError('Pinned runtime provenance differs')
    assets=work/'assets'
    subprocess.run([sys.executable,str(ROOT/'scripts/package_bdj_runtime.py'),
        '--abi',args.abi,'--ndk',str(args.ndk.resolve()),'--runtime-image',str(runtime/'image'),
        '--runtime-provenance',str(runtime/'provenance.json'),'--disc-prefix',str(work/'disc/prefix'),
        '--disc-provenance',str(work/'disc/provenance.json'),'--bridge-dir',str(work/'bridge'),
        '--dvd-dir',str(work/'dvd'),'--dependencies-dir',str(work/'dependencies'),'--output',str(assets)],check=True)
    bundle=assets/'bdj'/args.abi
    manifest=json.loads((bundle/'manifest.json').read_text())
    payload=inspect_bundle(manifest,(bundle/'runtime.zip').read_bytes(),args.abi)
    verify_native(payload,args.ndk.resolve(),args.abi)
    args.output.mkdir(parents=True,exist_ok=True)
    name=f'menu-{args.abi}.tar.gz'
    with tarfile.open(args.output/name,'w:gz',dereference=True) as archive:
        archive.add(assets/'bdj',arcname='bdj')
    manifest_asset=f'bdj-{args.abi}-manifest.json'
    runtime_zip_asset=f'bdj-{args.abi}-runtime.zip'
    (args.output/manifest_asset).write_bytes((bundle/'manifest.json').read_bytes())
    runtime_zip_bytes_data=(bundle/'runtime.zip').read_bytes()
    (args.output/runtime_zip_asset).write_bytes(runtime_zip_bytes_data)
    commit=subprocess.check_output(['git','rev-parse','HEAD'],cwd=ROOT,text=True).strip()
    metadata={'schema':1,'component':'menu','abi':args.abi,'ndk':'27.2.12479018','api':24,'protocol':4,
        'source_commit':commit,'asset':name,'sha256':digest(args.output/name),
        'manifest_asset':manifest_asset,'manifest_sha256':digest(bundle/'manifest.json'),
        'runtime_zip_asset':runtime_zip_asset,'runtime_zip_sha256':digest(bundle/'runtime.zip'),
        'runtime_zip_bytes':len(runtime_zip_bytes_data),
        'runtime_dependency':lock,'source_lock_sha256':digest(ROOT/'scripts/native/sources.lock.json'),
        'platform_lock_sha256':digest(ROOT/'scripts/native/menu-platform.lock.json')}
    (args.output/f'menu-{args.abi}.json').write_text(json.dumps(metadata,indent=2)+'\n')
    print('Exported '+name+' + direct on-demand assets; real-device execution is separate evidence')

if __name__=='__main__': main()
