<#
.SYNOPSIS
Reproducible Android APK build wrapper for MaliPeanutGPT (D:\malipeanutgpt).

.DESCRIPTION
Defaults to a full-profile Peanuts build (all upstream release-titles.txt profiles,
generic host libnxhost.so, native on-device packer) and runs dm/tools/verify_apk.py
after packaging. Single-game diagnostic builds require explicit -SingleGameDev.
#>
[CmdletBinding()]
param(
    [string]$Games = '',
    [ValidateSet('fake', 'native')]
    [string]$PackEngine = 'native',
    [string]$PackStage = '',
    [ValidateSet('debug', 'release')]
    [string]$Variant = 'debug',
    [string]$Version = '0.6-m8b-0b3r',
    [string]$Milestone = 'M8B-0B3R',
    [string]$FullPackageId = 'dev.nxnative.peanutmali.m7a.fullstack',
    [string]$Label = 'Mali Peanut GPT',
    [switch]$SingleGameDev,
    [switch]$Online,
    [string]$Tag = 'm8b-0b3r-full',
    [string]$JavaHome = $env:JAVA_HOME   # a JDK 17 folder (<jdk 17 dir>)
)

$ErrorActionPreference = 'Stop'
$Repo = Split-Path -Parent $PSScriptRoot
$AppDir = Join-Path $Repo 'android\app'
$LocalProps = Join-Path $AppDir 'local.properties'
$ArtifactsDir = Join-Path $Repo '.mali-dev\artifacts'
if ($SingleGameDev) {
    $ArtifactsDir = Join-Path $ArtifactsDir 'single-game-diag'
    if (-not $Games) { $Games = '0100C49025D3E000' }
}

if (-not (Test-Path $JavaHome)) {
    throw "JDK 17 not found at $JavaHome"
}
$env:JAVA_HOME = $JavaHome
$env:PATH = (Join-Path $JavaHome 'bin') + ';' + $env:PATH

if (-not (Test-Path $LocalProps)) {
    throw "Missing $LocalProps. Configure sdk.dir, ndk.dir, and cmake.dir first."
}
$propsText = Get-Content -Raw $LocalProps
if ($propsText -match 'peanuts-native-mali') {
    throw "Stale workspace path found in $LocalProps"
}

$sdkLine = ($propsText -split "`r?`n" | Where-Object { $_ -match '^sdk\.dir=' } | Select-Object -First 1)
if (-not $sdkLine) {
    throw "sdk.dir missing in $LocalProps"
}
$SdkDir = ($sdkLine -replace '^sdk\.dir=', '') -replace '\\\\', '\' -replace '\\:', ':'
if (-not (Test-Path $SdkDir)) {
    throw "Android SDK path not found: $SdkDir"
}

if ($PackEngine -eq 'native' -and -not $PackStage) {
    $defaultStage = Join-Path $Repo '.mali-dev\ondevice-stage'
    if (Test-Path $defaultStage) {
        $PackStage = $defaultStage
    } else {
        throw "PackEngine 'native' requires -PackStage <path-to-stage> (default $defaultStage not found)."
    }
}

$commit = (& git -C $Repo rev-parse --short=7 HEAD).Trim()
if ($LASTEXITCODE -ne 0 -or -not $commit) { $commit = 'unknown' }
$dirtyOut = (& git -C $Repo status --porcelain --untracked-files=no)
$dirty = if ($dirtyOut) { '-dirty' } else { '' }

$gradleTask = if ($Variant -eq 'release') { 'assembleRelease' } else { 'assembleDebug' }
$gradleArgs = @(
    "-PnxApp=peanuts",
    "-PnxPackEngine=$PackEngine",
    "-PnxVersion=$Version",
    "-PnxMilestone=$Milestone",
    "-PnxLabel=$Label"
)
if ($FullPackageId) {
    $gradleArgs += "-PnxFullPackageId=$FullPackageId"
}
if ($SingleGameDev) {
    $gradleArgs += "-PnxDevSingleGame=true"
    $gradleArgs += "-PnxGenericHost=false"
    $gradleArgs += "-PnxGames=$Games"
} else {
    $gradleArgs += "-PnxGenericHost=true"
    if ($Games) {
        $gradleArgs += "-PnxGames=$Games"
    }
}
if ($PackEngine -eq 'native') {
    $gradleArgs += "-PnxPackStage=$PackStage"
}
$gradleArgs += $gradleTask
if (-not $Online) {
    $gradleArgs += '--offline'
}
$gradleArgs += '--console=plain'

