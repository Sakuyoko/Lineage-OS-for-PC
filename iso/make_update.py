#!/usr/bin/env python3
"""Build the update and patch packages an installed system applies from the "System updates" app.

  make_update.py update OUT.tar --system SYSTEM_IMG --flavor gapps|microg|none [--kernel BZIMAGE]
                 [--version VERSION]
  make_update.py patch OUT.tar --name NAME --description TEXT --base SYSTEM_IMG
                 [--file PATH ...] [--remove PATH ...] [--kernel BZIMAGE] [--initrd] [--version VERSION]

A package is one tar: manifest.json, manifest.sig (RSA-SHA256 of manifest.json with the builder's Secure
Boot key) and the files the manifest lists (docs/UPDATES.md has the format).

update: the signed kernel, a fresh initrd (pc-init from this tree) and the system image zstd-compressed.
patch: the files given by --file, paths relative to out/target/product/pc_x86_64 (system/vendor/bin/hw/x,
for example), packed in an ext4 overlay image; --kernel adds the signed kernel and the modules the build
installed (system/vendor/lib/modules); --initrd adds a fresh initrd. --base is the system image the patch
is made for: its fingerprint is the only one the patch applies to.
"""
import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
from datetime import datetime
from pathlib import Path

HERE = Path(__file__).resolve().parent
TOP = HERE.parents[3]
PRODUCT = TOP / 'out/target/product/pc_x86_64'
sys.path.insert(0, str(HERE))
from build_iso import build_initrd, is_android_sparse, sign  # noqa: E402
sys.path.insert(0, str(HERE.parent / 'secureboot'))
from secureboot import find_keys_dir, require_keys  # noqa: E402

FORMAT = 1
CHUNK = 1 << 20
SIGNING_KEY = 'pc-secureboot.key'
MODULES = 'system/vendor/lib/modules'
OVERLAY_SLACK = 8 << 20
# The installers up to 20261201 refuse an image whose size is an exact multiple of their decoder's
# output buffer (pc-installd's unzstd.c, fixed in PcInstaller df48a0d) as a damaged package. They stay
# in use until everyone has updated: no package may carry such an image.
INSTALLER_BUFFER = 256 << 10
FS_BLOCK = 4 << 10


def describe(path):
    """Size and sha256 of a file."""
    digest = hashlib.sha256()
    with open(path, 'rb') as f:
        for block in iter(lambda: f.read(CHUNK), b''):
            digest.update(block)
    return {'size': path.stat().st_size, 'sha256': digest.hexdigest()}


def read_props(image):
    """The image's /system/build.prop, read without mounting it."""
    out = subprocess.run(['debugfs', '-R', 'cat /system/build.prop', str(image)], capture_output=True,
                         text=True).stdout
    return dict(line.split('=', 1) for line in out.splitlines() if '=' in line and not line.startswith('#'))


def read_build(image):
    """What tells this build apart (ro.system.build.date.utc), and its fingerprint for display: the
    fingerprint is the same for every build of a tree."""
    props = read_props(image)
    build = props.get('ro.system.build.date.utc', '')
    if not build:
        raise SystemExit(f'no ro.system.build.date.utc in {image}')
    return {'build': build, 'fingerprint': props.get('ro.system.build.fingerprint', '')}


def require_raw(image):
    if not image.exists():
        raise SystemExit(f'missing {image}')
    if is_android_sparse(image):
        raise SystemExit(f'{image} is an Android sparse image; pc-init needs a raw one')


# ---- members ------------------------------------------------------------------------------------

def add_kernel(keys, kernel, work):
    if not kernel.exists():
        raise SystemExit(f'missing {kernel}')
    sign(keys, kernel, work / 'kernel')
    return {'name': 'kernel', 'role': 'kernel', **describe(work / 'kernel')}


def add_initrd(work):
    scratch = work / 'initrd-work'
    scratch.mkdir()
    build_initrd(work / 'initrd.img', scratch)
    shutil.rmtree(scratch)
    return {'name': 'initrd.img', 'role': 'initrd', **describe(work / 'initrd.img')}


def require_installable_size(image):
    size = image.stat().st_size
    if size % INSTALLER_BUFFER:
        return
    raise SystemExit(f'{image} is {size} bytes, an exact multiple of {INSTALLER_BUFFER >> 10} KiB: the installed '
                     f'systems would refuse the package. Grow the image by one block first '
                     f'(truncate -s +{FS_BLOCK >> 10}K IMG && resize2fs IMG) and make the ISO from it too.')


def add_compressed(image, name, role, work):
    require_installable_size(image)
    packed = work / name
    subprocess.run(['zstd', '-q', '-f', '-T0', '-10', '--long=27', '-o', str(packed), str(image)], check=True)
    image_info = describe(image)
    return {'name': name, 'role': role, **describe(packed),
            'image_size': image_info['size'], 'image_sha256': image_info['sha256']}


def stage_files(paths, stage):
    for rel in paths:
        src = PRODUCT / rel
        if not src.exists():
            raise SystemExit(f'missing {src}')
        dest = stage / rel
        dest.parent.mkdir(parents=True, exist_ok=True)
        if src.is_dir():
            shutil.copytree(src, dest, symlinks=True, dirs_exist_ok=True)
        else:
            shutil.copy2(src, dest, follow_symlinks=False)


