param(
    [string]$VidPid = "2E8A:1090",
    [string]$DeviceId = "USB\VID_2E8A&PID_1090\0101",
    [int]$WaitAfterCycle = 20
)
$ErrorActionPreference = "Continue"
$tools = "E:\working\zcode-projects\spfm_sid6581\nuttx-build\tools"

Write-Host "[1] hubcycle $VidPid"
& "$tools\hubcycle.exe" $VidPid
Write-Host "    wait $WaitAfterCycle s for re-enumeration"
Start-Sleep -Seconds $WaitAfterCycle

Write-Host "[2] disable/enable device node"
pnputil /disable-device $DeviceId | Out-Null
Start-Sleep -Seconds 3
pnputil /enable-device $DeviceId | Out-Null
Start-Sleep -Seconds 8

Write-Host "[3] hidprobe (expect 4D 52 at [20..25])"
& "C:\Users\Administrator\tmphb\hidprobe.exe" 1
Write-Host "[done]"
