<#
.SYNOPSIS
Installs the toolchain that builds and tests lessmsi on a fresh Windows Server 2022 host.

.DESCRIPTION
Provisions a Windows build host (the win-test VM) so lessmsi can be built with
msbuild and tested with xunit outside AppVeyor. It installs pinned versions of
Git, GitHub CLI, Visual Studio Build Tools 2022 17.14 (MSBuild, Roslyn and the
targeting pack and SDK for .NET Framework 4.8), the .NET SDK, WiX Toolset, NuGet
and Chocolatey (the UpdateChocolatey target in lessmsi.msbuild runs choco pack).

Every download is checked against a pinned hash before it runs. A hash mismatch
deletes the file and stops the script before anything is installed from it.
Installers are downloaded to C:\ProgramData\windows-dev-setup. The script also
adds the MSBuild, WiX and NuGet folders to the machine PATH.

It is idempotent: each step is skipped when its tool is already at the pinned
version, so a second run prints "unchanged" for each tool and "nothing changed".
It holds no credentials and does not create or change user accounts.

.EXAMPLE
# From an administrator PowerShell, in a clone of this repository:
powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\windows-dev-setup.ps1

Over SSH, log in as an account in the Administrators group and run the same command.

.NOTES
Requirements: Windows PowerShell 5.1 or later, an elevated session (the script
throws before installing anything if it is not elevated), and internet access
to github.com, download.visualstudio.microsoft.com, builds.dotnet.microsoft.com
and dist.nuget.org.
The script takes no parameters.

Output: one line per tool ("unchanged" or "installing"), then a "check" line
per tool with the version found. Exit code 0 means every tool checked out.
Exit code 1 means a tool is MISSING after setup; read the output above it, fix
the cause and rerun. An installer failure or a hash mismatch throws instead.
If an installer asks for a reboot, the script says so at the end: restart
Windows before building.

After it succeeds, open a new session (so the PATH change applies), clone
lessmsi, build it as appveyor.yml does and run the tests with the xunit console runner:
  msbuild .\src\.build\lessmsi.msbuild /p:TheVersion=0.0.1
  & .\src\packages\xunit.runner.console.2.1.0\tools\xunit.console.x86.exe .\src\.deploy\LessMsi.Tests.dll
#>
#Requires -Version 5.1

$ErrorActionPreference = 'Stop'
# Invoke-WebRequest in Windows PowerShell 5.1 is many times slower with the progress bar on.
$ProgressPreference = 'SilentlyContinue'
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12

$principal = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    throw 'windows-dev-setup.ps1 must run elevated: nothing was installed. Rerun it from an administrator PowerShell.'
}

$downloads = Join-Path $env:ProgramData 'windows-dev-setup'
# Anything a non-admin can write here could be swapped in after the hash check and then run elevated.
function Get-OwnerSid([string]$Path) { (Get-Acl -LiteralPath $Path).GetOwner([Security.Principal.SecurityIdentifier]).Value }
if (Test-Path $downloads) {
    $paths = @($downloads) + @(Get-ChildItem -Force -Recurse $downloads | ForEach-Object FullName)
    $untrusted = @($paths | Where-Object { (Get-OwnerSid $_) -notin 'S-1-5-32-544', 'S-1-5-18' })
    if ((Get-OwnerSid $downloads) -ne 'S-1-5-32-544' -or $untrusted) { Remove-Item -Recurse -Force $downloads }
}
New-Item -ItemType Directory -Force $downloads | Out-Null
& icacls.exe $downloads /setowner '*S-1-5-32-544' /inheritance:r /grant:r '*S-1-5-18:(OI)(CI)F' '*S-1-5-32-544:(OI)(CI)F' | Out-Null
if ($LASTEXITCODE -ne 0) { throw "icacls could not lock down $downloads (exit $LASTEXITCODE). Nothing was installed." }
$changed = @()
$rebootNeeded = $false

$gitExe = 'C:\Program Files\Git\cmd\git.exe'
$ghExe = 'C:\Program Files\GitHub CLI\gh.exe'
$vswhere = 'C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe'
$vsPath = 'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools'
$vsComponents = 'Microsoft.VisualStudio.Workload.MSBuildTools', 'Microsoft.VisualStudio.Component.Roslyn.Compiler',
    'Microsoft.Net.Component.4.8.TargetingPack', 'Microsoft.Net.Component.4.8.SDK'
$wixDir = 'C:\Program Files (x86)\WiX Toolset v3.14\bin'
$nugetDir = 'C:\Program Files\NuGet'
$nugetSha256 = '92DBED160DDEE0F64B901E907439E021211B428E57C089ECC12FC38DCC4BD9A5'
$chocoExe = 'C:\ProgramData\chocolatey\bin\choco.exe'