def tree_bytes(root):
    return sum(p.stat().st_size for p in root.rglob('*') if p.is_file() and not p.is_symlink())


# A file the base image lacks gets the label /system's files have.
DEFAULT_LABEL = 'u:object_r:system_file:s0'
LABEL_LINE = re.compile(r'^security\.selinux \(\d+\) = "([^"\\]*)')


def read_labels(image, entries):
    """Each entry's SELinux label in image (None when it is not there), with one debugfs run."""
    commands = ''.join(f'ea_get "{entry}" security.selinux\n' for entry in entries)
    out = subprocess.run(['debugfs', '-f', '-', str(image)], input=commands, capture_output=True, text=True).stdout
    labels, current = {}, None
    for line in out.splitlines():
        if line.startswith('debugfs: ea_get '):
            current = line.split('"')[1]
            labels[current] = None
        elif current and (match := LABEL_LINE.match(line)):
            labels[current] = match.group(1)
    return labels


# A file the base image lacks belongs to root and keeps the mode it was built with.
STAT_COMMAND = 'debugfs: stat '
STAT_MODE = re.compile(r'Type: (\w+).*?Mode:\s+(\d+)')
STAT_OWNER = re.compile(r'User:\s+(\d+)\s+Group:\s+(\d+)')
TYPE_BITS = {'regular': 0o100000, 'directory': 0o040000, 'symlink': 0o120000, 'character': 0o020000}


def read_stats(image, entries):
    """Each entry's {'uid', 'gid', 'mode'} in image (empty when it is not there), with one debugfs run."""
    commands = ''.join(f'stat "{entry}"\n' for entry in entries)
    out = subprocess.run(['debugfs', '-f', '-', str(image)], input=commands, capture_output=True, text=True).stdout
    stats, current = {}, None
    for line in out.splitlines():
        if line.startswith(STAT_COMMAND):
            current = line.split('"')[1]
            stats[current] = {}
        elif current and (mode := STAT_MODE.search(line)):
            stats[current]['mode'] = oct(TYPE_BITS[mode.group(1)] | int(mode.group(2), 8)).replace('0o', '0')
        elif current and (owner := STAT_OWNER.search(line)):
            stats[current].update(uid=owner.group(1), gid=owner.group(2))
    return stats


def own_overlay(image, stage, base):
    """Gives every file and folder of the overlay the owner and mode it has in the base system: mke2fs -d
    copies those of the files on the build machine, which belong to the builder."""
    entries = ['/'] + [f'/{path.relative_to(stage)}' for path in sorted(stage.rglob('*'))]
    stats = read_stats(base, entries)
    commands = ''.join(f'set_inode_field "{entry}" {field} {value}\n' for entry in entries
                       for field, value in {'uid': 0, 'gid': 0, **stats.get(entry, {})}.items())
    subprocess.run(['debugfs', '-w', '-f', '-', str(image)], input=commands, capture_output=True, text=True,
                   check=True)


def label_overlay(image, stage, base):
    """Gives every file and folder of the overlay the label it has in the base system, as the build would.
    Without labels a patch's files read as unlabeled, which only works while SELinux is permissive."""
    entries = ['/'] + [f'/{path.relative_to(stage)}' for path in sorted(stage.rglob('*'))]
    labels = read_labels(base, entries)
    commands = ''.join(f'ea_set "{entry}" security.selinux "{labels.get(entry) or DEFAULT_LABEL}"\n'
                       for entry in entries)
    subprocess.run(['debugfs', '-w', '-f', '-', str(image)], input=commands, capture_output=True, text=True,
                   check=True)


def grow_past_installer_buffer(image):
    """mke2fs picks the final size (a small file system gets 1 KiB blocks): checked after it."""
    size = image.stat().st_size
    if size % INSTALLER_BUFFER:
        return
    os.truncate(image, size + FS_BLOCK)
    subprocess.run(['resize2fs', str(image)], capture_output=True, check=True)


def require_in_base(base, removed):
    stats = read_stats(base, [f'/{rel}' for rel in removed])
    missing = [rel for rel in removed if not stats.get(f'/{rel}')]
    if missing:
        raise SystemExit(f'not in {base}: {", ".join(missing)}')


def whiteout_overlay(image, removed):
    """overlayfs whiteouts: a character device 0/0 in the overlay hides the base's file or folder."""
    # debugfs's mknod takes a name in the current folder, not a path.
    commands = ''.join(f'cd "/{Path(rel).parent}"\nmknod "{Path(rel).name}" c 0 0\n' for rel in removed)
    subprocess.run(['debugfs', '-w', '-f', '-', str(image)], input=commands, capture_output=True, text=True,
                   check=True)
    stats = read_stats(image, [f'/{rel}' for rel in removed])
    missing = [rel for rel in removed if not stats.get(f'/{rel}', {}).get('mode', '').startswith('020')]
    if missing:
        raise SystemExit(f'no whiteout written for {", ".join(missing)}')


