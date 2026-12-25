<#
.SYNOPSIS
    Registers or unregisters LessMSI Windows Explorer context menus (classic + Windows 11).
.DESCRIPTION
    Supports both per-user HKCU classic right-click entries (works immediately on Windows 7/8/10/11
    with zero admin privileges, including "Show more options" on Windows 11) and optional sparse
    MSIX package registration on Windows 11 (build 22000+) when a signed sparse package is present.
.EXAMPLE
    .\register-win11-menu.ps1
    .\register-win11-menu.ps1 -Uninstall
#>
[CmdletBinding()]
param(
    [string]$InstallDir = (Split-Path -Parent $PSScriptRoot),
    [switch]$Uninstall,
    [switch]$UseSparseMsix
)

$ErrorActionPreference = "Stop"

$cliExe = Join-Path $InstallDir "lessmsi.exe"
$guiExe = Join-Path $InstallDir "lessmsi-gui.exe"
$helperExe = Join-Path $InstallDir "AddWindowsExplorerShortcut.exe"

if (-not $Uninstall) {
    if (-not (Test-Path $cliExe)) {
        throw "lessmsi.exe not found in '$InstallDir'. Pass -InstallDir <path>."
    }

    if (Test-Path $helperExe) {
        Write-Host "Registering Explorer context menus via AddWindowsExplorerShortcut.exe..."
        & $helperExe /install
    } else {
        Write-Host "Registering per-user Explorer context menus in HKCU..."
        $targets = @(
            "HKCU:\Software\Classes\Msi.Package\shell",
            "HKCU:\Software\Classes\SystemFileAssociations\.msi\shell",
            "HKCU:\Software\Classes\SystemFileAssociations\.msm\shell",
            "HKCU:\Software\Classes\SystemFileAssociations\.msp\shell"
        )
        foreach ($base in $targets) {
            $extKey = Join-Path $base "LessMSIExtract"
            New-Item -Path "$extKey\command" -Force | Out-Null
            Set-ItemProperty -Path $extKey -Name "(Default)" -Value "Extract with &LessMSI"
            Set-ItemProperty -Path $extKey -Name "Icon" -Value "`"$guiExe`",0"
            Set-ItemProperty -Path "$extKey\command" -Name "(Default)" -Value "`"$cliExe`" x `"%1`" `"%1_extracted\`""

            $openKey = Join-Path $base "LessMSIOpen"
            New-Item -Path "$openKey\command" -Force | Out-Null
            Set-ItemProperty -Path $openKey -Name "(Default)" -Value "Open with LessMSI &GUI"
            Set-ItemProperty -Path $openKey -Name "Icon" -Value "`"$guiExe`",0"
            Set-ItemProperty -Path "$openKey\command" -Name "(Default)" -Value "`"$guiExe`" `"%1`""
        }
    }

    if ($UseSparseMsix) {
        $manifest = Join-Path $PSScriptRoot "AppxManifest.xml"
        if ([Environment]::OSVersion.Version.Build -lt 22000) {
            Write-Warning "Sparse MSIX top-level menus require Windows 11 (build 22000+)."
        } elseif (Test-Path $manifest) {
            Write-Host "Registering Windows 11 sparse MSIX package identity..."
            Add-AppxPackage -Register $manifest -ExternalLocation $InstallDir
        }
    }

    Write-Host "LessMSI Explorer integration registered successfully."
} else {
    if (Test-Path $helperExe) {
        & $helperExe /uninstall
    }
    $pkg = Get-AppxPackage -Name "testednation.LessMSI.ShellExtension" -ErrorAction SilentlyContinue
    if ($pkg) {
        Remove-AppxPackage -Package $pkg.PackageFullName
    }
    Write-Host "LessMSI Explorer integration removed."
}
