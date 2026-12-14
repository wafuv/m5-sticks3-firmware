param([string]$Sdk = 'E:\AndroidSDK')

$ErrorActionPreference = 'Stop'
function Invoke-BuildTool($Tool, $Arguments) {
    & $Tool @Arguments
    if ($LASTEXITCODE -ne 0) { throw "Build failed in $Tool" }
}

$platform = Join-Path $Sdk 'platforms/android-35/android.jar'
$tools = Join-Path $Sdk 'build-tools/35.0.0'
$build = Join-Path $PSScriptRoot '.build'
$classes = Join-Path $build classes
$dex = Join-Path $build dex
New-Item -ItemType Directory -Force $build, $classes, $dex | Out-Null

Invoke-BuildTool javac @('--release', '11', '-encoding', 'UTF-8', '-classpath', $platform, '-d', $classes, (Join-Path $PSScriptRoot 'MainActivity.java'))
$compiled = @(Get-ChildItem -LiteralPath $classes -File -Recurse -Filter '*.class' | Select-Object -ExpandProperty FullName)
Invoke-BuildTool (Join-Path $tools 'd8.bat') (@('--lib', $platform, '--min-api', '31', '--output', $dex) + $compiled)

$baseApk = Join-Path $build 'base.apk'
$alignedApk = Join-Path $build 'aligned.apk'
$outputApk = Join-Path $build 'StickS3-AI.apk'
$key = Join-Path $build 'debug.keystore'
Invoke-BuildTool (Join-Path $tools 'aapt2.exe') @('link', '-I', $platform, '--manifest', (Join-Path $PSScriptRoot 'AndroidManifest.xml'), '-o', $baseApk)
Invoke-BuildTool jar @('--update', '--file', $baseApk, '-C', $dex, 'classes.dex')
Invoke-BuildTool (Join-Path $tools 'zipalign.exe') @('-f', '4', $baseApk, $alignedApk)

if (!(Test-Path -LiteralPath $key)) {
    Invoke-BuildTool keytool @('-genkeypair', '-keystore', $key, '-storepass', 'android', '-keypass', 'android', '-alias', 'androiddebugkey', '-dname', 'CN=Android Debug,O=Android,C=US', '-keyalg', 'RSA', '-keysize', '2048', '-validity', '10000')
}
Invoke-BuildTool (Join-Path $tools 'apksigner.bat') @('sign', '--ks', $key, '--ks-pass', 'pass:android', '--out', $outputApk, $alignedApk)
Invoke-BuildTool (Join-Path $tools 'apksigner.bat') @('verify', '--verbose', $outputApk)
Get-Item -LiteralPath $outputApk
