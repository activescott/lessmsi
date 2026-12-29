<p align="center">
  <img src="resources/LessmsiIcon.png" alt="LessMSI Icon" width="112" height="112">
</p>

# LessMSI 3.3.0 — Native C/C++ Edition & Drop-In MSI Service Replacement

A fast, zero-dependency **native C/C++** toolkit with a cross-platform CLI (`lessmsi`), **drop-in `msiexec.exe` replacement** (`lessmsi-exec.exe`), **native replacement Windows Service** (`lessmsi-service.exe`), **drop-in app-local `msi.dll` C-API shim** (`lessmsi-msi.dll`), stable C ABI shared library (`liblessmsi` / `lessmsi.dll`), **Windows Explorer Shell Namespace Extension** (`lessmsi-nse.dll`), and **Fluent-styled native Win32 GUI** (`lessmsi-gui.exe`) to **directly install, uninstall, browse, inspect, security-audit, diff, verify, extract, and edit** Windows Installer (`.msi`), Merge Module (`.msm`), Patch (`.msp`), and Transform (`.mst`) packages.

![LessMSI 3.3.0 Dark Mode UI](screenshots/lessmsi-gui-dark.png)

> **Pure Native C++17**: Self-contained OLE2/CFBF structured storage reader & writer, MSI relational database parser & writer, MS-CAB decompressor (NONE, MSZIP, **Quantum**, LZX, multi-volume spanning sets) + MSZIP compressor, and full MSI Condition/Directory/Registry/Shortcut/CustomAction direct installer. Zero `.NET Framework`, `msi.dll`, or external `mspack.dll` runtime dependencies. The legacy C# implementation is preserved under [`legacy-csharp/`](legacy-csharp/).

---

## Highlights in 3.3.0

### Drop-In Windows Installer (`msiserver` / `msiexec` / `msi.dll`) Replacement Suite
- **Direct MSI Install & Uninstall Engine (`MsiDirectInstaller`)**: Installs and uninstalls `.msi` packages **directly without the Windows Installer Service (`msiserver`)** — evaluates MSI `Condition` expressions, expands formatted strings (`[Property]`, `[#FileKey]`, `[~]`, `[%Env]`), resolves `Directory`/`Feature`/`Component` trees, extracts CAB/loose files + `CreateFolder` + `DuplicateFile`, writes `Registry` keys, creates Start Menu/Desktop `.lnk` shortcuts, updates `Environment` & `IniFile`, runs standard EXE/script `CustomAction`s natively, registers Add/Remove Programs (`Uninstall`) entries, and saves JSON install receipts for clean `/x` uninstallation.
- **Drop-In `msiexec.exe` Replacement (`lessmsi-exec.exe`)**: Parses standard `msiexec` flags (`/i`, `/x`, `/a`, `/f*`, `/qn`, `/qb`, `/passive`, `/norestart`, `/l*v <log>`, `TARGETDIR=...`, `INSTALLDIR=...`, `ALLUSERS=1`, `PROPERTY=VALUE`) plus `--per-user` (no-UAC redirect to `HKCU` & `%LocalAppData%\Programs`), `--no-custom-actions`, `--portable-install <dir>` (sandboxed install with `.reg` sidecar), `--dry-run`, `--via-service`, and `--list-installed`.
- **Native Replacement Service (`lessmsi-service.exe` / `LessMSIService`)**: Win32 Service exposing a serialized named-pipe queue (`\\.\pipe\LessMSIService`) mirroring `msiserver` concurrency serialization (`--install-service`, `--start-service`, `--stop-service`, `--uninstall-service`, `--console`).
- **Drop-In App-Local `msi.dll` Shim (`lessmsi-msi.dll`)**: Exports 36 undecorated Windows Installer C-API functions (`MsiInstallProductW/A`, `MsiConfigureProductW`, `MsiQueryProductStateW/A`, `MsiGetProductInfoW/A`, `MsiEnumProductsW/A`, `MsiOpenDatabaseW/A`, `MsiDatabaseOpenViewW/A`, `MsiViewExecute`, `MsiViewFetch`, `MsiRecordGetStringW/A`, `MsiOpenPackageW`, `MsiGetPropertyW`, `MsiGetSummaryInformationW`, etc.) — rename to `msi.dll` beside any app or Wine prefix.
- **Reversible `.msi` Shell Takeover & GUI Direct Install**: Take over `.msi` double-click Install/Uninstall cleanly via GUI **Preferences -> Set LessMSI as .msi Direct Installer**, `AddWindowsExplorerShortcut install-msi-handler --per-user`, or the Inno Setup optional task (100% reversible without touching `System32`).