Write-Host "[mali_build] Repo: $Repo"
Write-Host "[mali_build] Commit: $commit$dirty | Mode: $(if ($SingleGameDev) { 'SINGLE-GAME-DIAG (' + $Games + ')' } else { 'FULL-PROFILE' }) | Variant: $Variant | PackEngine: $PackEngine"
Write-Host "[mali_build] Running: .\gradlew.bat $($gradleArgs -join ' ')"

Push-Location $AppDir
try {
    $prevPref = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    & .\gradlew.bat @gradleArgs
    $gradleExit = $LASTEXITCODE
    $ErrorActionPreference = $prevPref
    if ($gradleExit -ne 0) {
        throw "Gradle build failed with exit code $gradleExit"
    }
} finally {
    Pop-Location
}

$apkSub = if ($Variant -eq 'release') { 'release\nxnative-release.apk' } else { 'debug\nxnative-debug.apk' }
$apkOut = Join-Path $AppDir "build\outputs\apk\$apkSub"
if (-not (Test-Path $apkOut)) {
    throw "Expected APK not found: $apkOut"
}

New-Item -ItemType Directory -Force $ArtifactsDir | Out-Null
if ($SingleGameDev) {
    $gamesTag = ($Games -replace ',', '_')
    $archName = "MaliPeanutGPT-fc27-only-diag-$gamesTag-$Tag-$commit$dirty-$Variant.apk"
} else {
    $archName = "MaliPeanutGPT-$Version-$Variant.apk"
}
$archPath = Join-Path $ArtifactsDir $archName
Copy-Item -Force $apkOut $archPath

$aapt2 = Get-ChildItem (Join-Path $SdkDir 'build-tools') -Directory | Sort-Object Name -Descending |
    ForEach-Object { Join-Path $_.FullName 'aapt2.exe' } | Where-Object { Test-Path $_ } | Select-Object -First 1
$apksigner = Get-ChildItem (Join-Path $SdkDir 'build-tools') -Directory | Sort-Object Name -Descending |
    ForEach-Object { Join-Path $_.FullName 'apksigner.bat' } | Where-Object { Test-Path $_ } | Select-Object -First 1

$verifyArgs = @(
    (Join-Path $Repo 'dm\tools\verify_apk.py'),
    $archPath,
    '--pack-engine', $PackEngine,
    '--json-out', "$archPath.verify.json"
)
if ($aapt2) { $verifyArgs += @('--aapt2', $aapt2) }
if ($SingleGameDev) { $verifyArgs += '--allow-single-game' }
& python3 @verifyArgs
if ($LASTEXITCODE -ne 0) {
    throw "APK verification failed for $archPath"
}

$sha256 = (Get-FileHash $archPath -Algorithm SHA256).Hash
$size = (Get-Item $archPath).Length
$metaLines = @(
    "artifact=$archName"
    "source_apk=$apkOut"
    "commit=$(& git -C $Repo rev-parse HEAD)"
    "short_commit=$commit$dirty"
    "mode=$(if ($SingleGameDev) { 'single-game-diag' } else { 'full-profile' })"
    "variant=$Variant"
    "pack_engine=$PackEngine"
    "size_bytes=$size"
    "sha256=$sha256"
)
if ($aapt2) {
    $badging = (& $aapt2 dump badging $archPath | Select-Object -First 5) -join "`n"
    $metaLines += "--- aapt2 badging (top) ---"
    $metaLines += $badging
}
if ($apksigner) {
    $prevPref = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    $sig = (& $apksigner verify --print-certs $archPath 2>&1) -join "`n"
    $ErrorActionPreference = $prevPref
    $metaLines += "--- apksigner verify ---"
    $metaLines += $sig
}

Set-Content -Path "$archPath.info.txt" -Value ($metaLines -join "`r`n") -Encoding UTF8
Set-Content -Path "$archPath.sha256" -Value "$sha256  $archName" -Encoding ASCII

Write-Host "[mali_build] Archived APK: $archPath"
Write-Host "[mali_build] SHA-256:      $sha256"
