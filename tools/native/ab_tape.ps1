<#
.SYNOPSIS
  Interleaved A/B timing of two executables on one tape, under ONE exclusive coordinator reservation.

.DESCRIPTION
  -Rounds rounds; A runs first in odd rounds and B first in even rounds (ABBA), so drift over the session hits both
  arms alike. Every run is run_tape.ps1's run (the gate's argument set plus -Extra / -Env, the same for both arms
  unless -ExtraB / -EnvB are given). Runs land in <Out>\r<round>-A and <Out>\r<round>-B; ab_summary.py reads them.

  The reservation is exclusive: nothing else heavy may run, and no other session is granted while it is held.
  Exit codes: 0 all runs completed; 1 a run failed; 2 cannot run; 3 reservation not granted.

  -Env / -EnvB take NAME=value pairs, as many as needed, and every pair reaches the game of that arm. run_tape.ps1 is
  called in this process with real arrays (no 'powershell -File' hop), so nothing is comma-joined on the way. When this
  script itself is started with 'powershell -File', PowerShell hands '-Env A=1,B=2' over as ONE string: it is split
  before every 'NAME=' that follows a comma, so a value may still contain commas ('X=a,b' stays one pair).
  -Extra / -ExtraB are split at every comma (no runtime argument contains one).

  -Workspace is the directory that holds .coord\, game\ and the tapes (H:\ShadowTheHedgehogDiskGC_Extract). Default:
  $env:SHADOW_WORKSPACE, else the parent of this repository tree (right for a wt-* worktree inside the workspace). A
  tree elsewhere (H:\NukkoroGit-*) must pass -Workspace or set SHADOW_WORKSPACE. It is passed on to every run_tape run.

  Every run folder <Out>\r<round>-<arm> is DELETED and recreated by run_tape.ps1 (see its help for what it refuses to
  delete): keep screenshots and anything else you want to keep outside -Out.

.EXAMPLE
  powershell -NoProfile -ExecutionPolicy Bypass -File tools\native\ab_tape.ps1 -ExeA old.exe -ExeB new.exe `
      -Tape westopolis -Rounds 5 -Out .build\ab\step -Session native-win
  python tools/native/ab_summary.py .build\ab\step
#>
param(
    [Parameter(Mandatory = $true)][string]$ExeA,
    [Parameter(Mandatory = $true)][string]$ExeB,
    [Parameter(Mandatory = $true)][string]$Out,
    [ValidateSet('westopolis', 'final-haunt')][string]$Tape = 'westopolis',
    [int]$Rounds = 5,
    [string[]]$Extra = @(),
    [string[]]$ExtraB,
    [string[]]$Env = @(),
    [string[]]$EnvB,
    [string]$Session = 'ab-tape',
    [int]$WaitMinutes = 60,
    [int]$RunTimeoutSeconds = 900,
    [string]$Workspace
)

$ErrorActionPreference = 'Stop'
function Split-EnvPairs([string[]]$pairs) { @($pairs | ForEach-Object { $_ -split ',(?=[A-Za-z_][A-Za-z0-9_]*=)' } | Where-Object { $_ -ne '' }) }
$Extra = @($Extra | ForEach-Object { $_ -split ',' } | Where-Object { $_ -ne '' })
if ($null -eq $ExtraB) { $ExtraB = $Extra } else { $ExtraB = @($ExtraB | ForEach-Object { $_ -split ',' } | Where-Object { $_ -ne '' }) }
$Env = Split-EnvPairs $Env
if ($null -eq $EnvB) { $EnvB = $Env } else { $EnvB = Split-EnvPairs $EnvB }
foreach ($pair in @($Env) + @($EnvB)) { if ($pair -notmatch '^[A-Za-z_][A-Za-z0-9_]*=') { Write-Host "[ab-tape] cannot run: -Env wants NAME=value, got '$pair'"; exit 2 } }
$Tree = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
if (-not $Workspace) { $Workspace = $env:SHADOW_WORKSPACE }
if (-not $Workspace) { $Workspace = Split-Path $Tree -Parent }
$Workspace = [IO.Path]::GetFullPath($Workspace)
$Coord = Join-Path $Workspace '.coord\coord.ps1'
$RunTape = Join-Path $PSScriptRoot 'run_tape.ps1'
foreach ($exe in $ExeA, $ExeB) { if (-not (Test-Path -LiteralPath $exe)) { Write-Host "[ab-tape] cannot run: executable not found: $exe"; exit 2 } }
if (-not (Test-Path -LiteralPath $Coord)) { Write-Host "[ab-tape] cannot run: coordinator not found: $Coord (pass -Workspace or set SHADOW_WORKSPACE)"; exit 2 }
$outFull = [IO.Path]::GetFullPath($Out)
New-Item -ItemType Directory -Force $outFull | Out-Null

$task = "A/B timing $Tape x$Rounds rounds: $(Split-Path $ExeA -Leaf) vs $(Split-Path $ExeB -Leaf) (EXCLUSIVE)"
$answer = & powershell -NoProfile -ExecutionPolicy Bypass -File $Coord acquire -Session $Session -Task $task -Kind benchmark -Exclusive `
    -Threads 4 -MemGB 6 -EstMinutes ([Math]::Max(2, $Rounds)) -OwnerPid $PID -WaitMinutes $WaitMinutes