### Windows Explorer Shell Namespace Extension (`lessmsi-nse.dll`), Fluent Win32 UI & Zero Mojibake (3.2.0+)
- **Browse `.msi`/`.msm`/`.msp` as Virtual Folders in Windows Explorer**: Native icons, sorting, tooltips, drag-and-drop / `Ctrl+C` copy out of Explorer, plus live virtual `_Tables/*.csv`, `_Streams/*`, `_Registry.reg`, and `_Audit.txt`.
- **Modern Fluent Win32 UI & Multi-Res Icon**: Per-Monitor DPI scaling, painted header banner with 7-size Fluent icon, custom underline tab bar, owner-drawn buttons, dark ListView headers, color-coded Security Audit severities, shell icons, and draggable splitter.
- **Zero-Mojibake UTF-8 Everywhere**: Global `/utf-8` on MSVC and `-finput-charset=UTF-8` on GCC/MinGW, UTF-8 `activeCodePage` manifest, `#pragma code_page(65001)` in RC scripts, and codepage-0 UTF-8 preservation.
- **Full Inspection, Diff, Audit, Editing & Ecosystem (3.1.0+)**: `ls --json`, `l --json`, `dump-tables`, `reg`, `xb`, `test`, `audit`, `diff`, `mst`, `patch-uac`, `set-prop`, `replace-file`, `recompress`, Quantum CAB, multi-threaded streaming extraction, C ABI (`lessmsi_c.h`), macOS Universal (`arm64` + `x86_64`), Linux x86_64, and Winget/Scoop/Chocolatey/Homebrew manifests.

---

## Downloads

Prebuilt binaries (Windows x64/x86 portable ZIPs + Inno Setup `lessmsi-3.3.0-setup.exe`, macOS Universal `.tar.gz`, Linux x86_64 `.tar.gz`, `lessmsi-exec.exe`, `lessmsi-service.exe`, `lessmsi-msi.dll`, `lessmsi-nse.dll`, C ABI shared libraries + headers, and `SHA256SUMS.txt`) are published on [GitHub Releases](https://github.com/testednation/lessmsi/releases/tag/v3.3.0).

---

## Usage

```bash
# Drop-In msiexec Replacement (Direct Install / Uninstall / Admin Extract — No msiserver!)
lessmsi-exec /i installer.msi /qn /l*v install.log
lessmsi-exec /i installer.msi --per-user                         # No-admin HKCU + LocalAppData install
lessmsi-exec /i installer.msi --portable-install C:\Apps\MyApp   # Sandboxed install + .reg sidecar
lessmsi-exec /x {PRODUCT-CODE-GUID} /qn                          # Clean receipt-based uninstall
lessmsi-exec /a installer.msi TARGETDIR=C:\Extracted             # Administrative layout extract
lessmsi-exec --list-installed

# Optional Windows Service & Reversible .msi Handler Takeover (Windows)
lessmsi-service.exe --install-service --start-service
lessmsi-exec /i installer.msi --via-service
AddWindowsExplorerShortcut.exe install-msi-handler --per-user    # Take over .msi double-click Install
AddWindowsExplorerShortcut.exe uninstall-msi-handler --per-user  # Restore default Windows handler

# Extraction, Shell Browsing, Inspection, Audit, Diff & Editing
lessmsi x --layout=msiexec --recursive --threads 4 package.msi out/
lessmsi install package.msi --portable-install ./sandbox
lessmsi uninstall package.msi
lessmsi browse package.msi                    # Open as virtual folder in Windows Explorer
lessmsi ls --json package.msi                 # List files as JSON
lessmsi reg package.msi > keys.reg            # Export Registry table to .reg
lessmsi test --json package.msi               # In-memory CAB + SHA-256 + MsiFileHash check
lessmsi audit --extract-scripts scripts/ package.msi
lessmsi diff --hash v1.msi v2.msi
lessmsi patch-uac input.msi patched.msi
lessmsi recompress input.msi smaller.msi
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
