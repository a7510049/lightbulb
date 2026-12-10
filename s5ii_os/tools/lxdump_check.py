#!/usr/bin/env python3
"""Check and unpack the Linux image dump made by Lightbulb (RAW > DIAG > LINUX DUMP).

  python3 lxdump_check.py /media/card/DATA              check sizes and CRC-32 only
  python3 lxdump_check.py /media/card/DATA --out DIR    also unpack into a new folder DIR
  python3 lxdump_check.py --selftest

Unpacking writes, inside DIR:
  Image, linux_version.txt, kernel.config (only if the kernel has IKCONFIG),
  dtb.bin, rootfs1/ and rootfs2/ (needs unsquashfs with LZO), and usb_files.txt:
  the USB host files the SSD research needs, with SHA-256.

The dump is read-only data from your own camera; nothing in it is executed.
"""
import argparse, gzip, hashlib, io, os, shutil, struct, subprocess, sys, tempfile, zlib
from pathlib import Path

KERNEL_GZ_OFFSET = 0x80000   # Image.gz sits 512 KiB after zboot (docs/S5II_MEMORY_MAP.md)
IKCFG_START, IKCFG_END = b'IKCFG_ST', b'IKCFG_ED'
CONFIG_KEYS = ('CONFIG_USB_STORAGE', 'CONFIG_USB_UAS', 'CONFIG_BLK_DEV_SD', 'CONFIG_SCSI',
               'CONFIG_EXFAT_FS', 'CONFIG_VFAT_FS', 'CONFIG_USB_XHCI_HCD', 'CONFIG_USB_XHCI_PLATFORM',
               'CONFIG_USB_DWC3', 'CONFIG_USB_DWC3_HOST', 'CONFIG_USB_DWC3_DUAL_ROLE', 'CONFIG_TYPEC',
               'CONFIG_STRICT_DEVMEM', 'CONFIG_DEVMEM', 'CONFIG_KALLSYMS', 'CONFIG_MODULE_SIG')
USB_FILES = ('dwc3-milbeaut.ko', 'dwc3.ko', 'dwc3-haps.ko', 'xhci-plat-hcd.ko', 'uhadev.ko',
             'usb-storage.ko', 'uas.ko', 'sd_mod.ko', 'scsi_mod.ko', 'exfat.ko', 'uha', 'usbd',
             'usbhoststart', 'usbhoststop', 'usbhostinit', 'usbgadget', 'modules.dep',
             'modules.builtin', 'dfs')


def parse_manifest(text):
    """REGION lines -> list of dicts. Raises ValueError on a truncated manifest."""
    if 'SCHEMA=lxdump-v1' not in text:
        raise ValueError('not an lxdump-v1 manifest')
    if '# END_LXDUMP' not in text:
        raise ValueError('manifest is truncated (no END_LXDUMP line)')
    regions = []
    for line in text.splitlines():
        if not line.startswith('REGION '):
            continue
        f = line.split()
        if len(f) != 9:
            raise ValueError(f'bad REGION line: {line!r}')
        regions.append({'name': f[1], 'file': f[2].replace('\\', '/').split('/')[-1],
                        'va': int(f[3], 16), 'pa': int(f[4], 16), 'bytes': int(f[5]),
                        'header': f[6], 'crc32': int(f[7], 16), 'status': f[8]})
    return regions


def check(data_dir):
    """Returns (regions, problems). Each region gets 'path' and 'ok'."""
    data_dir = Path(data_dir)
    man = data_dir / 'LXDUMP.TXT'
    if not man.exists():
        raise SystemExit(f'{man} not found: run RAW > DIAG > LINUX DUMP on the camera first')
    regions = parse_manifest(man.read_text(errors='replace'))
    problems = []
    for r in regions:
        r['path'] = data_dir / r['file']
        r['ok'] = False
        if r['status'] != 'OK':
            problems.append(f"{r['name']}: camera reported {r['status']} ({r['header']})")
            continue
        if not r['path'].exists():
            problems.append(f"{r['name']}: {r['file']} missing")
            continue
        blob = r['path'].read_bytes()
        if len(blob) != r['bytes']:
            problems.append(f"{r['name']}: {len(blob)} B on card, manifest says {r['bytes']} B")
            continue
        crc = zlib.crc32(blob) & 0xFFFFFFFF
        if crc != r['crc32']:
            problems.append(f"{r['name']}: CRC-32 {crc:08x}, manifest says {r['crc32']:08x}")
            continue
        r['ok'] = True
        r['sha256'] = hashlib.sha256(blob).hexdigest()
    return regions, problems


