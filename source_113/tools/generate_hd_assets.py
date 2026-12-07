#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
generate_hd_assets.py — Extract 8bpp ETRLE .STI sprites from JA2 Base/Data
into 2x/4x HD RGBA PNGs + multi-scale Sobel tangent-space Normal Maps (_n.png)
under gamedir/Data-HD/ for SpriteAtlasManager.
"""

import argparse
import concurrent.futures
import os
import struct
from pathlib import Path

import numpy as np
from PIL import Image, ImageFilter


STCI_INDEXED = 0x0008
STCI_ETRLE_COMPRESSED = 0x0020


def decode_etrle_subimage(pix_data: bytes, offset: int, length: int, width: int, height: int) -> np.ndarray:
    """Decode ETRLE 8bpp subimage into (H, W) uint8 palette indices + (H, W) bool mask."""
    indices = np.zeros((height, width), dtype=np.uint8)
    opaque = np.zeros((height, width), dtype=bool)
    pos = offset
    end = min(len(pix_data), offset + length)

    for y in range(height):
        x = 0
        while pos < end:
            ctl = pix_data[pos]
            pos += 1
            if ctl == 0x00:
                break
            if ctl & 0x80:
                x += (ctl & 0x7F)
            else:
                run = ctl
                for _ in range(run):
                    if pos >= end:
                        break
                    val = pix_data[pos]
                    pos += 1
                    if x < width:
                        indices[y, x] = val
                        opaque[y, x] = True
                    x += 1
        if pos >= end:
            break
    return indices, opaque


def bleed_transparent_rgb(rgba: np.ndarray) -> np.ndarray:
    """Bleed opaque edge colors 1px into transparent neighbors to prevent dark halos with linear sampling."""
    out = rgba.copy()
    alpha = out[:, :, 3] > 0
    rgb = out[:, :, :3].astype(np.float32)

    accum = np.zeros_like(rgb)
    weight = np.zeros(alpha.shape, dtype=np.float32)

    for dy, dx in ((-1, 0), (1, 0), (0, -1), (0, 1)):
        shifted_a = np.roll(np.roll(alpha, dy, axis=0), dx, axis=1)
        shifted_rgb = np.roll(np.roll(rgb, dy, axis=0), dx, axis=1)
        if dy == 1:
            shifted_a[0, :] = False
        elif dy == -1:
            shifted_a[-1, :] = False
        if dx == 1:
            shifted_a[:, 0] = False
        elif dx == -1:
            shifted_a[:, -1] = False

        mask = (~alpha) & shifted_a
        accum[mask] += shifted_rgb[mask]
        weight[mask] += 1.0

    fill = (~alpha) & (weight > 0)
    out[fill, 0] = np.clip(accum[fill, 0] / weight[fill], 0, 255).astype(np.uint8)
    out[fill, 1] = np.clip(accum[fill, 1] / weight[fill], 0, 255).astype(np.uint8)
    out[fill, 2] = np.clip(accum[fill, 2] / weight[fill], 0, 255).astype(np.uint8)
    return out


def generate_multiscale_normal_map(rgba: np.ndarray, strength: float = 2.8) -> np.ndarray:
    """Generate smooth tangent-space normal map (_n.png) using 3x3 + 5x5 Sobel gradients."""
    h, w, _ = rgba.shape
    alpha_mask = rgba[:, :, 3] >= 16
    luma = (0.299 * rgba[:, :, 0] + 0.587 * rgba[:, :, 1] + 0.114 * rgba[:, :, 2]) / 255.0

    # Replace transparent background luma with blurred nearest opaque values to avoid border spikes
    luma_img = Image.fromarray(np.clip(luma * 255.0, 0, 255).astype(np.uint8), mode="L")
    luma_blur = np.asarray(luma_img.filter(ImageFilter.GaussianBlur(radius=1.2)), dtype=np.float32) / 255.0
    height_field = np.where(alpha_mask, luma * 0.72 + luma_blur * 0.28, luma_blur)

    p = np.pad(height_field, 1, mode="edge")
    tl, t, tr = p[:-2, :-2], p[:-2, 1:-1], p[:-2, 2:]
    l, c, r   = p[1:-1, :-2], p[1:-1, 1:-1], p[1:-1, 2:]
    bl, b, br = p[2:, :-2], p[2:, 1:-1], p[2:, 2:]

    dx = (tr + 2.0 * r + br) - (tl + 2.0 * l + bl)
    dy = (bl + 2.0 * b + br) - (tl + 2.0 * t + tr)

    nx = -dx * strength
    ny = -dy * strength
    nz = np.ones_like(nx)
    inv_len = 1.0 / np.sqrt(nx * nx + ny * ny + nz * nz)

    nx = np.where(alpha_mask, nx * inv_len, 0.0)
    ny = np.where(alpha_mask, ny * inv_len, 0.0)
    nz = np.where(alpha_mask, nz * inv_len, 1.0)

    out = np.zeros((h, w, 4), dtype=np.uint8)
    out[:, :, 0] = np.clip(nx * 127.5 + 127.5, 0, 255).astype(np.uint8)
    out[:, :, 1] = np.clip(ny * 127.5 + 127.5, 0, 255).astype(np.uint8)
    out[:, :, 2] = np.clip(nz * 127.5 + 127.5, 0, 255).astype(np.uint8)
    out[:, :, 3] = 255
    return out


def upscale_hd_rgba(rgba: np.ndarray, scale: int) -> np.ndarray:
    """Upscale RGBA sprite with Lanczos RGB + crisp edge-preserving alpha."""
    h, w, _ = rgba.shape
    bled = bleed_transparent_rgb(rgba)
    rgb_img = Image.fromarray(bled[:, :, :3], mode="RGB")
    alpha_img = Image.fromarray(rgba[:, :, 3], mode="L")

    new_size = (w * scale, h * scale)
    up_rgb = rgb_img.resize(new_size, Image.Resampling.LANCZOS)
    up_rgb = up_rgb.filter(ImageFilter.UnsharpMask(radius=1.0, percent=115, threshold=2))
    up_alpha = alpha_img.resize(new_size, Image.Resampling.BILINEAR)
    up_alpha_arr = np.where(np.asarray(up_alpha) >= 112, 255, 0).astype(np.uint8)

    out = np.zeros((new_size[1], new_size[0], 4), dtype=np.uint8)
    out[:, :, :3] = np.asarray(up_rgb, dtype=np.uint8)
    out[:, :, 3] = up_alpha_arr
    return out


def process_sti_bytes(data: bytes, rel_no_ext: str, out_root: Path, scale: int, max_subimages: int, skip_existing: bool = False) -> int:
    if len(data) < 64 or data[:4] != b"STCI":
        return 0

    flags, us_h, us_w = struct.unpack_from("<IHH", data, 16)
    if not (flags & STCI_INDEXED) or not (flags & STCI_ETRLE_COMPRESSED):
        return 0

    num_colours, num_sub = struct.unpack_from("<IH", data, 24)
    depth = data[44]
    if depth != 8 or num_sub == 0:
        return 0

    pal_offset = 64
    pal_size = num_colours * 3
    sub_offset = pal_offset + pal_size
    sub_size = num_sub * 16
    pix_offset = sub_offset + sub_size
    if len(data) < pix_offset:
        return 0

    palette = np.frombuffer(data, dtype=np.uint8, count=pal_size, offset=pal_offset).reshape((num_colours, 3))
    pix_data = data[pix_offset:]

    written = 0
    count = min(num_sub, max_subimages) if max_subimages > 0 else num_sub
    target_dir = out_root / rel_no_ext
    target_dir.mkdir(parents=True, exist_ok=True)

    for idx in range(count):
        out_rgba_path = target_dir / f"{idx}.png"
        out_norm_path = target_dir / f"{idx}_n.png"
        if skip_existing and out_rgba_path.exists() and out_norm_path.exists():
            continue
        off, length, _ox, _oy, sh, sw = struct.unpack_from("<IIhhHH", data, sub_offset + idx * 16)
        if sw == 0 or sh == 0 or sw * scale > 2040 or sh * scale > 2040:
            continue
        indices, opaque = decode_etrle_subimage(pix_data, off, length, sw, sh)
        rgba = np.zeros((sh, sw, 4), dtype=np.uint8)
        rgba[:, :, :3] = palette[indices]
        rgba[:, :, 3] = np.where(opaque, 255, 0).astype(np.uint8)

        hd_rgba = upscale_hd_rgba(rgba, scale)
        hd_norm = generate_multiscale_normal_map(hd_rgba)

        Image.fromarray(hd_rgba, mode="RGBA").save(out_rgba_path, optimize=False)
        Image.fromarray(hd_norm, mode="RGBA").save(out_norm_path, optimize=False)
        written += 1

    return written


def process_sti(sti_path: Path, rel_no_ext: str, out_root: Path, scale: int, max_subimages: int, skip_existing: bool = False) -> int:
    return process_sti_bytes(sti_path.read_bytes(), rel_no_ext, out_root, scale, max_subimages, skip_existing)


def process_slf_archive(slf_path: Path, out_root: Path, scale: int, filter_prefix: str, max_files: int, max_subimages: int, skip_existing: bool = False, workers: int = 8) -> int:
    jobs = []
    with slf_path.open("rb") as f:
        hdr = f.read(532)
        if len(hdr) < 532:
            return 0
        _lib_name, lib_path_raw, _num_entries, used, _sort, _ver, _ok, _ = struct.unpack_from("<256s256sIIHHII", hdr, 0)
        lib_prefix = lib_path_raw.split(b"\0", 1)[0].decode("ascii", errors="ignore").replace("\\", "/").strip("/")
        if used == 0:
            return 0
        f.seek(-280 * used, os.SEEK_END)
        dir_blob = f.read(280 * used)
        norm_filter = filter_prefix.replace("\\", "/").strip("/").lower()

        for i in range(used):
            name_raw, offset, length, state, _ = struct.unpack_from("<256sIIBB", dir_blob, i * 280)
            if state != 0 or length < 64:
                continue
            entry_name = name_raw.split(b"\0", 1)[0].decode("ascii", errors="ignore").replace("\\", "/").lstrip("/")
            if not entry_name.lower().endswith(".sti"):
                continue
            rel = f"{lib_prefix}/{entry_name}" if lib_prefix else entry_name
            if norm_filter and not rel.lower().startswith(norm_filter):
                continue
            f.seek(offset, os.SEEK_SET)
            sti_bytes = f.read(length)
            rel_no_ext = Path(rel).with_suffix("").as_posix()
            jobs.append((sti_bytes, rel_no_ext))
            if max_files > 0 and len(jobs) >= max_files:
                break

    total = 0
    if workers > 1 and len(jobs) > 1:
        with concurrent.futures.ThreadPoolExecutor(max_workers=workers) as ex:
            futs = {ex.submit(process_sti_bytes, b, r, out_root, scale, max_subimages, skip_existing): r for b, r in jobs}
            for fut in concurrent.futures.as_completed(futs):
                n = fut.result()
                total += n
                if n > 0:
                    print(f"[SLF] {futs[fut]}: {n} HD sprites + normal maps")
    else:
        for b, r in jobs:
            n = process_sti_bytes(b, r, out_root, scale, max_subimages, skip_existing)
            total += n
            if n > 0:
                print(f"[SLF] {r}: {n} HD sprites + normal maps")
    return total


def main():
    parser = argparse.ArgumentParser(description="Generate 2x/4x HD RGBA + Normal Maps from JA2 .STI / .SLF assets")
    parser.add_argument("--src", default=r"E:\JA2-SDL-x64\source_113\gamedir\Base", help="Source Base/Data directory")
    parser.add_argument("--slf", default="", help="Optional .SLF archive path (e.g. Data/TILESETS.SLF)")
    parser.add_argument("--slf-filter", default="", help="Prefix filter inside SLF (e.g. tilesets/0)")
    parser.add_argument("--out", default=r"E:\JA2-SDL-x64\source_113\gamedir\Data-HD", help="Output Data-HD directory")
    parser.add_argument("--subdir", default="tilesets/0", help="Relative subfolder to convert (e.g. tilesets/0 or all)")
    parser.add_argument("--scale", type=int, default=2, choices=[2, 4], help="Upscale factor (2 or 4)")
    parser.add_argument("--max-files", type=int, default=0, help="Limit number of .STI files (0 = all)")
    parser.add_argument("--max-subimages", type=int, default=0, help="Limit subimages per .STI (0 = all)")
    parser.add_argument("--skip-existing", action="store_true", help="Skip sprites whose HD PNG and normal map already exist")
    parser.add_argument("--workers", type=int, default=8, help="Parallel worker threads for SLF batch conversion")
    args = parser.parse_args()

    out_root = Path(args.out)
    if args.slf:
        total_sprites = process_slf_archive(Path(args.slf), out_root, args.scale, args.slf_filter, args.max_files, args.max_subimages, args.skip_existing, args.workers)
        print(f"DONE: generated {total_sprites} HD sprite pairs from {args.slf} into {out_root}")
        return

    src_root = Path(args.src)
    scan_dir = src_root if args.subdir.lower() == "all" else (src_root / args.subdir)

    sti_files = sorted(scan_dir.rglob("*.sti")) + sorted(scan_dir.rglob("*.STI"))
    # Deduplicate case-insensitively on Windows
    seen = set()
    unique_files = []
    for f in sti_files:
        k = str(f).lower()
        if k not in seen:
            seen.add(k)
            unique_files.append(f)

    if args.max_files > 0:
        unique_files = unique_files[:args.max_files]

    total_sprites = 0
    for sti in unique_files:
        rel = sti.relative_to(src_root).with_suffix("").as_posix()
        n = process_sti(sti, rel, out_root, args.scale, args.max_subimages)
        total_sprites += n
        if n > 0:
            print(f"{rel}: {n} HD sprites + normal maps")

    print(f"DONE: generated {total_sprites} HD sprite pairs in {out_root}")


if __name__ == "__main__":
    main()
