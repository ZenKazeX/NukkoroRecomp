<#
.SYNOPSIS
    Check for updates: finds out whether a newer version of Shadow the Hedgehog (the PC recompilation) is out, and
    installs it over this one. Saves, settings and mods are kept, as with any update by the setup.

.DESCRIPTION
    The "Check for updates" window (Uninstall.exe --update, the Start menu shortcut) runs this script; it can also be
    run from a console. Nothing is checked in the background and the game itself never goes online: only this script
    asks GitHub, and only when it is run.

    -Check     asks GitHub for the latest release and compares it with this install's version.
    -Download  checks again, then downloads that release's NukkoroRecomp-<version>-Setup.exe from GitHub and verifies
               it against the SHA-256 GitHub publishes for it. A file that does not match is deleted. A release without
               a published SHA-256 is downloaded only with -AllowUnverified.
    -Run       starts the downloaded setup with this install folder and its disc folder already chosen; the player
               confirms in the setup window. The game, Settings and the Mod Manager must be closed.
    Without a switch: all three, in the console.

    -Json prints one line of JSON per answer or event (the window reads them).
    NUKKORO_TEST_UPDATE_URL (tests) replaces GitHub's address.

.EXAMPLE
    .\Update.ps1
    .\Update.ps1 -Check -Json
#>
param(
    [string]$InstallPath = $PSScriptRoot,
    [switch]$Check,
    [switch]$Download,
    [switch]$Run,
    [switch]$AllowUnverified,
    [switch]$Json,
    [switch]$DryRun   # -Run without starting anything (the tests)
)

Set-StrictMode -Version 2.0
$ErrorActionPreference = 'Stop'
if ($Json) { [Console]::OutputEncoding = New-Object System.Text.UTF8Encoding $false }
Import-Module (Join-Path $PSScriptRoot 'Updater.psm1') -Force

function Send-Event($value) { [Console]::Out.WriteLine(($value | ConvertTo-Json -Compress -Depth 5)); [Console]::Out.Flush() }
$root = [System.IO.Path]::GetFullPath($InstallPath).TrimEnd('\')

try {
    if (-not (Test-Path -LiteralPath (Join-Path $root 'install-manifest.json') -PathType Leaf)) {
        throw "$root is not a folder the setup installed the game into."
    }
    if ($Check) {
        Send-Event (Get-UpdateCheck $root)
        exit 0
    }
    if ($Download) {
        # The address and checksum come from GitHub's answer only, never from the window.
        $release = Get-LatestRelease
        $result = Get-UpdateCheck $root $release
        if (-not $result.ok) { Send-Event @{ type = 'error'; message = $result.message }; exit 1 }
        if ($result.state -ne 'newer') { Send-Event @{ type = 'error'; message = $result.message }; exit 1 }
        if ($result.blocker) { Send-Event @{ type = 'error'; message = $result.blocker }; exit 1 }
        $asset = Select-UpdateAsset $release $result.latest
        if (-not $asset) { Send-Event @{ type = 'error'; message = "The setup file of version $($result.latest) is not on the release page." }; exit 1 }
        Send-Event @{ type = 'stage'; name = "Downloading version $($result.latest)" }
        $folder = Get-UpdateFolder
        $saved = Save-UpdateAsset $asset $folder -AllowUnverified:$AllowUnverified -OnProgress { param($fraction) Send-Event @{ type = 'progress'; value = $fraction } }
        if (-not $saved.Ok) { Send-Event @{ type = 'error'; message = $saved.Message }; exit 1 }
        Write-UpdatePending $folder $root $result.latest $saved
        Send-Event ([ordered]@{ type = 'done'; version = $result.latest; verified = [bool]$saved.Verified; message = $saved.Message })
        exit 0
    }
    if ($Run) {
        $started = Start-UpdateSetup $root -DryRun:$DryRun
        Send-Event ([ordered]@{ ok = [bool]$started.Ok; message = $started.Message; arguments = $started.Arguments })
        if ($started.Ok) { exit 0 } else { exit 1 }
    }

    # The console: check, ask, download, start.
    $release = Get-LatestRelease
    $result = Get-UpdateCheck $root $release
    Write-Host $result.message
    if ($result.state -ne 'newer') { exit $(if ($result.ok) { 0 } else { 1 }) }
    if ($result.notes) { Write-Host ''; Write-Host $result.notes; Write-Host '' }
    if ($result.blocker) { Write-Host $result.blocker -ForegroundColor Yellow; exit 1 }
    if (-not $result.verifiable) { Write-Host 'GitHub gives no checksum for this setup file, so it cannot be verified.' -ForegroundColor Yellow }
    if ((Read-Host "Update to version $($result.latest)? [y/N]") -notmatch '^[yY]') { Write-Host 'Nothing was changed.'; exit 2 }
    $asset = Select-UpdateAsset $release $result.latest
    if (-not $asset) { throw "The setup file of version $($result.latest) is not on the release page." }
    $folder = Get-UpdateFolder
    $saved = Save-UpdateAsset $asset $folder -AllowUnverified:(-not $result.verifiable)
    if (-not $saved.Ok) { throw $saved.Message }
    Write-UpdatePending $folder $root $result.latest $saved
    Write-Host $saved.Message
    $started = Start-UpdateSetup $root -DryRun:$DryRun
    if (-not $started.Ok) { throw $started.Message }
    Write-Host $started.Message
    exit 0
} catch {
    $message = [string]$_.Exception.Message
    if ($Check -or $Run) { Send-Event @{ ok = $false; state = 'error'; message = $message } }
    elseif ($Download) { Send-Event @{ type = 'error'; message = $message } }
    else { Write-Host "ERROR: $message" -ForegroundColor Red }
    exit 1
}
