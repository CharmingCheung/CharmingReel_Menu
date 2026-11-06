"""Build independently versioned DVD/HDMV/BD-J native menu components."""
import argparse
import json
from pathlib import Path
import subprocess
import sys
from runtime_common import ROOT
from native_sources import archive_name


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    for name in ('ndk','boot-jdk','work-dir','cache-dir'):
        parser.add_argument('--'+name,type=Path,required=True)
    parser.add_argument('--abi',choices=('arm64-v8a','armeabi-v7a'),required=True)
    args=parser.parse_args()
    work=args.work_dir.resolve()
    work.mkdir(parents=True,exist_ok=True)
    common=['--abi',args.abi,'--ndk',args.ndk.resolve()]
    def run(script,*arguments):
        subprocess.run([sys.executable,str(ROOT/'scripts'/script),*[str(x) for x in arguments]],check=True)
    run('build_dependencies.py',*common,'--work-dir',work/'dependencies','--cache-dir',args.cache_dir)
    run('build_dvd_menu.py',*common,'--work-dir',work/'dvd','--cache-dir',args.cache_dir)
    run('check_dvd_menu.py',*common,'--work-dir',work/'dvd')
    lock=json.loads((ROOT/'scripts/native/sources.lock.json').read_text())
    archive=args.cache_dir/archive_name('libbluray',lock['sources']['libbluray'])
    run('build_bdj_disc.py',*common,'--boot-jdk',args.boot_jdk,'--dependencies-dir',work/'dependencies',
        '--work-dir',work/'disc','--archive',archive)
    run('check_bdj_pg_dispatch.py',*common,'--work-dir',work/'disc',
        '--dependencies-dir',work/'dependencies','--output',work/'pg-regression')
    run('build_bdj_probe.py',*common,'--javac',args.boot_jdk/'bin/javac','--android-host',
        '--disc-prefix',work/'disc/prefix','--disc-provenance',work/'disc/provenance.json',
        '--dvd-prefix',work/'dvd/prefix','--dvd-provenance',work/'dvd/provenance.json','--output',work/'bridge')

if __name__=='__main__': main()
