<p align="center">
  <img src="resources/LessmsiIcon.png" alt="LessMSI Icon" width="112" height="112">
</p>

# LessMSI 3.2.0 — Native C/C++ Edition

A fast, zero-dependency **native C/C++** toolkit with a cross-platform CLI (`lessmsi`), stable C ABI shared library (`liblessmsi` / `lessmsi.dll`), **Windows Explorer Shell Namespace Extension** (`lessmsi-nse.dll`), and **Fluent-styled native Win32 GUI** (`lessmsi-gui.exe`) to **browse, inspect, security-audit, diff, verify, extract, and edit** Windows Installer (`.msi`), Merge Module (`.msm`), Patch (`.msp`), and Transform (`.mst`) packages.

![LessMSI 3.2.0 Dark Mode UI](screenshots/lessmsi-gui-dark.png)

> **Pure Native C++17**: Self-contained OLE2/CFBF structured storage reader & writer, MSI relational database parser & writer, and MS-CAB decompressor (NONE, MSZIP, **Quantum**, LZX, multi-volume spanning sets) + MSZIP CAB compressor. Zero `.NET Framework`, `msi.dll`, or external `mspack.dll` runtime dependencies. The legacy C# implementation is preserved under [`legacy-csharp/`](legacy-csharp/).

---

## Highlights in 3.2.0

### Windows Explorer Shell Namespace Extension (`lessmsi-nse.dll`)
- **Browse `.msi`, `.msm`, and `.msp` Packages as Folders in File Explorer**: Open any package directly inside Windows Explorer as a virtual folder — complete with native file-type icons, column sorting (`Name`, `Size`, `Type`, `Version`, `Component`), hover tooltips, **drag-and-drop / `Ctrl+C` copy out of Explorer**, and double-click file preview.
- **Virtual Metadata Inside Explorer**: Browse `_Tables/*.csv` (every MSI table live as CSV), `_Streams/*` (all OLE/Binary/Icon streams), `_Registry.reg`, and `_Audit.txt` directly inside File Explorer!
- **Safe Non-Destructive Integration + Optional Default Mode**:
  - Launch anytime via right-click **Browse as Folder (LessMSI)**, GUI **Browse in Explorer** (`Ctrl+E`), or `lessmsi browse <package.msi>` — never breaks normal `.msi` double-click installation.
  - Optional **Default Explorer Folder** toggle in Preferences, `AddWindowsExplorerShortcut.exe install-nse --per-user --default-handler`, or Inno Setup installer.

### Modern Fluent-Styled Native Win32 UI & Professional Icon
- **New Multi-Resolution App Icon** ([`resources/LessmsiIcon.ico`](resources/LessmsiIcon.ico) + [`resources/LessmsiIcon.png`](resources/LessmsiIcon.png)): 16×16 through 256×256 Windows 11 Fluent Design icon embedded across all executables, DLLs, and installers.
- **Per-Monitor DPI-Aware Modern UI**: Painted header banner with package stats, custom underline tab bar with live counts, owner-drawn rounded accent buttons, true dark-mode ListView column headers, zebra row striping, color-coded Security Audit severities, native Windows shell file/folder icons, and an interactive draggable splitter.

### Zero-Mojibake UTF-8 Everywhere
- Enforced global `/utf-8` on MSVC and `-finput-charset=UTF-8 -fexec-charset=UTF-8` on GCC/MinGW across every target, `<activeCodePage>UTF-8</activeCodePage>` in [`resources/lessmsi.manifest`](resources/lessmsi.manifest), `#pragma code_page(65001)` in all `.rc` scripts, UTF-8 console input/output on Windows, and codepage-0 UTF-8 preservation before CP1252 fallback.

