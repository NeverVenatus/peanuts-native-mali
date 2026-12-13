param(
    [string]$Version = "0.12-h2b-diag1",
    [string]$ExpectedPkg = "dev.nxnative.peanutmali.m9b4.test",
    [string]$BaselineApk = ".mali-dev\artifacts\MaliPeanutGPT-0.12-h2a-validated-debug.apk",
    [string]$PackEngine = "fake",
    [switch]$SkipBuild
)

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent $PSScriptRoot
Set-Location $RepoRoot

$Sdk = if ($env:ANDROID_HOME) { $env:ANDROID_HOME } else { Join-Path $env:LOCALAPPDATA "Android\Sdk" }   # <sdk dir>
$Aapt2 = Join-Path $Sdk "build-tools\36.0.0\aapt2.exe"
$ApkSigner = Join-Path $Sdk "build-tools\36.0.0\apksigner.bat"
$Adb = Join-Path $Sdk "platform-tools\adb.exe"
$ApkPath = Join-Path $RepoRoot "android\app\build\outputs\apk\debug\nxnative-debug.apk"

if (-not $env:JAVA_HOME) { throw "set JAVA_HOME to a JDK 17 folder first" }
$env:PATH = "$env:JAVA_HOME\bin;$env:PATH"

if (-not $SkipBuild) {
    Push-Location (Join-Path $RepoRoot "android\app")
    try {
        & .\gradlew.bat "-PnxFullPackageId=$ExpectedPkg" "-PnxGenericHost=true" "-PnxPackEngine=$PackEngine" "-PnxVersion=$Version" assembleDebug --offline --console=plain
        if ($LASTEXITCODE -ne 0) { throw "Gradle build failed ($LASTEXITCODE)" }
    } finally {
        Pop-Location
    }
}

$badging = (& $Aapt2 dump badging $ApkPath) | Out-String
if ($LASTEXITCODE -ne 0) { throw "aapt2 dump badging failed" }
$pkgMatch = [regex]::Match($badging, "package: name='([^']+)'")
if (-not $pkgMatch.Success) { throw "ABORT: could not parse package name from aapt2 output" }
$pkgLine = $pkgMatch.Groups[1].Value
if ($pkgLine -ne $ExpectedPkg) {
    throw "ABORT: applicationId '$pkgLine' != expected '$ExpectedPkg'"
}
Write-Host "[OK] applicationId verified: $pkgLine"

$baseCert = ((& $ApkSigner verify --print-certs $BaselineApk | Select-String "SHA-256 digest:") | Select-Object -First 1).ToString().Trim()
$newCert  = ((& $ApkSigner verify --print-certs $ApkPath | Select-String "SHA-256 digest:") | Select-Object -First 1).ToString().Trim()
if (-not $baseCert -or ($baseCert -ne $newCert)) {
    throw "ABORT: Signing certificate mismatch! Baseline='$baseCert' vs New='$newCert'"
}
Write-Host "[OK] Signing certificate matches baseline: $newCert"

python dm\tools\verify_apk.py $ApkPath --pack-engine $PackEngine
if ($LASTEXITCODE -ne 0) { throw "ABORT: verify_apk.py failed ($LASTEXITCODE)" }

& $Adb install -r $ApkPath
if ($LASTEXITCODE -ne 0) { throw "adb install -r failed ($LASTEXITCODE)" }
Write-Host "[OK] Upgraded $ExpectedPkg in-place."