function Get-Download([string]$Url, [string]$Name, [string]$Algorithm, [string]$Hash) {
    $path = Join-Path $downloads $Name
    $partial = "$path.partial"
    if (-not (Test-Path $path)) {
        if (Test-Path $partial) { Remove-Item $partial }
        try { Invoke-WebRequest -UseBasicParsing -TimeoutSec 600 -Uri $Url -OutFile $partial }
        catch {
            if (Test-Path $partial) { Remove-Item $partial }
            throw "Downloading $Url failed: $($_.Exception.Message) Nothing was installed. Check the network and rerun this script."
        }
        $received = $partial
    } else { $received = $path }
    $actual = (Get-FileHash -Algorithm $Algorithm $received).Hash
    if ($actual -ne $Hash) {
        Remove-Item $received
        throw "$Name from $Url has $Algorithm $actual, expected $Hash. The file was deleted and nothing was installed from it. Rerun once in case the download was cut short; if it fails again, check the vendor's release page before changing the pin."
    }
    if ($received -eq $partial) { Move-Item $partial $path }
    $path
}

function Invoke-Installer([string]$File, [string]$Arguments) {
    $process = Start-Process -FilePath $File -ArgumentList $Arguments -Wait -PassThru
    if ($process.ExitCode -eq 3010) { $script:rebootNeeded = $true }
    elseif ($process.ExitCode -ne 0) {
        throw "$File $Arguments exited with $($process.ExitCode). Read the installer's log under $env:TEMP, fix the cause and rerun this script."
    }
}

function Install-Step([string]$Name, [scriptblock]$Test, [scriptblock]$Install) {
    if (& $Test) { Write-Output "unchanged  $Name"; return }
    Write-Output "installing $Name"
    & $Install
    if (-not (& $Test)) { throw "$Name is still missing after its installer ran. Read the output above, fix the cause and rerun this script." }
    $script:changed += $Name
}

function Test-VsBuildTool {
    if (-not (Test-Path $vswhere)) { return $false }
    $found = & $vswhere -products Microsoft.VisualStudio.Product.BuildTools -version '[17.14,17.15)' -requires $vsComponents -property installationPath
    [bool]$found
}

Install-Step -Name 'Git 2.56.1.windows.2' -Test {
    (Test-Path $gitExe) -and ((& $gitExe --version) -eq 'git version 2.56.1.windows.2')
} -Install {
    $file = Get-Download -Url 'https://github.com/git-for-windows/git/releases/download/v2.56.1.windows.2/Git-2.56.1.2-64-bit.exe' `
        -Name 'Git-2.56.1.2-64-bit.exe' -Algorithm SHA256 -Hash '4666c08263a3d9e2b2631cc27a4b4b4fac67ce9815470b8fe10219dc09bd8b1f'
    Invoke-Installer $file '/VERYSILENT /NORESTART /NOCANCEL /SP- /SUPPRESSMSGBOXES'
}

Install-Step -Name 'GitHub CLI 2.106.1' -Test {
    (Test-Path $ghExe) -and (@(& $ghExe --version)[0] -like 'gh version 2.106.1 *')
} -Install {
    $file = Get-Download -Url 'https://github.com/cli/cli/releases/download/v2.106.1/gh_2.106.1_windows_amd64.msi' `
        -Name 'gh_2.106.1_windows_amd64.msi' -Algorithm SHA256 -Hash '0be401e485c1be981fc0c01fda32f2582efeb0d002e5598b297b5ebb948482ed'
    Invoke-Installer 'msiexec.exe' "/i `"$file`" /qn /norestart"
}

# The aka.ms/vs/17/release bootstrapper redirects to this fixed-version URL; Microsoft puts the file's SHA-256 in its path.
Install-Step -Name 'Visual Studio Build Tools 2022 17.14 with the .NET Framework 4.8 targeting pack' -Test { Test-VsBuildTool } -Install {
    $file = Get-Download -Url 'https://download.visualstudio.microsoft.com/download/pr/b56fea77-2133-4e37-9404-fb00a1e401b8/93badd0a5cd03cf0cd91b881a9c2e1f7513b5e7a8a698a2468bc2fa8b3de4f96/vs_BuildTools.exe' `
        -Name 'vs_BuildTools.exe' -Algorithm SHA256 -Hash '93badd0a5cd03cf0cd91b881a9c2e1f7513b5e7a8a698a2468bc2fa8b3de4f96'
    $adds = ($vsComponents | ForEach-Object { "--add $_" }) -join ' '
    Invoke-Installer $file "--quiet --wait --norestart --nocache --installPath `"$vsPath`" $adds"
}

Install-Step -Name '.NET SDK 10.0.405' -Test { Test-Path 'C:\Program Files\dotnet\sdk\10.0.405\dotnet.dll' } -Install {
    $file = Get-Download -Url 'https://builds.dotnet.microsoft.com/dotnet/Sdk/10.0.405/dotnet-sdk-10.0.405-win-x64.exe' `
        -Name 'dotnet-sdk-10.0.405-win-x64.exe' -Algorithm SHA512 -Hash 'ec357d38b3fdc215d7742902d40253b4927384c765abe0e3e066d42e0641b7bd7aa05f0b76bf1e8887e7fcb2d8796abea447c87d245c7b801262f4a354af8be3'
    Invoke-Installer $file '/install /quiet /norestart'
}