### Inspection, Export, Diff, Security Audit & Editing Engine (3.1.0+)
- **Structured Inspection**: `ls --json`, `l --json`, `s --json`, `dump-tables` (CSV/JSON, [#45](https://github.com/activescott/lessmsi/issues/45), [#181](https://github.com/activescott/lessmsi/issues/181)), `reg` (`.reg` export, [#54](https://github.com/activescott/lessmsi/issues/54)), `xb` (Binary/Icon streams, [#20](https://github.com/activescott/lessmsi/issues/20)), `test` (in-memory CAB + SHA-256/MD5/`MsiFileHash` check), `audit` (`NoImpersonate`/SYSTEM + `--extract-scripts`, [#2](https://github.com/activescott/lessmsi/issues/2)), `diff`, and `mst`.
- **MSI Editing & Repacking**: Pure C++ CFBF v3 & MSZIP CAB writers powering `patch-uac` ([#2](https://github.com/activescott/lessmsi/issues/2)), `set-prop`, `replace-file` ([#110](https://github.com/activescott/lessmsi/issues/110)), and `recompress` ([#151](https://github.com/activescott/lessmsi/issues/151)).
- **High-Performance Extraction**: Quantum CAB (`0x0002`), streaming low-memory decompression, multi-threaded parallel folders (`--threads N`), `--layout=msiexec` ([#290](https://github.com/activescott/lessmsi/issues/290)), `--recursive`, and `--batch` ([#27](https://github.com/activescott/lessmsi/issues/27)).
- **Cross-Platform & Ecosystem**: Windows x64/x86 (CLI, GUI, NSE DLL, C ABI DLL, Inno Setup), macOS Universal (`arm64` + `x86_64`, [#3](https://github.com/activescott/lessmsi/issues/3)), Linux x86_64, C ABI (`lessmsi_c.h`, [#69](https://github.com/activescott/lessmsi/issues/69)), Windows 11 sparse MSIX context menu, and Winget / Scoop / Chocolatey / Homebrew manifests under [`packaging/`](packaging/).

---

## Downloads

Prebuilt binaries (Windows x64/x86 portable ZIPs + Inno Setup `lessmsi-3.2.0-setup.exe`, macOS Universal `.tar.gz`, Linux x86_64 `.tar.gz`, `lessmsi-nse.dll`, C ABI shared libraries + headers, and `SHA256SUMS.txt`) are published on [GitHub Releases](https://github.com/testednation/lessmsi/releases/tag/v3.2.0).

---

## Usage

```bash
# Extraction (supports --layout=msiexec, --recursive, --threads N, --batch, wildcards, regex)
lessmsi x package.msi out/
lessmsi x --layout=msiexec --recursive --threads 4 package.msi out/
lessmsi xo  package.msi out/                  # overwrite existing files
lessmsi xfo package.msi out/                  # flat overwrite
lessmsi xfr package.msi out/                  # flat rename duplicates (_1, _2)
lessmsi x --batch out/ pkg1.msi pkg2.msi      # batch extract multiple MSIs
lessmsi xb package.msi bins/                  # extract Binary & Icon OLE streams

# Browse inside Windows File Explorer as a Virtual Folder (Windows Shell Namespace Extension)
lessmsi browse package.msi
AddWindowsExplorerShortcut.exe /install --per-user

# Inspection, Registry Export & Verification
lessmsi ls --json package.msi                 # list files with metadata as JSON
lessmsi l -t Property --json package.msi      # dump table as CSV or JSON
lessmsi dump-tables --json package.msi tables/ # export all tables at once
lessmsi reg package.msi > keys.reg            # export Registry table to .reg
lessmsi test --json package.msi               # in-memory CAB + SHA-256 + MsiFileHash check
lessmsi audit --extract-scripts scripts/ package.msi  # security & CustomAction audit
lessmsi diff --hash v1.msi v2.msi             # compare two MSI/MSM packages
lessmsi mst patch.msp                         # inspect .mst / .msp transforms
lessmsi v package.msi                         # print ProductVersion / ModuleSignature version
lessmsi s --json package.msi                  # print OLE SummaryInformation

# MSI Editing & Repacking (Pure C++ CFBF/CAB Writers)
lessmsi patch-uac input.msi patched.msi
lessmsi set-prop input.msi edited.msi ProductVersion 2.0.0
lessmsi replace-file input.msi patched.msi README.txt new_readme.txt
lessmsi recompress input.msi smaller.msi

# Open in native Win32 GUI (Windows)
lessmsi o package.msi
```

---

## Building from Source

### Linux / macOS Native (GCC / Clang)

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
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
