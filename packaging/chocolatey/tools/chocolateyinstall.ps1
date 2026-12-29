$ErrorActionPreference = 'Stop'

$toolsDir = Split-Path -Parent $MyInvocation.MyCommand.Definition

$packageArgs = @{
    packageName    = 'lessmsi'
    unzipLocation  = $toolsDir
    url            = 'https://github.com/testednation/lessmsi/releases/download/v3.4.0/lessmsi-3.4.0-win32-portable.zip'
    checksum       = 'a94fbd57bf325d24f508e3ddf6db2c44a403d1521f779ed13191e9c57055e008'
    checksumType   = 'sha256'
    url64bit       = 'https://github.com/testednation/lessmsi/releases/download/v3.4.0/lessmsi-3.4.0-win64-portable.zip'
    checksum64     = '71f14634c1012086fca2e90f3da9eeede1436d847ed65be10b04d5f563309bf9'
    checksumType64 = 'sha256'
}

Install-ChocolateyZipPackage @packageArgs
