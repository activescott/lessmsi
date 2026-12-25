#!/usr/bin/env python3
"""Update Winget, Scoop, Chocolatey, and Homebrew manifests from a release SHA256SUMS.txt."""

import argparse
import pathlib
import re
import sys


def parse_sums(path: pathlib.Path) -> dict[str, str]:
    sums: dict[str, str] = {}
    for line in path.read_text(encoding="utf-8").splitlines():
        line = line.strip()
        if not line:
            continue
        parts = line.split()
        if len(parts) >= 2:
            sums[parts[1].lstrip("*")] = parts[0].lower()
    return sums


def update_file(path: pathlib.Path, replacements: list[tuple[str, str]]) -> None:
    text = path.read_text(encoding="utf-8")
    for pattern, repl in replacements:
        text = re.sub(pattern, repl, text)
    path.write_text(text, encoding="utf-8")
    print(f"Updated {path}")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--version", required=True, help="Release version without v prefix (e.g. 3.1.0)")
    ap.add_argument("--sums", required=True, help="Path to SHA256SUMS.txt")
    ap.add_argument("--source-sha256", default="", help="Optional source tarball SHA-256 for Homebrew")
    args = ap.parse_args()

    ver = args.version.lstrip("v")
    sums = parse_sums(pathlib.Path(args.sums))
    root = pathlib.Path(__file__).resolve().parent.parent

    setup_sha = sums.get(f"lessmsi-{ver}-setup.exe", "")
    win64_sha = sums.get(f"lessmsi-{ver}-win64-portable.zip", "")
    win32_sha = sums.get(f"lessmsi-{ver}-win32-portable.zip", "")

    if setup_sha:
        update_file(root / "packaging/winget/testednation.LessMSI.yaml", [
            (r"PackageVersion: .*", f"PackageVersion: {ver}"),
            (r"releases/download/v[^/]+/lessmsi-[^/]+-setup\.exe", f"releases/download/v{ver}/lessmsi-{ver}-setup.exe"),
            (r"InstallerSha256: .*", f"InstallerSha256: {setup_sha.upper()}"),
        ])

    if win64_sha and win32_sha:
        update_file(root / "packaging/scoop/lessmsi.json", [
            (r'"version": "[^"]+"', f'"version": "{ver}"'),
            (r"releases/download/v[^/]+/lessmsi-[^/]+-win64-portable\.zip", f"releases/download/v{ver}/lessmsi-{ver}-win64-portable.zip"),
            (r"releases/download/v[^/]+/lessmsi-[^/]+-win32-portable\.zip", f"releases/download/v{ver}/lessmsi-{ver}-win32-portable.zip"),
            (r'"64bit": \{\s*"url": ([^\n]+)\n\s*"hash": "[^"]+"', f'"64bit": {{\n            "url": \\1\n            "hash": "{win64_sha}"'),
            (r'"32bit": \{\s*"url": ([^\n]+)\n\s*"hash": "[^"]+"', f'"32bit": {{\n            "url": \\1\n            "hash": "{win32_sha}"'),
        ])
        update_file(root / "packaging/chocolatey/lessmsi.nuspec", [
            (r"<version>[^<]+</version>", f"<version>{ver}</version>"),
        ])
        update_file(root / "packaging/chocolatey/tools/chocolateyinstall.ps1", [
            (r"releases/download/v[^/]+/lessmsi-[^/]+-win32-portable\.zip", f"releases/download/v{ver}/lessmsi-{ver}-win32-portable.zip"),
            (r"releases/download/v[^/]+/lessmsi-[^/]+-win64-portable\.zip", f"releases/download/v{ver}/lessmsi-{ver}-win64-portable.zip"),
            (r"checksum\s*=\s*'[^']+'", f"checksum       = '{win32_sha}'"),
            (r"checksum64\s*=\s*'[^']+'", f"checksum64     = '{win64_sha}'"),
        ])

    if args.source_sha256:
        update_file(root / "packaging/homebrew/lessmsi.rb", [
            (r"archive/refs/tags/v[^.]+\.[^.]+\.[^.]+\.tar\.gz", f"archive/refs/tags/v{ver}.tar.gz"),
            (r'sha256 "[^"]+"', f'sha256 "{args.source_sha256.lower()}"'),
        ])

    return 0


if __name__ == "__main__":
    sys.exit(main())
