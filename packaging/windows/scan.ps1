# Fails if Microsoft Defender, with its online check, blocks a file. See docs/windows.md.
# For CI only: it changes Defender's settings, and Defender may send the file to Microsoft.
param([Parameter(Mandatory)][string]$File)
$ErrorActionPreference = 'Stop'
$defender = "$env:ProgramFiles\Windows Defender\MpCmdRun.exe"

# GitHub's runners come with most of Defender turned off.
(Get-MpPreference).ExclusionPath | Where-Object { $_ } | ForEach-Object { Remove-MpPreference -ExclusionPath $_ }
Set-MpPreference -MAPSReporting Advanced -SubmitSamplesConsent SendAllSamples `
  -DisableBlockAtFirstSeen $false -CloudExtendedTimeout 50 `
  -DisableRealtimeMonitoring $false -DisableIOAVProtection $false
& $defender -SignatureUpdate | Out-Null
Start-Sleep 10
& $defender -ValidateMapsConnection | Out-Null
if ($LASTEXITCODE) { Write-Output '::warning::Defender has no online check here, so it may miss a block.' }

# A copy that is marked as downloaded, as a friend would have it.
$copy = Join-Path (New-Item -ItemType Directory "$env:RUNNER_TEMP\scan" -Force) (Split-Path $File -Leaf)
try {
    Copy-Item $File $copy
    Set-Content "${copy}:Zone.Identifier" "[ZoneTransfer]`nZoneId=3"
    & $defender -Scan -ScanType 3 -File $copy -DisableRemediation
    $found = $LASTEXITCODE
    Start-Sleep 30 # The online answer can come later than the scan.
    Get-FileHash $copy | Format-List
} catch {
    Write-Output $_.Exception.Message
    $found = 2
}
if ($found) {
    Get-MpThreat | Format-List ThreatName
    Write-Output "::error::Microsoft Defender blocks $(Split-Path $File -Leaf)."
    exit 1
}
