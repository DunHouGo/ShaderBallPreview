#!/usr/bin/env python3
"""End-to-end batch scale test (M3): N synthetic PBR sets -> N previews.

Generates a library of sets with Poly Haven-style naming (diff / nor_gl / arm /
rough), runs `sbp batch`, then verifies the report invariants and measures
throughput, peak RSS and resume behaviour.

    python3 tools/bench_batch.py --sets 1000 --width 512 --spp 16 --workers 4
    python3 tools/bench_batch.py --sets 100 --keep --dir /tmp/sbp_bench

Nothing here is needed at runtime; it exists so the batch budget can be
re-measured on any machine instead of trusting a number in the docs.
"""
import argparse
import json
import os
import shutil
import struct
import subprocess
import sys
import time
import zlib

DEFAULT_SBP = 'out/build/macos-release/bin/sbp'


def png_bytes(width, height, channels, seed):
    """Deterministic gradient/checker pattern, encoded as PNG (no PIL needed)."""
    raw = bytearray()
    for y in range(height):
        raw.append(0)
        for x in range(width):
            r = (x * 3 + seed * 7) % 256
            g = (y * 5 + seed * 11) % 256
            b = ((x ^ y) * 2 + seed * 13) % 256
            if channels == 4:
                raw += bytes((r, g, b, 255))
            else:
                raw += bytes((r, g, b))

    def chunk(tag, payload):
        out = struct.pack('>I', len(payload)) + tag + payload
        out += struct.pack('>I', zlib.crc32(tag + payload) & 0xFFFFFFFF)
        return out

    ihdr = struct.pack('>IIBBBBB', width, height, 8, 6 if channels == 4 else 2, 0, 0, 0)
    return (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', ihdr) +
            chunk(b'IDAT', zlib.compress(bytes(raw), 6)) + chunk(b'IEND', b''))


def build_library(root, sets, tex):
    if os.path.isdir(root):
        shutil.rmtree(root)
    os.makedirs(root)
    for i in range(sets):
        name = f'mat_{i:04d}'
        set_dir = os.path.join(root, name)
        os.makedirs(set_dir)
        files = {
            f'{name}_diff_1k.png': 3,
            f'{name}_nor_gl_1k.png': 3,
            f'{name}_arm_1k.png': 3,
            f'{name}_rough_1k.png': 1,
        }
        for filename, channels in files.items():
            with open(os.path.join(set_dir, filename), 'wb') as fh:
                fh.write(png_bytes(tex, tex, channels, i))
    print(f'library: {sets} sets, 4 textures each ({tex}px) at {root}')


def run_sbp(sbp, args):
    started = time.time()
    proc = subprocess.run(args, capture_output=True, text=True)
    wall = time.time() - started
    if proc.returncode != 0:
        sys.stderr.write(proc.stderr[-2000:])
        raise SystemExit(f'sbp failed with exit code {proc.returncode}')
    return json.loads(proc.stdout), wall


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--sets', type=int, default=1000)
    ap.add_argument('--width', type=int, default=512)
    ap.add_argument('--spp', type=int, default=16)
    ap.add_argument('--workers', type=int, default=4)
    ap.add_argument('--max-in-flight', type=int, default=2)
    ap.add_argument('--tex', type=int, default=64, help='synthetic texture size')
    ap.add_argument('--dir', default=None, help='work directory (default: temp under out/bench)')
    ap.add_argument('--keep', action='store_true', help='keep the generated library')
    ap.add_argument('--sbp', default=DEFAULT_SBP)
    ap.add_argument('--json-out', default=None)
    args = ap.parse_args()

    if not os.path.exists(args.sbp):
        raise SystemExit(f'sbp binary not found: {args.sbp} (build first or pass --sbp)')

    work = args.dir or os.path.join('out', 'bench', f'batch_{args.sets}')
    lib = os.path.join(work, 'library')
    renders = os.path.join(work, 'renders')
    os.makedirs(work, exist_ok=True)
    if os.path.isdir(renders):
        shutil.rmtree(renders)

    t0 = time.time()
    build_library(lib, args.sets, args.tex)
    build_s = time.time() - t0

    common = ['--width', str(args.width), '--height', str(args.width), '--spp', str(args.spp),
              '--workers', str(args.workers), '--max-in-flight', str(args.max_in_flight),
              '--backend', 'metal', '--json']

    report, wall = run_sbp(args.sbp, [args.sbp, 'batch', lib, '--out', renders] + common)
    print(f'\ncold run : {report["succeeded"]} ok, {report["failed"]} failed, '
          f'{report["total_ms"]:.0f} ms engine, {wall:.1f} s wall, '
          f'{report["throughput_per_s"]:.2f} img/s')
    print(f'peak RSS : {report["peak_rss_bytes"] / (1024 * 1024):.0f} MB, '
          f'peak VRAM reported {report["peak_vram_bytes"] / (1024 * 1024):.0f} MB')

    items = report['items']
    assert len(items) == args.sets, f'expected {args.sets} entries, got {len(items)}'
    assert report['failed'] == 0, 'unexpected failures in a synthetic library'
    missing = [it['out'] for it in items if not os.path.exists(it['out'])]
    assert not missing, f'{len(missing)} outputs missing, first: {missing[:3]}'
    print(f'invariants: {len(items)} entries, all outputs present')

    resume, resume_wall = run_sbp(args.sbp, [args.sbp, 'batch', lib, '--out', renders] + common)
    print(f'resume   : skipped {resume["skipped"]}/{args.sets}, '
          f'{resume["succeeded"]} re-rendered, {resume_wall:.1f} s wall')
    assert resume['skipped'] == args.sets, 'resume must skip every completed output'
    assert resume['succeeded'] == 0, 'resume must not re-render'

    summary = {
        'sets': args.sets,
        'width': args.width,
        'spp': args.spp,
        'workers': args.workers,
        'max_in_flight': args.max_in_flight,
        'texture_px': args.tex,
        'generate_library_s': round(build_s, 2),
        'cold': {
            'total_ms': report['total_ms'],
            'wall_s': round(wall, 2),
            'succeeded': report['succeeded'],
            'throughput_per_s': report['throughput_per_s'],
            'peak_rss_bytes': report['peak_rss_bytes'],
            'peak_vram_bytes': report['peak_vram_bytes'],
        },
        'resume': {
            'wall_s': round(resume_wall, 2),
            'skipped': resume['skipped'],
            'succeeded': resume['succeeded'],
        },
    }
    out_json = args.json_out or os.path.join(work, 'report.json')
    with open(out_json, 'w') as fh:
        json.dump(summary, fh, indent=2)
    print(f'summary written to {out_json}')

    if not args.keep and args.dir is None:
        shutil.rmtree(work)
        print('work directory removed (use --keep or --dir to inspect it)')


if __name__ == '__main__':
    main()
