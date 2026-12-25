# LessMSI 3.1.0 — Native C/C++ Edition

A fast, zero-dependency **native C/C++** toolkit with a cross-platform CLI (`lessmsi`), stable C ABI shared library (`liblessmsi` / `lessmsi.dll`), and native Win32 GUI (`lessmsi-gui.exe`) to **inspect, security-audit, diff, verify, extract, and edit** Windows Installer (`.msi`), Merge Module (`.msm`), Patch (`.msp`), and Transform (`.mst`) packages.

> **Pure Native C++17**: Self-contained OLE2/CFBF structured storage reader & writer, MSI relational database parser & writer, and MS-CAB decompressor (NONE, MSZIP, **Quantum**, LZX, multi-volume spanning sets) + MSZIP CAB compressor. Zero `.NET Framework`, `msi.dll`, or external `mspack.dll` runtime dependencies. The legacy C# implementation is preserved under [`legacy-csharp/`](legacy-csharp/).

---

## Highlights in 3.1.0

### Inspection, Export, Diff & Security Auditing
- **JSON & Structured Listing (`ls`, `l`, `s`, `dump-tables`)** ([#181](https://github.com/activescott/lessmsi/issues/181), [#45](https://github.com/activescott/lessmsi/issues/45)): List package files (`lessmsi ls --json`), query individual tables as CSV or JSON (`lessmsi l --json -t Property`), or export every MSI table at once (`lessmsi dump-tables --json`).
- **Registry `.reg` Export (`reg`)** ([#54](https://github.com/activescott/lessmsi/issues/54)): Export the MSI `Registry` table to standard `Windows Registry Editor Version 5.00` `.reg` format with automatic `[Property]` expansion and proper `dword:` / `hex:` / `hex(2):` / `hex(7):` value typing.
- **Direct Binary & Icon Extraction (`xb`)** ([#20](https://github.com/activescott/lessmsi/issues/20)): Extract all `Binary` and `Icon` table OLE streams directly from any MSI.
- **In-Memory Integrity Verification (`test`)**: Decompresses every CAB entry in memory without writing to disk, computes **SHA-256** and **MD5** digests, and verifies against the MSI `MsiFileHash` table.
- **Security & CustomAction Audit (`audit`)** ([#2](https://github.com/activescott/lessmsi/issues/2)): Decodes every `CustomAction` type/flag, flags `NoImpersonate` (elevated SYSTEM) and deferred script actions, verifies Authenticode `MsiDigitalSignatureEx` / `MsiFileHash` presence, checks directory graph safety, and optionally dumps inline/binary VBScript/JScript/PowerShell scripts (`--extract-scripts <dir>`).
- **MSI Package Diff (`diff`)**: Compare two `.msi`/`.msm` versions across files, sizes, versions, properties, registry entries, and CustomActions (with optional `--hash` SHA-256 content diff and `--json` output).
- **Transform Inspector (`mst`)**: Inspect standalone `.mst` transforms or every embedded transform substorage inside `.msp` patches.

### MSI Editing & Repacking (Pure C++ CFBF v3 & MSZIP Writers)
- **UAC / `NoImpersonate` Patcher (`patch-uac`)** ([#2](https://github.com/activescott/lessmsi/issues/2)): Clears `msidbCustomActionTypeNoImpersonate` (`0x0800`) flags in the `CustomAction` table so restricted/non-admin environments can inspect or run installers safely.
- **Property Editor (`set-prop`)**: Update or insert any `Property` table entry (e.g., `ProductVersion`, `ALLUSERS`) directly inside an MSI without Microsoft Orca.
- **In-Place File Replacement (`replace-file`)** ([#110](https://github.com/activescott/lessmsi/issues/110)): Replace a file inside an embedded CAB and automatically update its `File.FileSize` entry.
- **MSI Recompression (`recompress`)** ([#151](https://github.com/activescott/lessmsi/issues/151)): Rebuilds embedded CABs with MSZIP compression and compacts CFBF storage streams.

### Engine, CLI & Native Win32 GUI Upgrades
- **Pure C++ Quantum CAB Decompressor** (`0x0002`), **low-memory streaming extraction**, and **multi-threaded parallel folder decompression** (`--threads N`).
- **`msiexec /a` Directory Layout (`--layout=msiexec`)** ([#290](https://github.com/activescott/lessmsi/issues/290)): Expands standard MSI folder tokens (`ProgramFilesFolder` -> `Program Files`, `SystemFolder` -> `System32`, etc.) and strips the `SourceDir/` wrapper.
- **Recursive Nested Extraction (`--recursive`)** & **Batch Mode (`--batch`)** ([#27](https://github.com/activescott/lessmsi/issues/27)): Automatically unpacks nested `.msi`/`.cab` payloads and extracts multiple packages in one command.
- **Upgraded Native Win32 GUI (`lessmsi-gui.exe`)**:
  - **Split-pane Directory TreeView** synchronized with the checkable file list ([#50](https://github.com/activescott/lessmsi/issues/50)).
  - **Clickable Column Sorting** on Name, Directory, Size, and Version ([#57](https://github.com/activescott/lessmsi/issues/57)).
  - **Inline Text/Hex Stream Preview** on the Streams tab ([#34](https://github.com/activescott/lessmsi/issues/34)).
  - **Security Audit Tab** + **Tools Menu** (Export `.reg`, Dump All Tables, Extract Binary/Icons, Verify Integrity, Patch UAC, Recompress MSI) + **Multi-File Drag-and-Drop** + Dark Mode (`Ctrl+D`, [#242](https://github.com/activescott/lessmsi/issues/242)).
- **C ABI Shared Library** (`liblessmsi.so` / `liblessmsi.dylib` / `lessmsi.dll` + [`include/lessmsi/lessmsi_c.h`](include/lessmsi/lessmsi_c.h)) ([#69](https://github.com/activescott/lessmsi/issues/69)) for Python `ctypes`, Rust, Go, C#, and PowerShell.
- **Cross-Platform & Package Ecosystem**: Native **Windows x64/x86**, **macOS Universal (`arm64` + `x86_64`)** ([#3](https://github.com/activescott/lessmsi/issues/3)), and **Linux x86_64** binaries, Windows 11 sparse MSIX context menu ([`packaging/win11-context-menu/`](packaging/win11-context-menu/)), and Winget / Scoop / Chocolatey / Homebrew manifests under [`packaging/`](packaging/).

---

## Downloads

Prebuilt binaries (Windows x64/x86 portable ZIPs + Inno Setup `lessmsi-3.1.0-setup.exe`, macOS Universal `.tar.gz`, Linux x86_64 `.tar.gz`, C ABI shared libraries + headers, and `SHA256SUMS.txt`) are published on [GitHub Releases](https://github.com/testednation/lessmsi/releases/tag/v3.1.0).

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

### C ABI Shared Library Example (Python `ctypes`)

```python
import ctypes, json

lib = ctypes.CDLL("./liblessmsi.so")  # or liblessmsi.dylib / lessmsi.dll
lib.lessmsi_open.argtypes = [ctypes.c_char_p, ctypes.c_char_p, ctypes.c_size_t]
lib.lessmsi_open.restype = ctypes.c_void_p
lib.lessmsi_list_files_json_alloc.argtypes = [ctypes.c_void_p, ctypes.c_int]
lib.lessmsi_list_files_json_alloc.restype = ctypes.c_void_p
lib.lessmsi_free_string.argtypes = [ctypes.c_void_p]
lib.lessmsi_close.argtypes = [ctypes.c_void_p]

err = ctypes.create_string_buffer(256)
h = lib.lessmsi_open(b"installer.msi", err, 256)
ptr = lib.lessmsi_list_files_json_alloc(h, 1)  # msiexec_layout=1
files = json.loads(ctypes.cast(ptr, ctypes.c_char_p).value.decode())
lib.lessmsi_free_string(ptr)
lib.lessmsi_close(h)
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
