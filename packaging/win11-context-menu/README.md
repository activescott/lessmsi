# Windows 11 & Classic Explorer Context Menu Integration

LessMSI 3.1.0 ships two complementary Explorer integration options:

1. **Zero-Elevation Per-User Context Menu (Windows 7 / 8 / 10 / 11)**
   Run `AddWindowsExplorerShortcut.exe /install` or `.\register-win11-menu.ps1` to register:
   - **Extract with LessMSI** on `.msi`, `.msm`, and `.msp` files
   - **Open with LessMSI GUI** on `.msi`, `.msm`, and `.msp` files

   Uses `HKCU\Software\Classes` (no UAC prompt required; fixes #214).

2. **Windows 11 Sparse MSIX Top-Level Context Menu**
   `AppxManifest.xml` provides the Windows 11 (`>= 10.0.22000`) sparse package identity manifest.
   With Developer Mode enabled (or a locally trusted code-signing certificate), register with:

   ```powershell
   .\register-win11-menu.ps1 -UseSparseMsix
   ```

   To remove all registrations cleanly:

   ```powershell
   .\register-win11-menu.ps1 -Uninstall
   ```