def gunzip_prefix(blob):
    """Decompress one gzip member from the start of blob; trailing bytes are ignored."""
    d = zlib.decompressobj(16 + zlib.MAX_WBITS)
    out = d.decompress(blob)
    if not d.eof:
        raise ValueError('gzip stream ends early')
    return out


def kernel_info(image):
    i = image.find(b'Linux version ')
    version = image[i:image.index(b'\n', i)].decode(errors='replace') if i >= 0 else '(no version string)'
    config = None
    s = image.find(IKCFG_START)
    if s >= 0:
        e = image.find(IKCFG_END, s)
        if e > s:
            config = gzip.decompress(image[s + len(IKCFG_START):e]).decode(errors='replace')
    return version, config


def unpack(regions, out):
    out = Path(out)
    if out.exists() and any(out.iterdir()):
        raise SystemExit(f'{out} is not empty: give a new folder')
    out.mkdir(parents=True, exist_ok=True)
    notes = []
    by = {r['name']: r for r in regions if r['ok']}

    if 'kernel' in by:
        blob = by['kernel']['path'].read_bytes()
        try:
            image = gunzip_prefix(blob[KERNEL_GZ_OFFSET:])
            (out / 'Image').write_bytes(image)
            version, config = kernel_info(image)
            (out / 'linux_version.txt').write_text(version + '\n')
            notes.append(f'kernel: {len(image)} B, {version}')
            if config:
                (out / 'kernel.config').write_text(config)
                wanted = [l for l in config.splitlines()
                          if any(l.startswith(k + '=') or l == f'# {k} is not set' for k in CONFIG_KEYS)]
                notes.append('kernel config (USB/storage):\n  ' + '\n  '.join(wanted or ['(none of the keys)']))
            else:
                notes.append('kernel config: not built in (no IKCONFIG); check modules.builtin instead')
        except (ValueError, zlib.error, OSError) as ex:
            notes.append(f'kernel: could not unpack Image.gz at +0x{KERNEL_GZ_OFFSET:x}: {ex}')

    if 'dtb' in by:
        shutil.copyfile(by['dtb']['path'], out / 'dtb.bin')
        notes.append('dtb: dtb.bin (decompile with: dtc -I dtb -O dts dtb.bin)')

    usb_rows = []
    for name in ('rootfs1', 'rootfs2'):
        if name not in by:
            continue
        if not shutil.which('unsquashfs'):
            notes.append(f'{name}: unsquashfs not installed, left as {by[name]["file"]}')
            continue
        dest = out / name
        p = subprocess.run(['unsquashfs', '-no-xattrs', '-quiet', '-d', str(dest), str(by[name]['path'])],
                           capture_output=True, text=True)
        files = [Path(dp) / f for dp, _, fs in os.walk(dest) for f in fs] if dest.exists() else []
        notes.append(f'{name}: {len(files)} files unpacked' +
                     ('' if p.returncode == 0 else f' (unsquashfs exit {p.returncode}: device nodes need root, files are fine)'))
        for f in files:
            if f.name in USB_FILES and f.is_file() and not f.is_symlink():
                usb_rows.append(f'{hashlib.sha256(f.read_bytes()).hexdigest()}  {f.stat().st_size:>9}  {f.relative_to(out)}')
    if usb_rows:
        (out / 'usb_files.txt').write_text('\n'.join(sorted(usb_rows, key=lambda r: r.split()[-1])) + '\n')
        found = {Path(r.split()[-1]).name for r in usb_rows}
        missing = [f for f in USB_FILES if f not in found]
        notes.append(f'USB files found: {len(usb_rows)} (usb_files.txt)' +
                     (f'; not present: {", ".join(missing)}' if missing else ''))
    return notes


