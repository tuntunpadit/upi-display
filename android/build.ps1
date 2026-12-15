param(
    [Parameter(Mandatory)] [string] $PlatformJar,
    [Parameter(Mandatory)] [string] $BuildTools
)

$ErrorActionPreference = 'Stop'
$PlatformJar = (Resolve-Path -LiteralPath $PlatformJar).Path
$BuildTools = (Resolve-Path -LiteralPath $BuildTools).Path

function Invoke-Tool($Executable, [string[]] $Arguments) {
    & $Executable @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$Executable failed (exit $LASTEXITCODE)." }
}

$work = Join-Path $PSScriptRoot ('.build/' + [guid]::NewGuid().ToString('N'))
$resources = Join-Path $work 'res'
$drawables = Join-Path $resources 'drawable-nodpi'
$classes = Join-Path $work 'classes'
New-Item -ItemType Directory -Path $drawables, $classes -Force | Out-Null
Copy-Item -LiteralPath (Join-Path $PSScriptRoot '../icon-512.png') -Destination (Join-Path $drawables 'app_icon.png')

$aapt = Join-Path $BuildTools 'aapt2.exe'
$compiled = Join-Path $work 'resources.zip'
$unsigned = Join-Path $work 'unsigned.apk'
$aligned = Join-Path $work 'aligned.apk'
$signed = Join-Path $work 'signed.apk'
$classJar = Join-Path $work 'classes.jar'

Invoke-Tool $aapt @('compile', '--dir', $resources, '-o', $compiled)
Invoke-Tool $aapt @('link', '-I', $PlatformJar, '--manifest', (Join-Path $PSScriptRoot 'AndroidManifest.xml'), '-o', $unsigned, $compiled)
Invoke-Tool 'javac' @('--release', '8', '-classpath', $PlatformJar, '-d', $classes, (Join-Path $PSScriptRoot 'MainActivity.java'))
Invoke-Tool 'jar' @('cf', $classJar, '-C', $classes, '.')
Invoke-Tool (Join-Path $BuildTools 'd8.bat') @('--lib', $PlatformJar, '--min-api', '23', '--output', $work, $classJar)
Invoke-Tool 'jar' @('uf', $unsigned, '-C', $work, 'classes.dex')
Invoke-Tool (Join-Path $BuildTools 'zipalign.exe') @('-p', '-f', '4', $unsigned, $aligned)

$signing = Join-Path $PSScriptRoot '.signing'
$keystore = Join-Path $signing 'upi-display.p12'
$password = Join-Path $signing 'password.txt'
if ((Test-Path -LiteralPath $keystore) -ne (Test-Path -LiteralPath $password)) {
    throw 'The signing key or its password file is missing. Restore the pair to sign an app update.'
}
if (!(Test-Path -LiteralPath $keystore)) {
    New-Item -ItemType Directory -Path $signing -Force | Out-Null
    $secret = [byte[]]::new(24)
    $rng = [Security.Cryptography.RandomNumberGenerator]::Create()
    try { $rng.GetBytes($secret) } finally { $rng.Dispose() }
    [IO.File]::WriteAllText($password, [Convert]::ToBase64String($secret))
    Invoke-Tool 'keytool' @('-genkeypair', '-alias', 'upi-display', '-keyalg', 'RSA', '-keysize', '2048',
        '-validity', '10000', '-storetype', 'PKCS12', '-keystore', $keystore, '-storepass:file', $password, '-dname', 'CN=UPI Display')
}

$signer = Join-Path $BuildTools 'apksigner.bat'
Invoke-Tool $signer @('sign', '--ks', $keystore, '--ks-key-alias', 'upi-display', '--ks-pass', "file:$password", '--out', $signed, $aligned)
Invoke-Tool $signer @('verify', '--verbose', $signed)
$output = Join-Path $PSScriptRoot 'UPI-Display.apk'
Copy-Item -LiteralPath $signed -Destination $output -Force
Write-Output $output
