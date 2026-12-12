# Host-side ADB watcher for GROUP_ERROR_FATAL, queue recovery, and bounded snapshots
param(
    [string]$OutDir = ".mali-dev\logs\m6dv",
    [string]$Adb = "$env:LOCALAPPDATA\Android\Sdk\platform-tools\adb.exe"
)
$ErrorActionPreference = "Continue"
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
$ts = Get-Date -Format "yyyyMMdd-HHmmss"
$evLog = Join-Path $OutDir "fault_events-$ts.log"
Write-Host "[mali_fault_watch] Watching logcat (out: $evLog)..."
& $Adb logcat -c 2>$null
$snapCount = 0
while ($true) {
    & $Adb logcat -v time 2>$null | ForEach-Object {
        $line = $_
        if ($line -match "GROUP_ERROR_FATAL|sideband\(|MTK_SUPPRESS_DEVICE_LOST|VK_ERROR_DEVICE_LOST|fence-stall|M6DF fault_trace") {
            Add-Content -Path $evLog -Value $line
            Write-Host "[mali_fault_watch] $line"
            if ($line -match "GROUP_ERROR_FATAL|VK_ERROR_DEVICE_LOST|fence-stall") {
                $snapCount++
                if ($snapCount -le 3) {
                    $stag = "{0}-{1:D2}" -f $ts, $snapCount
                    & $Adb logcat -d -v time | Out-File -FilePath (Join-Path $OutDir "logcat-$stag.txt") -Encoding utf8
                    $latest = (& $Adb shell "ls -t /sdcard/Android/data/dev.nxnative.peanutmali.gpt/files/logs/*.log 2>/dev/null | head -n 1").Trim()
                    if ($latest) {
                        & $Adb pull $latest (Join-Path $OutDir "game-$stag.log") | Out-Null
                    }
                    Write-Host "[mali_fault_watch] Snapshot #$snapCount saved ($stag)"
                }
            }
        }
    }
    Start-Sleep -Seconds 2
}