# WiX publishes no hash for 3.14.1; this pins the SHA-256 of the release asset as downloaded on 2026-12-09.
# The binaries zip is used because the wix314.exe installer needs .NET Framework 3.5, which Server 2022 lacks.
Install-Step -Name 'WiX Toolset 3.14.1' -Test {
    (Test-Path "$wixDir\candle.exe") -and ((Get-Item "$wixDir\candle.exe").VersionInfo.FileVersion -eq '3.14.1.8722')
} -Install {
    $file = Get-Download -Url 'https://github.com/wixtoolset/wix3/releases/download/wix3141rtm/wix314-binaries.zip' `
        -Name 'wix314-binaries.zip' -Algorithm SHA256 -Hash '6AC824E1642D6F7277D0ED7EA09411A508F6116BA6FAE0AA5F2C7DAA2FF43D31'
    if (Test-Path $wixDir) { Remove-Item -Recurse -Force $wixDir }
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    [IO.Compression.ZipFile]::ExtractToDirectory($file, $wixDir)
}

# NuGet publishes no hash for nuget.exe; this pins the SHA-256 of the Microsoft-signed 6.14.0 download.
Install-Step -Name 'NuGet 6.14.0' -Test {
    (Test-Path "$nugetDir\nuget.exe") -and ((Get-FileHash -Algorithm SHA256 "$nugetDir\nuget.exe").Hash -eq $nugetSha256)
} -Install {
    $file = Get-Download -Url 'https://dist.nuget.org/win-x86-commandline/v6.14.0/nuget.exe' -Name 'nuget.exe' -Algorithm SHA256 -Hash $nugetSha256
    New-Item -ItemType Directory -Force $nugetDir | Out-Null
    Copy-Item -Force $file "$nugetDir\nuget.exe"
}

# The UpdateChocolatey target in lessmsi.msbuild runs `choco pack` and fails the build without it.
Install-Step -Name 'Chocolatey 2.7.5' -Test {
    (Test-Path $chocoExe) -and ((& $chocoExe --version) -eq '2.7.5')
} -Install {
    $file = Get-Download -Url 'https://github.com/chocolatey/choco/releases/download/2.7.5/chocolatey.2.7.5.nupkg' `
        -Name 'chocolatey.2.7.5.zip' -Algorithm SHA256 -Hash 'f86f99a18d236c2f99e6f67a20be7adc65c6c7756bf6cf3b43759e7ec0aa5839'
    $unpacked = Join-Path $downloads 'chocolatey.2.7.5'
    if (Test-Path $unpacked) { Remove-Item -Recurse -Force $unpacked }
    Expand-Archive -Path $file -DestinationPath $unpacked
    & "$unpacked\tools\chocolateyInstall.ps1"
}

$environmentKey = 'HKLM:\SYSTEM\CurrentControlSet\Control\Session Manager\Environment'
foreach ($dir in "$vsPath\MSBuild\Current\Bin", $wixDir, $nugetDir) {
    $machinePath = (Get-Item $environmentKey).GetValue('Path', '', 'DoNotExpandEnvironmentNames')
    if (($machinePath -split ';') -notcontains $dir) {
        Set-ItemProperty $environmentKey -Name Path -Type ExpandString -Value ($machinePath.TrimEnd(';') + ';' + $dir)
        $changed += "PATH += $dir"
    }
}
$env:Path = [Environment]::GetEnvironmentVariable('Path', 'Machine')

$missing = @()
$checks = [ordered]@{
    'git'                   = { git --version }
    'gh'                    = { @(gh --version)[0] }
    'msbuild'               = { @(msbuild -version -nologo)[-1] }
    '.NET 4.8 ref assembly' = { (Get-Item 'C:\Program Files (x86)\Reference Assemblies\Microsoft\Framework\.NETFramework\v4.8\mscorlib.dll').FullName }
    'dotnet'                = { dotnet --version }
    'candle'                = { (Get-Command candle.exe).FileVersionInfo.FileVersion }
    'nuget'                 = { (nuget help)[0] }
    'choco'                 = { choco --version }
}
foreach ($name in $checks.Keys) {
    try { $version = & $checks[$name] } catch { $version = $null }
    if ($version) { Write-Output "check      $name $version" }
    else { Write-Output "MISSING    $name"; $missing += $name }
}

if ($changed) { Write-Output "changed: $($changed -join ', ')" } else { Write-Output 'nothing changed' }
if ($rebootNeeded) { Write-Output 'An installer asked for a reboot: restart Windows before building.' }
if ($missing) {
    Write-Output "Missing after setup: $($missing -join ', '). Read the output above, fix the cause and rerun this script."
    exit 1
}