$code = $LASTEXITCODE
$answer | ForEach-Object { Write-Host $_ }
$id = @($answer)[-1]
if ($code -ne 0) {
    if ($id) { try { & powershell -NoProfile -ExecutionPolicy Bypass -File $Coord cancel -Id $id | Out-Null } catch {} }
    Write-Host "[ab-tape] reservation not granted within $WaitMinutes min; nothing was started"
    exit 3
}
$failed = 0
try {
    $arms = @{ A = @{ exe = $ExeA; extra = $Extra; env = $Env }; B = @{ exe = $ExeB; extra = $ExtraB; env = $EnvB } }
    for ($round = 1; $round -le $Rounds; $round++) {
        $order = if ($round % 2) { 'A', 'B' } else { 'B', 'A' }
        foreach ($arm in $order) {
            # In this process, so -Extra / -Env stay real arrays (a 'powershell -File' hop hands an array over comma-joined).
            $arguments = @{ Exe = $arms[$arm].exe; Out = (Join-Path $outFull "r$round-$arm"); Tape = $Tape; InsideReservation = $true
                RunTimeoutSeconds = $RunTimeoutSeconds; Workspace = $Workspace; Extra = [string[]]@($arms[$arm].extra); Env = [string[]]@($arms[$arm].env) }
            $global:LASTEXITCODE = 1
            try {
                & $RunTape @arguments 6>&1 | ForEach-Object { "$_" } | Where-Object { $_ -match '^\[run-tape\] (r\d|cannot)' } | ForEach-Object { Write-Host $_ }
                $runCode = $LASTEXITCODE
            } catch { Write-Host "[ab-tape] r$round-${arm}: run_tape threw: $_"; $runCode = 1 }
            if ($runCode -ne 0) { $failed++ }
            try { & powershell -NoProfile -ExecutionPolicy Bypass -File $Coord heartbeat -Id $id | Out-Null } catch {}
        }
    }
    $meta = [ordered]@{ exe_a = (Resolve-Path -LiteralPath $ExeA).Path; exe_b = (Resolve-Path -LiteralPath $ExeB).Path; tape = $Tape; rounds = $Rounds
        extra_a = $Extra; extra_b = $ExtraB; env_a = $Env; env_b = $EnvB; finished = (Get-Date).ToUniversalTime().ToString('o'); failed_runs = $failed }
    [IO.File]::WriteAllText((Join-Path $outFull 'ab.json'), ($meta | ConvertTo-Json -Depth 4), (New-Object System.Text.UTF8Encoding($false)))
} finally {
    try { & powershell -NoProfile -ExecutionPolicy Bypass -File $Coord release -Id $id | ForEach-Object { Write-Host $_ } }
    catch { Write-Host "[ab-tape] could NOT release reservation ${id}: $_ - release it by hand" }
}
if ($failed) { Write-Host "[ab-tape] $failed runs failed"; exit 1 }
exit 0
