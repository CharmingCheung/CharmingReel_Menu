"""Build only FreeType and UDF for menus; never compile mpv, FFmpeg or a JVM."""
import argparse
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import urllib.request
from runtime_common import ROOT, ABIS, digest, extract
from native_sources import archive_url, archive_name


def download(name, spec, cache):
    cache.mkdir(parents=True, exist_ok=True)
    target = cache / archive_name(name, spec)
    if not target.exists():
        temporary = target.with_suffix('.download')
        with urllib.request.urlopen(archive_url(spec), timeout=60) as response, temporary.open('wb') as out:
            shutil.copyfileobj(response, out)
        if digest(temporary) != spec['sha256']:
            raise ValueError('Source checksum mismatch: '+name)
        temporary.replace(target)
    if digest(target) != spec['sha256']:
        raise ValueError('Source checksum mismatch: '+name)
    return target


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('work-dir','cache-dir','ndk'):
        parser.add_argument('--'+name, type=Path, required=True)
    parser.add_argument('--abi', choices=ABIS, required=True)
    args = parser.parse_args()
    work = args.work_dir.resolve()
    if work.exists(): raise ValueError('Use a fresh dependency work directory')
    ndk = args.ndk.resolve()
    if 'Pkg.Revision = 27.2.12479018' not in (ndk/'source.properties').read_text():
        raise ValueError('Expected NDK r27c')
    work.mkdir(parents=True)
    lock = ROOT/'scripts/native/sources.lock.json'
    sources = json.loads(lock.read_text())['sources']
    archives = {name:download(name,spec,args.cache_dir) for name,spec in sources.items()}
    prefix = work/'prefix'
    tools = ndk/'toolchains/llvm/prebuilt/linux-x86_64/bin'
    triple = ABIS[args.abi][0]
    target = 'arm-linux-androideabi' if args.abi == 'armeabi-v7a' else triple
    env = dict(os.environ, CC=str(tools/f'{triple}24-clang'), AR=str(tools/'llvm-ar'),
               RANLIB=str(tools/'llvm-ranlib'), STRIP=str(tools/'llvm-strip'),
               CFLAGS='-fPIC -O2', LDFLAGS='-Wl,-z,max-page-size=16384')
    udf = work/'udf'; extract(archives['libudfread'], udf)
    p=udf/'Makefile.in'
    body,count=re.subn(r'-version-info\s+[^\s]+','-avoid-version',p.read_text())
    if count != 1: raise ValueError('Unexpected UDF SONAME contract')
    p.write_text(body)
    subprocess.run(['bash','configure','--host='+target,'--prefix='+str(prefix),
                    '--enable-shared','--disable-static'],cwd=udf,env=env,check=True)
    subprocess.run(['make','-j2'],cwd=udf,env=env,check=True)
    subprocess.run(['make','install'],cwd=udf,env=env,check=True)
    ft=work/'freetype';extract(archives['freetype2'],ft)
    dlg=work/'dlg';extract(archives['freetype-dlg'],dlg)
    # Match the locked source submodule layout without a floating git fetch.
    shutil.copytree(dlg,ft/'subprojects/dlg',dirs_exist_ok=True)
    subprocess.run(['cmake','-S',str(ft),'-B',str(work/'ft-build'),'-G','Ninja',
        '-DCMAKE_TOOLCHAIN_FILE='+str(ndk/'build/cmake/android.toolchain.cmake'),
        '-DANDROID_ABI='+args.abi,'-DANDROID_PLATFORM=android-24','-DCMAKE_BUILD_TYPE=Release',
        '-DCMAKE_INSTALL_PREFIX='+str(prefix),'-DCMAKE_INSTALL_LIBDIR=lib',
        '-DCMAKE_POSITION_INDEPENDENT_CODE=ON','-DBUILD_SHARED_LIBS=OFF',
        '-DFT_DISABLE_BZIP2=ON','-DFT_DISABLE_PNG=ON','-DFT_DISABLE_HARFBUZZ=ON',
        '-DFT_DISABLE_BROTLI=ON','-DFT_REQUIRE_ZLIB=ON'],check=True)
    subprocess.run(['cmake','--build',str(work/'ft-build'),'--parallel','2'],check=True)
    subprocess.run(['cmake','--install',str(work/'ft-build')],check=True)
    for source,files in ((udf,('COPYING',)),(ft,('LICENSE.TXT','docs/FTL.TXT','docs/GPLv2.TXT')),(dlg,('LICENSE',))):
        for name in files:
            dest=prefix/'share/licenses'/source.name/Path(name).name
            dest.parent.mkdir(parents=True,exist_ok=True)
            shutil.copy2(source/name,dest)
    manifest={'abi':args.abi,'ndk':'27.2.12479018','source_lock_sha256':digest(lock),
              'builder_sha256':digest(Path(__file__)),'sources':sources,
              'files':{p.relative_to(prefix).as_posix():digest(p) for p in prefix.rglob('*') if p.is_file()}}
    (work/'provenance.json').write_text(json.dumps(manifest,indent=2)+'\n')

if __name__ == '__main__': main()
