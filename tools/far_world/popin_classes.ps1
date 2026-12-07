# popin_classes.ps1: generates docs/far-world/popin_classes.tsv, the class table of the pop-in oracle
# (runtime/tests/far_world_popin_oracle_tests.cpp, docs/far-world/POPIN_ORACLE.md).
#
# One row per layout factory row with a create (distance-streaming-re 01 factories.tsv): class id, name, whether its
# constructor builds a model (draws), the far-rule verdict and the evidence. Sources (all read only):
#   - factories.tsv (class id, name, create, ctor guess, RNG reach of the create);
#   - docs/far-world/enemy_split_classes.tsv (ENEMY_SPLIT.md categories a/b/c/d/o and the r2-02 couplings);
#   - the Ghidra decompile of each constructor (ghidra\decomp\<ctor>.c): a model holder (GadgetModelInfo 0x801641F4,
#     the holder assignment 0x800CE7D8) or a model archive name (".BIN" / ".DFF" / ".ONE") = draws (found); every
#     other class but the local volumes (d) is assumed drawn.
#   - the far classes of runtime/src/far_world/entity_range.cpp (kClassLives; passed in -FarClasses).
# Verdicts: far (has a ClassLife: one entity, activated at orig_seen), original (enemy-coupled (c), local volume (d),
# or a constructor that reaches the random generator: its construction is not a pure function of its entry), unproven
# (everything else: not re-checked; keeps the original rule), none (no model: nothing to pop in).
param(
    [string]$Workspace = 'H:\ShadowTheHedgehogDiskGC_Extract',
    [string]$Repo = (Resolve-Path "$PSScriptRoot\..\..").Path,
    [string[]]$FarClasses = @('ART WORK', 'ART WORK ZONE', 'ART GADGET', 'ART GADGET ZONE', 'STICK', 'JUMP_BOARD',
                              'DASHPANEL', 'SAVEPOINT', 'ELEC_BARRIER', 'ELEC_FIREWALL', 'ELEC_BIGBLOCK', 'ELEC_BOMB',
                              'BREAK_BLAST', 'BRK_OBJ',
                              'FOOTING', 'SECRET DISK', 'FIRE_RING', 'FALL_HIWAY', 'FALL_LARGE', 'Fruit', 'CAGE', 'POP FOOTING', 'ELEC_PILLAR', 'CATAPULT', 'MAGMA GUARD', 'CLOSE WALL', 'ELEC_CIRCUIT', 'UNBRK_CONTAINER',
                              'DAMAGE BLOCK', 'ELEC_SMALLPILLAR', 'CAPTURE_CAGE', 'MAGMA', 'MOVE_FOOTING', 'FootingRoll', 'PLANE RAIL', 'ROCKET')
)
$ErrorActionPreference = 'Stop'
$factories = Import-Csv -Delimiter "`t" "$Workspace\distance-streaming-re\01-set-objects-ranges\factories.tsv"
$split = @{}
Get-Content "$Repo\docs\far-world\enemy_split_classes.tsv" | Where-Object { $_ -notmatch '^#' } | ConvertFrom-Csv -Delimiter "`t" |
    ForEach-Object { $split[$_.name] = $_ }
$decomp = "$Workspace\ghidra\decomp"
$model = 'FUN_801641f4|FUN_800ce7d8|_BIN_|_DFF|\.BIN|\.DFF|_ONE_|\.ONE'
# Helpers every gadget constructor calls (Gadget::Gadget, slot reads, shared_ptr plumbing): never the model's builder.
$common = @('8015AE00', '800CA1A4', '800CA2FC', '800CA2BC', '800CA248', '803A1380', '8015CF6C', '800CE834', '800CDAF4',
            '800CE9BC', '8005231C', '80051CFC', '8001FC28', '800521EC')
$rows = New-Object System.Collections.Generic.List[string]
$rows.Add("class_id`tname`tdraws`tverdict`tevidence")
foreach ($f in $factories) {
    if (-not $f.create -or $f.create -eq '0') { continue }
    $id = '0x{0:X4}' -f [Convert]::ToUInt32(($f.class_id -replace '^0x', ''), 16)
    $s = $split[$f.name]
    $cat = if ($s) { $s.category } else { '?' }
    $ctor = ($f.ctor_guess -replace '^0x', '').ToUpper()
    $draws = 'no'
    $why = @()
    $file = if ($ctor) { "$decomp\$ctor.c" } else { $null }
    if ($file -and (Test-Path $file)) {
        $text = Get-Content $file -Raw
        if ($text -match $model) { $draws = 'yes'; $why += "ctor 0x$ctor builds a model" }
        else {
            # One level down: a helper the constructor calls (the class's own setup functions build the model too).
            foreach ($m in [regex]::Matches($text, 'FUN_([0-9a-f]{8})')) {
                $callee = $m.Groups[1].Value.ToUpper()
                if ($common -contains $callee) { continue }
                $cf = "$decomp\$callee.c"
                if ((Test-Path $cf) -and (Get-Item $cf).Length -lt 40000 -and ((Get-Content $cf -Raw) -match $model)) {
                    $draws = 'yes'; $why += "ctor 0x$ctor -> 0x$callee builds a model"; break
                }
            }
        }
    } else {
        $why += 'no ctor decompile'
    }
    # Not found is not proof of absence (rings, containers and effect gadgets build their look elsewhere): every class
    # but a local volume (d) counts as drawn; the evidence says which ones were found.
    if ($draws -eq 'no' -and $cat -ne '(d)') { $draws = 'yes'; $why += 'drawn assumed (no model builder found in the ctor)' }
    if ($FarClasses -contains $f.name) {
        $verdict = 'far'
        $why += 'ClassLife in entity_range.cpp (ACTIVATION.md)'
    } elseif ($cat -eq '(c)') {
        $verdict = 'original'; $why += 'enemy-coupled (ENEMY_SPLIT.md c)'
    } elseif ($cat -eq '(d)') {
        $verdict = 'original'; $why += 'local volume (ENEMY_SPLIT.md d)'
    } elseif ($f.rng_reach) {
        $verdict = 'original'; $why += "create reaches the random generator ($($f.rng_reach))"
    } elseif ($draws -eq 'no') {
        $verdict = 'none'
    } else {
        $verdict = 'unproven'
        $c = if ($s) { $s.gameplay_couplings } else { '-' }
        $why += "not re-checked (ENEMY_SPLIT $cat, couplings $c)"
    }
    $rows.Add("$id`t$($f.name)`t$draws`t$verdict`t$($why -join '; ')")
}
$out = "$Repo\docs\far-world\popin_classes.tsv"
[IO.File]::WriteAllLines($out, $rows)
"wrote $out ($($rows.Count - 1) classes)"