def add_overlay(paths, base, work, removed=()):
    """The files as an ext4 image whose root mirrors the Android root (system/...), labeled like base,
    with a whiteout for each path removed. The folders that hold a whiteout are staged, so they get the
    base's owner, mode and label like the others."""
    require_in_base(base, removed)
    stage = work / 'overlay'
    stage.mkdir()
    stage_files(paths, stage)
    for rel in removed:
        (stage / rel).parent.mkdir(parents=True, exist_ok=True)
    image = work / 'overlay.img'
    # ext4 metadata (inode tables, block bitmaps) grows with the content: a tenth more, plus some room.
    size_kib = (tree_bytes(stage) * 11 // 10 + OVERLAY_SLACK) >> 10
    subprocess.run(['mke2fs', '-q', '-t', 'ext4', '-O', '^has_journal', '-L', 'pc-patch', '-d', str(stage),
                    str(image), f'{size_kib}K'], check=True)
    grow_past_installer_buffer(image)
    own_overlay(image, stage, base)
    label_overlay(image, stage, base)
    whiteout_overlay(image, removed)
    shutil.rmtree(stage)
    return add_compressed(image, 'overlay.img.zst', 'overlay', work)


# ---- the package --------------------------------------------------------------------------------

def sign_manifest(manifest_bytes, work):
    key = find_keys_dir(os.environ, TOP) / SIGNING_KEY
    (work / 'manifest.json').write_bytes(manifest_bytes)
    subprocess.run(['openssl', 'dgst', '-sha256', '-sign', str(key), '-out', str(work / 'manifest.sig'),
                    str(work / 'manifest.json')], check=True)


def write_package(out, manifest, work):
    manifest_bytes = (json.dumps(manifest, indent=2) + '\n').encode()
    sign_manifest(manifest_bytes, work)
    tmp = out.with_name(out.name + '.tmp')
    with tarfile.open(tmp, 'w', format=tarfile.USTAR_FORMAT) as tar:
        for name in ['manifest.json', 'manifest.sig'] + [f['name'] for f in manifest['files']]:
            info = tar.gettarinfo(str(work / name), arcname=name)
            info.uid = info.gid = 0
            info.uname = info.gname = ''
            info.mode = 0o644
            with open(work / name, 'rb') as f:
                tar.addfile(info, f)
    tmp.rename(out)
    print(f'{out}: {manifest["type"]} {manifest["version"]}, {out.stat().st_size >> 20} MiB')


def build_update(a, keys, work):
    require_raw(a.system)
    files = [add_kernel(keys, a.kernel, work), add_initrd(work),
             add_compressed(a.system, 'system.img.zst', 'system', work)]
    return {'format': FORMAT, 'type': 'update', 'version': a.version, 'name': '', 'description': '',
            'flavor': a.flavor, **read_build(a.system), 'files': files}


def build_patch(a, keys, work):
    require_raw(a.base)
    paths = list(a.file) + ([MODULES] if a.kernel else [])
    files = ([add_overlay(paths, a.base, work, a.remove)] if paths or a.remove else []) + \
        ([add_kernel(keys, a.kernel, work)] if a.kernel else []) + \
        ([add_initrd(work)] if a.initrd else [])
    if not files:
        raise SystemExit('a patch needs --file, --remove, --kernel or --initrd')
    return {'format': FORMAT, 'type': 'patch', 'version': a.version, 'name': a.name,
            'description': a.description, 'flavor': '', **read_build(a.base), 'files': files}


BUILDERS = {'update': build_update, 'patch': build_patch}


def parse_args():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest='kind', required=True)
    stamp = datetime.now().strftime('%Y%m%d-%H%M')
    update = sub.add_parser('update')
    update.add_argument('out', type=Path)
    update.add_argument('--system', type=Path, required=True)
    update.add_argument('--flavor', choices=['gapps', 'microg', 'none'], required=True)
    update.add_argument('--kernel', type=Path, default=TOP / 'out/kernel-pc/arch/x86/boot/bzImage')
    update.add_argument('--version', default=stamp)
    patch = sub.add_parser('patch')
    patch.add_argument('out', type=Path)
    patch.add_argument('--name', required=True)
    patch.add_argument('--description', required=True)
    patch.add_argument('--base', type=Path, required=True)
    patch.add_argument('--file', action='append', default=[])
    patch.add_argument('--remove', action='append', default=[])
    patch.add_argument('--kernel', type=Path, nargs='?', const=TOP / 'out/kernel-pc/arch/x86/boot/bzImage')
    patch.add_argument('--initrd', action='store_true')
    patch.add_argument('--version', default=stamp)
    a = ap.parse_args()
    if a.kind == 'patch' and not all(c.isalnum() and c.islower() or c.isdigit() or c == '-' for c in a.name):
        raise SystemExit('--name: lowercase letters, digits and -')
    return a


def main():
    a = parse_args()
    keys = require_keys(os.environ, TOP)
    a.out.parent.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix='pc-package-', dir=a.out.parent))
    try:
        write_package(a.out, BUILDERS[a.kind](a, keys, work), work)
    finally:
        shutil.rmtree(work)


if __name__ == '__main__':
    main()