def selftest():
    with tempfile.TemporaryDirectory() as td:
        data = Path(td) / 'DATA'
        data.mkdir()
        cfg = 'CONFIG_USB_STORAGE=y\nCONFIG_USB_UAS=y\n# CONFIG_EXFAT_FS is not set\n'
        image = b'\0' * 64 + b'Linux version 4.19.124 (test)\n' + IKCFG_START + gzip.compress(cfg.encode()) + IKCFG_END
        kern = b'Z' * KERNEL_GZ_OFFSET + gzip.compress(image) + b'\xAA' * 1000
        dtb = b'\xd0\x0d\xfe\xed' + struct.pack('>I', 64) + b'\0' * 56
        files = {'LXKERN.BIN': kern, 'LXDTB.BIN': dtb}
        lines = []
        for name, fn, va in (('kernel', 'LXKERN.BIN', 0x100180000), ('dtb', 'LXDTB.BIN', 0x101290000)):
            b = files[fn]
            (data / fn).write_bytes(b)
            lines.append(f'REGION {name} \\DATA\\{fn} 0x{va:x} 0x{va + 0x300000000:x} {len(b)} hdr '
                         f'0x{zlib.crc32(b) & 0xFFFFFFFF:08x} OK')
        lines.append('REGION rootfs1 \\DATA\\LXRFS1.BIN 0x1012a0000 0x4012a0000 0 unmapped 0x00000000 SKIPPED')
        manifest = 'SCHEMA=lxdump-v1\n' + '\n'.join(lines) + '\n# END_LXDUMP\n'
        (data / 'LXDUMP.TXT').write_text(manifest)

        regions, problems = check(data)
        assert [r['ok'] for r in regions] == [True, True, False], regions
        assert len(problems) == 1 and 'SKIPPED' in problems[0], problems
        notes = unpack(regions, Path(td) / 'out')
        assert (Path(td) / 'out' / 'Image').read_bytes() == image
        assert 'CONFIG_USB_UAS=y' in (Path(td) / 'out' / 'kernel.config').read_text()
        assert any('4.19.124' in n for n in notes), notes

        (data / 'LXDTB.BIN').write_bytes(dtb[:-1] + b'\x01')      # same size, one byte changed
        _, problems = check(data)
        assert any('CRC-32' in p for p in problems), problems
        try:
            parse_manifest(manifest.replace('# END_LXDUMP', ''))
            raise AssertionError('truncated manifest accepted')
        except ValueError:
            pass

        if shutil.which('mksquashfs') and shutil.which('unsquashfs'):
            tree = Path(td) / 'tree' / 'lib' / 'modules'
            tree.mkdir(parents=True)
            (tree / 'dwc3-milbeaut.ko').write_bytes(b'\x7fELF test')
            sq = data / 'LXRFS1.BIN'
            subprocess.run(['mksquashfs', str(Path(td) / 'tree'), str(sq), '-quiet', '-noappend'],
                           check=True, capture_output=True)
            b = sq.read_bytes()
            (data / 'LXDUMP.TXT').write_text(manifest.replace(
                'REGION rootfs1 \\DATA\\LXRFS1.BIN 0x1012a0000 0x4012a0000 0 unmapped 0x00000000 SKIPPED',
                f'REGION rootfs1 \\DATA\\LXRFS1.BIN 0x1012a0000 0x4012a0000 {len(b)} sq '
                f'0x{zlib.crc32(b) & 0xFFFFFFFF:08x} OK'))
            (data / 'LXDTB.BIN').write_bytes(dtb)
            regions, problems = check(data)
            assert not problems, problems
            notes = unpack(regions, Path(td) / 'out2')
            assert 'dwc3-milbeaut.ko' in (Path(td) / 'out2' / 'usb_files.txt').read_text(), notes
    print('lxdump_check selftest: OK')


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('data_dir', nargs='?', help='the DATA folder of the card')
    ap.add_argument('--out', help='new folder to unpack into')
    ap.add_argument('--selftest', action='store_true')
    a = ap.parse_args()
    if a.selftest:
        return selftest()
    if not a.data_dir:
        ap.error('give the DATA folder of the card')
    regions, problems = check(a.data_dir)
    for r in regions:
        mark = 'ok ' if r['ok'] else 'BAD'
        print(f"{mark} {r['name']:<8} {r['file']:<11} {r['bytes']:>10} B  PA 0x{r['pa']:x}  {r['header']}")
    for p in problems:
        print('  problem:', p)
    if a.out:
        for n in unpack(regions, a.out):
            print(n)
    sys.exit(1 if problems else 0)


if __name__ == '__main__':
    main()
