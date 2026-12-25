$ErrorActionPreference = 'Stop'

$toolsDir = Split-Path -Parent $MyInvocation.MyCommand.Definition

$packageArgs = @{
    packageName    = 'lessmsi'
    unzipLocation  = $toolsDir
    url            = 'https://github.com/testednation/lessmsi/releases/download/v3.1.0/lessmsi-3.1.0-win32-portable.zip'
    checksum       = 'REPLACE_WITH_WIN32_ZIP_SHA256'
    checksumType   = 'sha256'
    url64bit       = 'https://github.com/testednation/lessmsi/releases/download/v3.1.0/lessmsi-3.1.0-win64-portable.zip'
    checksum64     = 'REPLACE_WITH_WIN64_ZIP_SHA256'
    checksumType64 = 'sha256'
}

Install-ChocolateyZipPackage @packageArgs
