$ErrorActionPreference = 'Stop'

$toolsDir = Split-Path -Parent $MyInvocation.MyCommand.Definition

$packageArgs = @{
    packageName    = 'lessmsi'
    unzipLocation  = $toolsDir
    url            = 'https://github.com/testednation/lessmsi/releases/download/v3.1.0/lessmsi-3.1.0-win32-portable.zip'
    checksum       = '40201f3a43a24c0bd39bd08232e028e45ff3f1662920b69143f58b79ce123f8e'
    checksumType   = 'sha256'
    url64bit       = 'https://github.com/testednation/lessmsi/releases/download/v3.1.0/lessmsi-3.1.0-win64-portable.zip'
    checksum64     = '3362ba9946892cfc37a83686a0ee8aac26b01a6f080067dcde1a8104bdaded7a'
    checksumType64 = 'sha256'
}

Install-ChocolateyZipPackage @packageArgs
