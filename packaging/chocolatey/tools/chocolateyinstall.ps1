$ErrorActionPreference = 'Stop'

$toolsDir = Split-Path -Parent $MyInvocation.MyCommand.Definition

$packageArgs = @{
    packageName    = 'lessmsi'
    unzipLocation  = $toolsDir
    url            = 'https://github.com/testednation/lessmsi/releases/download/v3.2.0/lessmsi-3.2.0-win32-portable.zip'
    checksum       = 'a7336b2e0050ab2c45fb36e39333fc4e2d62eb5791cd30b41372aa6feb5b8f2f'
    checksumType   = 'sha256'
    url64bit       = 'https://github.com/testednation/lessmsi/releases/download/v3.2.0/lessmsi-3.2.0-win64-portable.zip'
    checksum64     = 'b0d35e0c1b5dee3a1a57bd6db39e67ff22fdb38b4c3516cacccd576921b77037'
    checksumType64 = 'sha256'
}

Install-ChocolateyZipPackage @packageArgs
