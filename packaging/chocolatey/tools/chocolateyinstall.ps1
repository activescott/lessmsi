$ErrorActionPreference = 'Stop'

$toolsDir = Split-Path -Parent $MyInvocation.MyCommand.Definition

$packageArgs = @{
    packageName    = 'lessmsi'
    unzipLocation  = $toolsDir
    url            = 'https://github.com/testednation/lessmsi/releases/download/v3.3.0/lessmsi-3.3.0-win32-portable.zip'
    checksum       = 'b987e0ae6d2f55da94bb0b3f28e213951a3556f608d64847f2a3b2cbc3d7ff9c'
    checksumType   = 'sha256'
    url64bit       = 'https://github.com/testednation/lessmsi/releases/download/v3.3.0/lessmsi-3.3.0-win64-portable.zip'
    checksum64     = 'b31a15720d26494bc6d19c19ed795793fde017a17a3bb5c20a4ae73c497f3d4b'
    checksumType64 = 'sha256'
}

Install-ChocolateyZipPackage @packageArgs
