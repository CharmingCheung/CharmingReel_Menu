#!/usr/bin/env python3
"""Pin/download private native Releases. No floating versions or source-build fallback."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import tarfile
import tempfile

ABIS = ('arm64-v8a', 'armeabi-v7a')


def digest(path):
    with path.open('rb') as source:
        return hashlib.file_digest(source, 'sha256').hexdigest()


def gh(*args):
    env = dict(os.environ)
    if env.get('NATIVE_RELEASE_TOKEN'):
        env['GH_TOKEN'] = env['NATIVE_RELEASE_TOKEN']
    result = subprocess.run(['gh', *args], env=env, capture_output=True, text=True)
    if result.returncode:
        raise RuntimeError('GitHub Release access failed; check NATIVE_RELEASE_TOKEN, repository and published tag')
    return result.stdout


def validate(lock):
    if (lock.get('schema') != 1 or lock.get('component') not in ('bdj-runtime', 'menu') or
            not re.fullmatch(r'[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+', lock.get('repository', '')) or
            not re.fullmatch(r'v[0-9][A-Za-z0-9.+-]*', lock.get('tag', '')) or
            not re.fullmatch(r'[0-9a-f]{40}', lock.get('source_commit', '')) or
            set(lock.get('abis', {})) != set(ABIS)):
        raise ValueError('Incomplete native Release lock; pin a published version first')
    for abi, spec in lock['abis'].items():
        if spec.get('asset') != f"{lock['component']}-{abi}.tar.gz" or not re.fullmatch(r'[0-9a-f]{64}', spec.get('sha256', '')):
            raise ValueError('Invalid native Release asset or checksum')
        if spec.get('abi') != abi or spec.get('source_commit') != lock['source_commit']:
            raise ValueError('Native Release ABI/source mismatch')
        if spec.get('ndk') != '27.2.12479018' or spec.get('api') != 24:
            raise ValueError('Unsupported native toolchain contract')
        if spec.get('schema') != 1 or spec.get('component') != lock['component']:
            raise ValueError('Release descriptor schema/component mismatch')
        required_digests = ['source_lock_sha256']
        if lock['component'] == 'bdj-runtime':
            required_digests.append('builder_sha256')
        else:
            required_digests.append('platform_lock_sha256')
        for name in required_digests:
            if not re.fullmatch(r'[0-9a-f]{64}', spec.get(name, '')):
                raise ValueError('Missing source/platform/builder identity')
        if lock['component'] == 'menu':
            runtime = spec.get('runtime_dependency', {})
            if runtime.get('component') != 'bdj-runtime':
                raise ValueError('Menu requires a pinned JVM dependency')
            validate(runtime)
            if runtime.get('tag') != lock['tag']:
                raise ValueError('Menu and BD-J runtime must share the same release tag')
            if spec.get('protocol') != 4:
                raise ValueError('Unsupported menu transport protocol')
            for name in ('manifest_sha256', 'runtime_zip_sha256'):
                if not re.fullmatch(r'[0-9a-f]{64}', spec.get(name, '')):
                    raise ValueError('Missing pinned menu bundle digest')


def safe_extract(archive_path, output):
    """Release archives contain only directories/regular files, never links/devices."""
    with tarfile.open(archive_path, 'r:gz') as archive:
        members = archive.getmembers()
        if len(members) > 50000 or sum(m.size for m in members) > 8 * 1024**3:
            raise ValueError('Oversized native Release archive')
        seen = set()
        for member in members:
            name = member.name
            if (name in seen or name.startswith('/') or '\\' in name or
                    any(p in ('', '.', '..') for p in name.split('/')) or
                    not (member.isfile() or member.isdir())):
                raise ValueError('Unsafe native Release archive member')
            seen.add(name)
        archive.extractall(output, members=members, filter='data')


def fetch(lock, abi, output):
    validate(lock)
    if output.exists():
        raise ValueError('Use a fresh dependency destination; existing files are preserved')
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=output.parent) as directory:
        stage = Path(directory)
        spec = lock['abis'][abi]
        gh('release', 'download', lock['tag'], '--repo', lock['repository'], '--pattern', spec['asset'], '--dir', str(stage))
        archive = stage/spec['asset']
        if digest(archive) != spec['sha256']:
            raise ValueError('Native Release archive checksum mismatch')
        unpacked = stage/'unpacked'
        unpacked.mkdir()
        safe_extract(archive, unpacked)
        if lock['component'] == 'menu':
            bundle = unpacked/'bdj'/abi
            if (digest(bundle/'manifest.json') != spec['manifest_sha256'] or
                    digest(bundle/'runtime.zip') != spec['runtime_zip_sha256']):
                raise ValueError('Menu bundle differs from dependency lock')
        unpacked.rename(output)
    print('Verified pinned '+lock['component']+' '+abi)


def pin(repository, tag, component, output):
    if not re.fullmatch(r'[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+', repository) or not re.fullmatch(r'v[0-9][A-Za-z0-9.+-]*', tag):
        raise ValueError('Expected repository owner/name and version tag')
    commit = json.loads(gh('api', f'repos/{repository}/commits/{tag}'))['sha']
    lock = {'schema':1, 'component':component, 'repository':repository, 'tag':tag, 'source_commit':commit, 'abis':{}}
    with tempfile.TemporaryDirectory() as directory:
        for abi in ABIS:
            name = f'{component}-{abi}.json'
            gh('release', 'download', tag, '--repo', repository, '--pattern', name, '--dir', directory)
            lock['abis'][abi] = json.loads((Path(directory)/name).read_text())
    validate(lock)
    output.parent.mkdir(parents=True, exist_ok=True)
    temporary = output.with_suffix('.tmp')
    temporary.write_text(json.dumps(lock, indent=2)+'\n')
    temporary.replace(output)
    print('Pinned '+repository+' '+tag+'; review and commit the lock')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest='command', required=True)
    p = sub.add_parser('pin')
    p.add_argument('--repository', required=True)
    p.add_argument('--tag', required=True)
    p.add_argument('--component', choices=('bdj-runtime', 'menu'), required=True)
    p.add_argument('--output', type=Path, required=True)
    p = sub.add_parser('fetch')
    p.add_argument('--lock', type=Path, required=True)
    p.add_argument('--abi', choices=ABIS, required=True)
    p.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    if args.command == 'pin': pin(args.repository, args.tag, args.component, args.output)
    else: fetch(json.loads(args.lock.read_text()), args.abi, args.output)

if __name__ == '__main__': main()
