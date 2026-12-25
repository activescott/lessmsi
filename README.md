# LessMSI 3.0.0 — Native C/C++ Edition

A fast, zero-dependency **native C/C++** utility with a cross-platform command-line interface (`lessmsi`) and native Win32 graphical user interface (`lessmsi-gui.exe`) to view and extract the contents of Windows Installer (`.msi`), Merge Module (`.msm`), and Patch (`.msp`) packages.

> **Version 3.0.0** is a complete native C++17 rewrite with its own self-contained OLE2/CFBF structured storage reader, MSI relational database parser, and MS-CAB decompressor (NONE, MSZIP, LZX, and multi-volume cabinet sets). No `.NET Framework`, `msi.dll`, or external `mspack.dll` runtime dependencies are required. The legacy C# implementation is preserved under [`legacy-csharp/`](legacy-csharp/).

---

## Highlights in 3.0.0

- **Zero External Dependencies / Single Portable EXEs** ([#225](https://github.com/activescott/lessmsi/issues/225), [#139](https://github.com/activescott/lessmsi/issues/139), [#83](https://github.com/activescott/lessmsi/issues/83), [#75](https://github.com/activescott/lessmsi/issues/75)): Statically linked native binaries import only stock Windows system DLLs — runs natively on Windows 7–11, Wine, and Linux.
- **Standalone C++17 Core Library** ([#69](https://github.com/activescott/lessmsi/issues/69)): Reusable `liblessmsi_core` with clean public headers in [`include/lessmsi/`](include/lessmsi/).
- **Full `.msi`, `.msm`, and `.msp` Support** ([#216](https://github.com/activescott/lessmsi/issues/216)): Extracts regular installers, Merge Modules (`MergeModule.CABinet` + `ModuleSignature` version), Windows Installer Patches (`.msp`), stub/wrapper MSIs (`_Binary` fallback for Firefox/Thunderbird/Edge — [#314](https://github.com/activescott/lessmsi/issues/314), [#300](https://github.com/activescott/lessmsi/issues/300), [#138](https://github.com/activescott/lessmsi/issues/138), [#106](https://github.com/activescott/lessmsi/issues/106)), and loose/uncompressed MSIs ([#195](https://github.com/activescott/lessmsi/issues/195), [#194](https://github.com/activescott/lessmsi/issues/194)).
- **Security & Robustness Fixes**:
  - Directory parent cycle detection with explicit CLI & GUI errors ([#321](https://github.com/activescott/lessmsi/issues/321), [#330](https://github.com/activescott/lessmsi/issues/330)).
  - Path traversal hardening and control-character escaping ([#318](https://github.com/activescott/lessmsi/pull/318), [#323](https://github.com/activescott/lessmsi/pull/323)).
  - Codepage-aware UTF-8 / UTF-16 filename decoding for accented & Unicode filenames ([#316](https://github.com/activescott/lessmsi/issues/316)).
  - In-memory embedded CAB reading & read-only in-place external CAB handling (eliminates temp cleanup and same-directory copy crashes — [#303](https://github.com/activescott/lessmsi/issues/303), [#122](https://github.com/activescott/lessmsi/issues/122)).
  - Multi-volume spanning CAB chaining by filename + `set_id`/`cab_index` fallback ([#187](https://github.com/activescott/lessmsi/issues/187), `VBRuntime.msi`).
  - Win32 extended-length (`\\?\`) and UNC network path (`\\?\UNC\...`) extraction ([#89](https://github.com/activescott/lessmsi/issues/89)).
- **Enhanced CLI & Native Win32 GUI**:
  - CLI wildcard (`*`, `?`), relative-path ([#130](https://github.com/activescott/lessmsi/issues/130)), and regex (`--regex` / `re:`) filtering ([#186](https://github.com/activescott/lessmsi/issues/186)).
  - `-c` / `--continue-on-error` ([#116](https://github.com/activescott/lessmsi/issues/116)) and `--ignore-missing-cabs` ([#175](https://github.com/activescott/lessmsi/issues/175)).
  - Native Win32 GUI with **Dark Mode** (`Ctrl+D`, [#242](https://github.com/activescott/lessmsi/issues/242)), **Live Search** in Files & Table Viewer ([#134](https://github.com/activescott/lessmsi/issues/134)), **Portable Mode** (`lessmsi.ini`, [#137](https://github.com/activescott/lessmsi/issues/137)), **Auto-Extract to Source Dir** ([#94](https://github.com/activescott/lessmsi/issues/94)), clamped progress reporting ([#209](https://github.com/activescott/lessmsi/issues/209), [#119](https://github.com/activescott/lessmsi/issues/119)), and **Windows 11 per-user Explorer Integration** ([#214](https://github.com/activescott/lessmsi/issues/214)).
- **Automated Issue Tracking CI**: See [`ISSUES.md`](ISSUES.md) (updated daily by `.github/workflows/issue-tracker.yml`).

---

## Downloads

Prebuilt binaries (Linux x86_64, Windows x64/x86 portable ZIPs, Windows Installer `lessmsi-3.0.0-setup.exe`, and `SHA256SUMS.txt`) are published on [GitHub Releases](https://github.com/testednation/lessmsi/releases/tag/v3.0.0).

---

## Usage

```bash
# Extract all files (output dir ends with / or \, or use -o <dir>)
lessmsi x package.msi out/
lessmsi x -o out package.msi

# Overwrite / flat extraction modes
lessmsi xo  package.msi out/     # preserve directories, overwrite existing
lessmsi xfo package.msi out/     # flat into one folder, overwrite duplicates
lessmsi xfr package.msi out/     # flat into one folder, rename duplicates (_1, _2)

# Filter by filename, relative path (#130), glob wildcard, or regex (#186)
lessmsi x package.msi out/ "*.dll"
lessmsi x package.msi out/ "en-US/MyLib.dll"
lessmsi x --regex package.msi out/ ".*\\.config$"

# Fault-tolerant extraction (#116, #175)
lessmsi x --continue-on-error --ignore-missing-cabs package.msi out/

# Inspect tables (CSV), package version, or OLE SummaryInformation
lessmsi l -t Property package.msi
lessmsi v package.msi
lessmsi v module.msm
lessmsi s package.msi

# Open in native Win32 GUI (Windows)
lessmsi o package.msi
```

---

## Building from Source

### Linux Native (GCC / Clang)

```bash
cmake -S . -B build-linux -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-linux -j
ctest --test-dir build-linux --output-on-failure
```

### Cross-Compile Windows x64 & x86 from Linux (MinGW-w64)

```bash
cmake -S . -B build-win64 -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64-x86_64.cmake -DLESSMSI_BUILD_TESTS=OFF
cmake --build build-win64 -j

cmake -S . -B build-win32 -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64-i686.cmake -DLESSMSI_BUILD_TESTS=OFF
cmake --build build-win32 -j
```

### Windows Native (Visual Studio / MSVC)

```powershell
cmake -S . -B build-x64 -A x64
cmake --build build-x64 --config Release --parallel
ctest --test-dir build-x64 -C Release --output-on-failure
```

---

## Issue Tracking

This repository runs an automated GitHub Actions workflow (`.github/workflows/issue-tracker.yml`) that tracks open issues on both upstream (`activescott/lessmsi`) and this fork (`testednation/lessmsi`), cross-references them with [`docs/issues-status.json`](docs/issues-status.json), updates [`ISSUES.md`](ISSUES.md), and opens deduplicated tracking issues for newly discovered upstream bugs.

## License

MIT License — see [`LICENSE`](LICENSE).
