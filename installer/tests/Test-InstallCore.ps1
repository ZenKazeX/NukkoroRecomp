# Checks of the installer's own logic that need no build: run  powershell -File installer\tests\Test-InstallCore.ps1
# Exit code 0 when every check passes. Works in a scratch folder under %TEMP% and removes it.
# -UpdaterOnly runs only the checks of Check for updates (Updater.psm1, Update.ps1, the install's part of it).
param([switch]$UpdaterOnly)
$ErrorActionPreference = 'Stop'
Import-Module (Join-Path (Split-Path -Parent $PSScriptRoot) 'InstallCore.psm1') -Force
$backend = Join-Path (Split-Path -Parent $PSScriptRoot) 'Backend.ps1'
$script:passed = 0; $script:failed = 0
function Check([string]$name, [bool]$ok, [string]$detail = '') {
    if ($ok) { $script:passed++; Write-Host "ok    $name" } else { $script:failed++; Write-Host "FAIL  $name  $detail" -ForegroundColor Red }
}
$scratch = Join-Path $env:TEMP ("nukkoro-installcore-" + [guid]::NewGuid().ToString('N').Substring(0, 8))
New-Item -ItemType Directory -Force -Path $scratch | Out-Null
try {
  if (-not $UpdaterOnly) {
      # --- a failed step names its cause ---------------------------------------------------------------
      $log = Join-Path $scratch 'a.log'
      Set-Content -LiteralPath $log -Value @('Install started', '==== Configure: cmake --preset release', 'CMake Error: Could not create named generator Visual Studio 18 2026', '', 'Generators') -Encoding UTF8
      $cause = Get-StepFailureCause $log 0
      Check 'cause: an older CMake (issue 7)' ($cause -match 'Could not create named generator' -and $cause -match 'CMake 4\.2') $cause
      Set-Content -LiteralPath $log -Value @('-- Selecting Windows SDK', 'CMake Error at CMakeLists.txt:12 (message):', '  The disc image is not the PAL one.', '', '-- Configuring incomplete') -Encoding UTF8
      $cause = Get-StepFailureCause $log 0
      Check 'cause: a CMake message with its text' ($cause -match 'CMakeLists\.txt:12' -and $cause -match 'not the PAL one') $cause
      Set-Content -LiteralPath $log -Value @('  recomp_017.cpp', 'H:\x\recomp_017.cpp(1,1): fatal error C1060: compiler is out of heap space [H:\x\a.vcxproj]') -Encoding UTF8
      $cause = Get-StepFailureCause $log 0
      Check 'cause: the compiler out of memory' ($cause -match 'C1060' -and $cause -match 'ran out of memory') $cause
      Set-Content -LiteralPath $log -Value @('  a.cpp', '  b.cpp', 'Build succeeded.') -Encoding UTF8
      Check 'cause: nothing to say about a clean log' ((Get-StepFailureCause $log 0) -eq '')
      $offset = (Get-Item -LiteralPath $log).Length
      Add-Content -LiteralPath $log -Value 'LINK : fatal error LNK1104: cannot open file x.lib' -Encoding UTF8
      Set-Content -LiteralPath (Join-Path $scratch 'b.log') -Value 'CMake Error: an earlier step' -Encoding UTF8
      Check 'cause: only what the step wrote' ((Get-StepFailureCause $log $offset) -match 'LNK1104')

      # --- an update removes what earlier versions called by other names ---------------------------------
      $old = Join-Path $scratch 'old install'
      $menuOld = Join-Path $scratch 'menu\Shadow the Hedgehog Recompiled'
      $desk = Join-Path $scratch 'desktop'
      New-Item -ItemType Directory -Force -Path $old, $menuOld, $desk | Out-Null
      foreach ($name in 'ShadowTheHedgehog.exe', 'ShadowPadConfig.exe', 'ShadowModManager.exe', 'Settings.exe') {
          [System.IO.File]::WriteAllBytes((Join-Path $old $name), [byte[]](1))
      }
      $shell = New-Object -ComObject WScript.Shell
      $made = @()
      foreach ($pair in @(@($menuOld, 'Shadow the Hedgehog Recompiled.lnk', 'ShadowTheHedgehog.exe'),
                          @($menuOld, 'Settings.lnk', 'ShadowPadConfig.exe'),
                          @($desk, 'Shadow the Hedgehog Recompiled.lnk', 'ShadowTheHedgehog.exe'),
                          @($desk, 'Other.lnk', 'ShadowTheHedgehog.exe'))) {
          $l = $shell.CreateShortcut((Join-Path $pair[0] $pair[1])); $l.TargetPath = Join-Path $old $pair[2]; $l.Save(); $made += $l.FullName
      }
      $foreign = $shell.CreateShortcut((Join-Path $desk 'Shadow the Hedgehog Recompiled (mine).lnk')); $foreign.TargetPath = 'C:\Windows\notepad.exe'; $foreign.Save()
      $m = [ordered]@{ schema = 1; product = 'Shadow the Hedgehog Recompiled'; files = @(); shortcuts = $made; shortcut_folders = @($menuOld) }
      [System.IO.File]::WriteAllText((Join-Path $old 'install-manifest.json'), ($m | ConvertTo-Json -Depth 4))
      $gone = @(Remove-RetiredItems $old)
      Check 'update: the old settings program and mod manager are removed' (-not (Test-Path (Join-Path $old 'ShadowPadConfig.exe')) -and -not (Test-Path (Join-Path $old 'ShadowModManager.exe')))
      Check 'update: the game and the new programs stay' ((Test-Path (Join-Path $old 'ShadowTheHedgehog.exe')) -and (Test-Path (Join-Path $old 'Settings.exe')))
      Check 'update: the old Start menu folder goes, with every shortcut in it' (-not (Test-Path $menuOld))
      Check 'update: the old desktop shortcut goes' (-not (Test-Path (Join-Path $desk 'Shadow the Hedgehog Recompiled.lnk')))
      Check 'update: a recorded shortcut with a name that is still used stays' (Test-Path (Join-Path $desk 'Other.lnk'))
      Check 'update: a shortcut it never made stays' (Test-Path (Join-Path $desk 'Shadow the Hedgehog Recompiled (mine).lnk'))
      Check 'update: it says what it removed' ($gone.Count -eq 6) ($gone -join '; ')
      # Without a new desktop shortcut the old one stays (it still starts the game).
      $l = $shell.CreateShortcut((Join-Path $desk 'Shadow the Hedgehog Recompiled.lnk')); $l.TargetPath = Join-Path $old 'ShadowTheHedgehog.exe'; $l.Save()
      $m.shortcuts = @($l.FullName); $m.shortcut_folders = @()
      [System.IO.File]::WriteAllText((Join-Path $old 'install-manifest.json'), ($m | ConvertTo-Json -Depth 4))
      [void](Remove-RetiredItems $old $false)
      Check 'update: no new desktop shortcut, so the old one stays' (Test-Path (Join-Path $desk 'Shadow the Hedgehog Recompiled.lnk'))

      # --- the proposed folder: an install under the old name is updated, not installed twice -------------
      $realProfile = $env:USERPROFILE
      try {
          $env:USERPROFILE = Join-Path $scratch 'profile'
          Check 'default folder: Games\Shadow the Hedgehog on a new PC' ((Get-DefaultInstallFolder) -eq (Join-Path $env:USERPROFILE 'Games\Shadow the Hedgehog'))
          $oldInstall = Join-Path $env:USERPROFILE 'Games\Shadow the Hedgehog Recompiled'
          New-Item -ItemType Directory -Force -Path $oldInstall | Out-Null
          Set-Content -LiteralPath (Join-Path $oldInstall 'install-manifest.json') -Value '{}' -Encoding UTF8
          Check 'default folder: an existing install in the old folder is proposed' ((Get-DefaultInstallFolder) -eq $oldInstall)
          New-Item -ItemType Directory -Force -Path (Join-Path $env:USERPROFILE 'Games\Shadow the Hedgehog') | Out-Null
          Set-Content -LiteralPath (Join-Path $env:USERPROFILE 'Games\Shadow the Hedgehog\install-manifest.json') -Value '{}' -Encoding UTF8
          Check 'default folder: an install in the new folder wins' ((Get-DefaultInstallFolder) -eq (Join-Path $env:USERPROFILE 'Games\Shadow the Hedgehog'))
      } finally { $env:USERPROFILE = $realProfile }

      # --- the install folder ---------------------------------------------------------------------------
      $disc = Join-Path $scratch 'disc'; New-Item -ItemType Directory -Force -Path $disc | Out-Null
      $target = Join-Path $scratch ("Caf" + [char]0xE9 + " (na" + [char]0xEF + "ve) & more\Shadow")
      $r = Test-InstallFolder $target $disc 1MB
      Check 'target: a new folder with spaces, accents, brackets and an ampersand' ($r.Ok -and -not $r.Existing) $r.Message
      New-Item -ItemType Directory -Force -Path $target | Out-Null
      $exe = Join-Path $target 'ShadowTheHedgehog.exe'
      [System.IO.File]::WriteAllBytes($exe, [byte[]](1, 2, 3))
      $r = Test-InstallFolder $target $disc 1MB
      Check 'target: an existing install is an update' ($r.Ok -and $r.Existing) $r.Message
      $held = [System.IO.File]::Open($exe, 'Open', 'Read', 'Read')
      try { $r = Test-InstallFolder $target $disc 1MB } finally { $held.Dispose() }
      Check 'target: a running game is refused, by name' (-not $r.Ok -and $r.Message -match 'ShadowTheHedgehog\.exe is running') $r.Message
      $r = Test-InstallFolder $target $disc 1MB
      Check 'target: accepted again once it is closed' $r.Ok $r.Message
      # a program really running from the folder (Windows still lets its file be opened for writing)
      Copy-Item (Join-Path $env:SystemRoot 'System32\timeout.exe') $exe -Force
      $live = Start-Process -FilePath $exe -ArgumentList '/t', '30', '/nobreak' -PassThru -WindowStyle Hidden; Start-Sleep -Milliseconds 800
      try { $r = Test-InstallFolder $target $disc 1MB } finally { try { $live.Kill() } catch {}; $null = $live.WaitForExit(5000) }
      Check 'target: a game that is really running is refused, by name' (-not $r.Ok -and $r.Message -match 'ShadowTheHedgehog\.exe is running') $r.Message
      Check 'target: the disc folder itself is refused' (-not (Test-InstallFolder (Join-Path $disc 'in') $disc 1MB).Ok)
      Check 'target: a drive root is refused' (-not (Test-InstallFolder 'C:\' $disc 1MB).Ok)

      $admin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
      if (-not $admin) {
          $r = Test-InstallFolder (Join-Path $env:ProgramFiles 'Nukkoro Write Test\Shadow') $disc 1MB
          Check 'target: a folder Windows does not let this user write in is refused, in plain words' (-not $r.Ok -and $r.Message -match 'does not let you write') $r.Message
      }
      Check 'target: no probe file is left behind' (@(Get-ChildItem -LiteralPath $scratch -Recurse -Force -Filter '.nukkoro-write-test-*').Count -eq 0)
      Check 'tools: a Windows SDK is seen on this PC' (Test-WindowsSdk)
      $older = $null; $py = Find-Python3 ([ref]$older)
      Check 'tools: the Python found is 3.10 or newer' ($py -and ((& $py -c 'import sys; print(sys.version_info >= (3, 10))') -eq 'True')) "$py"

      # --- a Python under a folder with letters outside ASCII (C:\Users\<such a name>): its path must arrive whole ----
      $venv = Join-Path $scratch ("J" + [char]0xF6 + "rg " + [char]0x151 + "\venv")
      & $py -m venv --without-pip $venv 2>$null | Out-Null
      $vexe = Join-Path $venv 'Scripts\python.exe'
      if (Test-Path -LiteralPath $vexe) {
          $info = Get-PythonInfo $vexe
          Check 'tools: the path of a Python in a non-ASCII folder is read back exactly' ($info -and $info.Exe -ieq $vexe -and (Test-Path -LiteralPath $info.Exe)) "$($info.Exe)"
          $asWindow = & powershell.exe -NoProfile -Command "[Console]::OutputEncoding = [Text.UTF8Encoding]::new(`$false); Import-Module '$((Join-Path (Split-Path -Parent $PSScriptRoot) 'InstallCore.psm1'))' -Force; (Get-PythonInfo '$vexe').Exe -ieq '$vexe'"
          Check 'tools: the same when read as the setup window reads it (UTF-8)' ("$asWindow" -eq 'True') "$asWindow"
          $env:NUKKORO_PYTHON = $vexe
          try { Check 'tools: NUKKORO_PYTHON names the interpreter to use' ((Find-Python3) -ieq $vexe) } finally { $env:NUKKORO_PYTHON = $null }
      } else { Check 'tools: a test Python could be made in a non-ASCII folder' $false }
      Check 'tools: something that is not Python is not taken for one' ($null -eq (Get-PythonInfo (Join-Path $env:SystemRoot 'System32\whoami.exe')))
      Check 'tools: no Visual Studio installer is running, so nothing is waited for' ((Wait-VisualStudioInstaller) -le 1)
      $semi = Join-Path $scratch 'disc; copy'; New-Item -ItemType Directory -Force -Path $semi | Out-Null
      Check 'disc: a folder with a semicolon is refused, with the reason' ((Test-DiscFolder $semi).Message -match 'semicolon')
      $unc = Test-InstallFolder '\\nukkoro-test-server\share\Shadow' $disc 1MB
      Check 'target: a network folder that cannot be reached is refused in plain words, without an error' (-not $unc.Ok -and $unc.Message -match 'Cannot reach') $unc.Message
      $share = Test-InstallFolder ('\\localhost\' + $scratch.Substring(0,1) + '$' + $scratch.Substring(2) + '\net target') $disc 1MB
      Check 'target: a network folder that can be reached is accepted (free space not checked)' ($share.Ok -and $share.Message -match 'network folder') $share.Message
      # --- full speed for the build: every process of a step is taken out of Windows' background throttling -------
      Add-Type -Namespace NukkoroTest -Name QosRead -MemberDefinition @"
[System.Runtime.InteropServices.StructLayout(System.Runtime.InteropServices.LayoutKind.Sequential)]
public struct PT { public uint Version; public uint ControlMask; public uint StateMask; }
[System.Runtime.InteropServices.DllImport("kernel32.dll")] public static extern System.IntPtr OpenProcess(uint access, bool inherit, int pid);
[System.Runtime.InteropServices.DllImport("kernel32.dll")] public static extern bool GetProcessInformation(System.IntPtr process, int cls, ref PT info, int size);
[System.Runtime.InteropServices.DllImport("kernel32.dll")] public static extern bool CloseHandle(System.IntPtr handle);
public static string State(int pid) { System.IntPtr h = OpenProcess(0x1000, false, pid); if (h == System.IntPtr.Zero) return "no access"; PT p = new PT(); p.Version = 1; bool ok = GetProcessInformation(h, 4, ref p, 12); CloseHandle(h); return ok ? (p.ControlMask + "/" + p.StateMask) : "error"; }
"@
      $step = Start-Process -FilePath $env:ComSpec -ArgumentList '/c', 'ping -n 8 127.0.0.1 >nul' -PassThru -WindowStyle Hidden
      Start-Sleep -Milliseconds 900
      $grand = @(Get-CimInstance Win32_Process -Filter "ParentProcessId=$($step.Id)" | Where-Object Name -eq 'PING.EXE' | Select-Object -First 1)
      $before = if ($grand) { [NukkoroTest.QosRead]::State($grand[0].ProcessId) } else { 'none' }
      $marks = @{}
      $count = Set-BuildFullSpeed $step.Id $marks
      $after = if ($grand) { [NukkoroTest.QosRead]::State($grand[0].ProcessId) } else { 'none' }
      Check 'build speed: a step''s process and what it started are marked as not background work' ($count -ge 2 -and $before -eq '0/0' -and $after -eq '1/0' -and [NukkoroTest.QosRead]::State($step.Id) -eq '1/0') "marked $count, grandchild $before -> $after"
      Check 'build speed: a second pass marks nothing twice' ((Set-BuildFullSpeed $step.Id $marks) -eq 0)
      try { $step.Kill() } catch {}
      # --- the temporary build files: removed only in a folder the setup exe unpacked ------------------------
      $pkg = Join-Path $scratch 'NukkoroRecomp\9.9.9'
      New-Item -ItemType Directory -Force -Path "$pkg\installer", "$pkg\.build\release\sub", "$pkg\.build\setup" | Out-Null
      Copy-Item (Join-Path (Split-Path -Parent $PSScriptRoot) 'InstallCore.psm1') "$pkg\installer\InstallCore.psm1"
      Copy-Item (Join-Path (Split-Path -Parent $PSScriptRoot) 'Updater.psm1') "$pkg\installer\Updater.psm1"
      Set-Content "$pkg\.build\release\sub\big.bin" ('x' * 5000) -Encoding ASCII; Set-Content "$pkg\.build\install.log" 'log' -Encoding ASCII
      $old1 = Join-Path $scratch 'NukkoroRecomp\0.0.1'; $old2 = Join-Path $scratch 'NukkoroRecomp\0.0.2'; $other = Join-Path $scratch 'NukkoroRecomp\notes'
      New-Item -ItemType Directory -Force -Path $old1, $old2, $other | Out-Null
      Set-Content "$old1\.unpacked" 'unpacked' -Encoding ASCII; Set-Content "$old1\file.bin" 'x' -Encoding ASCII; Set-Content "$old2\mine.txt" 'x' -Encoding ASCII; Set-Content "$other\.unpacked" 'x' -Encoding ASCII
      $clean = { param($module, $keep) $env:NUKKORO_KEEP_BUILD = $keep; Import-Module $module -Force; Remove-BuildFiles }
      $run = { param($keep) $ps = [powershell]::Create().AddScript($clean).AddArgument("$pkg\installer\InstallCore.psm1").AddArgument($keep); try { [double]($ps.Invoke() | Select-Object -Last 1) } finally { $ps.Dispose() } }
      $freed = & $run ''
      Check 'build files: nothing is removed in a folder the setup exe did not unpack (no marker)' ($freed -eq 0 -and (Test-Path "$pkg\.build\release\sub\big.bin") -and (Test-Path $old1))
      Set-Content "$pkg\.unpacked" 'unpacked x' -Encoding ASCII
      $freed = & $run ''
      Check 'build files: nothing is removed without a packaged revision (a clone)' ($freed -eq 0 -and (Test-Path "$pkg\.build\release\sub\big.bin"))
      Set-Content "$pkg\installer\revision.txt" ('a' * 40) -Encoding ASCII
      $freed = & $run '1'
      Check 'build files: NUKKORO_KEEP_BUILD=1 keeps them' ($freed -eq 0 -and (Test-Path "$pkg\.build\release\sub\big.bin"))
      $freed = & $run ''
      Check 'build files: removed after an install from an unpacked package, the log stays' ($freed -gt 5000 -and -not (Test-Path "$pkg\.build\release") -and -not (Test-Path "$pkg\.build\setup") -and (Test-Path "$pkg\.build\install.log") -and (Test-Path "$pkg\installer\InstallCore.psm1"))
      Check 'build files: an earlier version the setup exe unpacked is removed' (-not (Test-Path $old1))
      Check 'build files: other folders beside it are left alone' ((Test-Path "$old2\mine.txt") -and (Test-Path "$other\.unpacked"))
      Import-Module (Join-Path (Split-Path -Parent $PSScriptRoot) 'InstallCore.psm1') -Force
      # --- the backend, started the way the setup window starts it ---------------------------------------
      function Invoke-Backend { $out = & powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass -File $backend @args 2>$null; [pscustomobject]@{ Exit = $LASTEXITCODE; Out = @($out) } }
      $missing = Join-Path $scratch 'no such disc'
      $b = Invoke-Backend install $missing $target 0 0 none none
      $parsed = $null; try { $parsed = $b.Out[-1] | ConvertFrom-Json } catch {}
      Check 'backend: install without a Japanese disc answers in JSON' ($b.Exit -eq 1 -and $parsed -and $parsed.type -eq 'error') "exit $($b.Exit): $($b.Out -join ' ')"
      $b = Invoke-Backend check-target $target $disc
      $parsed = $null; try { $parsed = $b.Out[-1] | ConvertFrom-Json } catch {}
      Check 'backend: check-target with an accented path' ($b.Exit -eq 0 -and $parsed -and $parsed.ok -and $parsed.path -eq $target) "exit $($b.Exit): $($b.Out -join ' ')"
      $b = Invoke-Backend check-disc $missing
      $parsed = $null; try { $parsed = $b.Out[-1] | ConvertFrom-Json } catch {}
      Check 'backend: check-disc of a missing folder' ($b.Exit -eq 0 -and $parsed -and -not $parsed.ok -and $parsed.message -match 'Folder not found') "exit $($b.Exit): $($b.Out -join ' ')"
      $b = Invoke-Backend prereqs
      $parsed = $null; try { $parsed = $b.Out[-1] | ConvertFrom-Json } catch {}
      Check 'backend: prereqs lists three tools' ($b.Exit -eq 0 -and @($parsed).Count -eq 3) "exit $($b.Exit): $($b.Out -join ' ')"
      # --- fetching a missing tool: download, signature check, start, wait (a local server stands in for the vendor) ---
      $plans = @('vs', 'cmake', 'python', 'webview2' | ForEach-Object { Get-ToolPlan $_ })
      Check 'tools: every tool has a plan with an https address or an installer on this PC, and runs unattended' (@($plans | Where-Object { $_ -and $_.Text -and ($_.Modify -or $_.Url -like 'https://*') -and $_.Arguments -match '/passive|--passive|/silent' }).Count -eq 4)
      Check 'tools: an unknown tool has none' ($null -eq (Get-ToolPlan 'other'))
      $signed = Join-Path $env:SystemRoot 'System32\whoami.exe'        # signed by Microsoft, harmless to run
      $unsigned = Join-Path $scratch 'unsigned.exe'; [System.IO.File]::WriteAllBytes($unsigned, [System.IO.File]::ReadAllBytes($signed)[0..4095])
      $port = 0
      $listener = $null
      foreach ($candidate in 47811..47830) { try { $listener = New-Object System.Net.HttpListener; $listener.Prefixes.Add("http://127.0.0.1:$candidate/"); $listener.Start(); $port = $candidate; break } catch { $listener = $null } }
      if ($listener) {
          $server = [powershell]::Create().AddScript({ param($listener, $signed, $unsigned)
              while ($listener.IsListening) {
                  try { $context = $listener.GetContext() } catch { break }
                  $file = if ($context.Request.Url.AbsolutePath -eq '/signed.exe') { $signed } elseif ($context.Request.Url.AbsolutePath -eq '/unsigned.exe') { $unsigned } else { $null }
                  if ($file) { $bytes = [System.IO.File]::ReadAllBytes($file); $context.Response.OutputStream.Write($bytes, 0, $bytes.Length) } else { $context.Response.StatusCode = 404 }
                  $context.Response.Close()
              } }).AddArgument($listener).AddArgument($signed).AddArgument($unsigned)
          $pending = $server.BeginInvoke()
          try {
              $plan = [pscustomobject]@{ Key = 't'; Name = 'Test tool'; Url = "http://127.0.0.1:$port/signed.exe"; File = 'nukkoro-test-signed.exe'; Signer = 'Microsoft Corporation'; Arguments = '/?'; OkCodes = @(0, 1); Modify = $null; Text = 't'; Marker = $null }
              $r = Install-Tool 't' $plan
              Check 'tools: a file signed by the named vendor is run and waited for' ($r.Ok -and $null -ne $r.ExitCode) $r.Message
              $plan.OkCodes = @(99)
              $r = Install-Tool 't' $plan
              Check 'tools: an installer that ends with a failure code is reported' (-not $r.Ok -and $r.Message -match 'ended with code') $r.Message
              $plan.OkCodes = @(0, 1)
              # the whole automatic step, with the stand-in: Python "missing", fetched, checked again
              $done = Join-Path $env:TEMP 'NukkoroSetup\selftest-tool.done'; Remove-Item $done -Force -ErrorAction SilentlyContinue
              $env:NUKKORO_TEST_MISSING = 'python'; $env:NUKKORO_TEST_TOOL_URL = "http://127.0.0.1:$port/signed.exe"
              try {
                  $before = @(Test-Prerequisites | Where-Object { -not $_.Ok } | ForEach-Object Key)
                  $lines = New-Object System.Collections.ArrayList
                  $m = Install-MissingTools { param($e) [void]$lines.Add($e.text) }
                  Check 'tools: the automatic step installs what is missing and checks again' ($before -contains 'python' -and $m.Ok -and @($m.Prerequisites | Where-Object { -not $_.Ok }).Count -eq 0 -and $lines.Count -ge 2) "$($m.Message) | $($lines -join ' ')"
                  Remove-Item $done -Force -ErrorAction SilentlyContinue
                  $env:NUKKORO_TEST_TOOL_URL = "http://127.0.0.1:$port/unsigned.exe"
                  $m = Install-MissingTools
                  Check 'tools: the automatic step stops on a file it must not run' (-not $m.Ok -and $m.Message -match 'not signed') $m.Message
              } finally { $env:NUKKORO_TEST_MISSING = $null; $env:NUKKORO_TEST_TOOL_URL = $null; Remove-Item $done -Force -ErrorAction SilentlyContinue }
              $plan.Signer = 'Python Software Foundation'
              $r = Install-Tool 't' $plan
              Check 'tools: a file signed by somebody else is refused and deleted' (-not $r.Ok -and $r.Message -match 'not signed by Python Software Foundation' -and -not (Test-Path (Join-Path $env:TEMP 'NukkoroSetup\nukkoro-test-signed.exe'))) $r.Message
              $plan.Signer = 'Microsoft Corporation'; $plan.Url = "http://127.0.0.1:$port/unsigned.exe"; $plan.File = 'nukkoro-test-unsigned.exe'
              $r = Install-Tool 't' $plan
              Check 'tools: an unsigned file is refused and deleted' (-not $r.Ok -and $r.Message -match 'not signed' -and -not (Test-Path (Join-Path $env:TEMP 'NukkoroSetup\nukkoro-test-unsigned.exe'))) $r.Message
              $plan.Url = "http://127.0.0.1:$port/missing.exe"
              $r = Install-Tool 't' $plan
              Check 'tools: a failed download is reported' (-not $r.Ok -and $r.Message -match 'download of Test tool failed') $r.Message
          } finally { $listener.Stop(); $server.Dispose(); Remove-Item (Join-Path $env:TEMP 'NukkoroSetup\nukkoro-test-*.exe') -Force -ErrorAction SilentlyContinue }
      } else { Check 'tools: a local test server could be started' $false }
      $b = Invoke-Backend get-tool other
      $parsed = $null; try { $parsed = $b.Out[-1] | ConvertFrom-Json } catch {}
      Check 'backend: get-tool refuses an unknown tool' ($parsed -and -not $parsed.ok -and $parsed.message -match 'Unknown tool') "exit $($b.Exit): $($b.Out -join ' ')"
  }

    # --- Check for updates (Updater.psm1, Update.ps1): a local server stands in for GitHub ------------------
    $here = Split-Path -Parent $PSScriptRoot
    Import-Module (Join-Path $here 'Updater.psm1') -Force
    $v = { param($text) ConvertTo-UpdateVersion $text }
    Check 'updater: versions compare as numbers (0.0.10 is newer than 0.0.9)' ((Compare-UpdateVersion (& $v 'v0.0.10') (& $v '0.0.9')) -eq 1)
    Check 'updater: v0.0.6 and 0.0.6 are the same version' ((Compare-UpdateVersion (& $v 'v0.0.6') (& $v '0.0.6')) -eq 0)
    Check 'updater: 0.9.0 is older than 1.0.0' ((Compare-UpdateVersion (& $v '0.9.0') (& $v 'v1.0.0')) -eq -1)
    Check 'updater: a pre-release name or other text is not a version' ($null -eq (& $v 'v0.0.7-rc1') -and $null -eq (& $v 'latest') -and $null -eq (& $v ''))
    $okUrls = @('https://github.com/ZenKazeX/NukkoroRecomp/releases/download/v0.0.7/NukkoroRecomp-0.0.7-Setup.exe', 'https://objects.githubusercontent.com/x', 'https://release-assets.githubusercontent.com/x')
    $badUrls = @('http://github.com/x', 'https://github.com.example.org/x', 'https://example.org/github.com/x', 'https://github.com:8443/x', 'file:///C:/Windows/notepad.exe', 'not a url')
    Check 'updater: downloads only from GitHub over https' (@($okUrls | Where-Object { Test-UpdateUrl $_ }).Count -eq 3 -and @($badUrls | Where-Object { Test-UpdateUrl $_ }).Count -eq 0)
    $notes = ConvertTo-PlainNotes ("## Fixes`r`n`r`n* **Bold** fix, see [the issue](https://github.com/x/1)`r`n![picture](a.png)`r`n<!-- hidden -->`r`n---`r`n" + ((1..40 | ForEach-Object { "- line $_" }) -join "`n"))
    Check 'updater: release notes become short plain text' ($notes -match '^Fixes' -and $notes -match '- Bold fix, see the issue' -and $notes -notmatch '\*\*|https|picture|hidden|---' -and $notes -match '\.\.\.$' -and @($notes -split "`n").Count -le 15) $notes

    # A fake install: brackets and spaces in its path (Start-Process and wildcard paths fail there), a disc folder.
    $inst = Join-Path $scratch 'upd [x] install'
    $updDisc = Join-Path $scratch 'upd disc'
    [void][IO.Directory]::CreateDirectory($inst); [void][IO.Directory]::CreateDirectory($updDisc)
    [IO.File]::WriteAllText((Join-Path $inst 'install-manifest.json'), '{"schema":1,"product":"Shadow the Hedgehog","files":[]}')
    $writeInfo = { param($version) [IO.File]::WriteAllText((Join-Path $inst 'install-info.json'), (([ordered]@{ installed = '2026-12-08T10:00:00'; version = $version; disc_folder = $updDisc }) | ConvertTo-Json)) }
    & $writeInfo '0.0.6'
    $iv = Get-InstalledVersion $inst
    Check 'updater: the installed version is read from install-info.json' ($iv -and $iv.Version -eq '0.0.6' -and $iv.Source -eq 'install-info.json')

    $asset = New-Object byte[] 300000; (New-Object Random 7).NextBytes($asset)
    $assetSha = -join ([Security.Cryptography.SHA256]::Create().ComputeHash($asset) | ForEach-Object { $_.ToString('x2') })
    $routes = [hashtable]::Synchronized(@{}); $seen = [Collections.ArrayList]::Synchronized((New-Object Collections.ArrayList))
    $port = 0; $listener = $null
    foreach ($candidate in 47841..47860) { try { $listener = New-Object System.Net.HttpListener; $listener.Prefixes.Add("http://127.0.0.1:$candidate/"); $listener.Start(); $port = $candidate; break } catch { $listener = $null } }
    if (-not $listener) { Check 'updater: a local test server could be started' $false }
    else {
        $server = [powershell]::Create().AddScript({ param($listener, $routes, $seen)
            while ($listener.IsListening) {
                try { $context = $listener.GetContext() } catch { break }
                $path = $context.Request.Url.AbsolutePath
                [void]$seen.Add([pscustomobject]@{ Path = $path; Agent = $context.Request.UserAgent; Headers = @($context.Request.Headers.AllKeys) })
                $route = $routes[$path]
                if (-not $route) { $context.Response.StatusCode = 404 }
                elseif ($route.Redirect) { $context.Response.StatusCode = 302; $context.Response.RedirectLocation = $route.Redirect }
                else { $context.Response.ContentType = $route.Type; $context.Response.ContentLength64 = $route.Body.Length; $context.Response.OutputStream.Write($route.Body, 0, $route.Body.Length) }
                try { $context.Response.Close() } catch {}
            } }).AddArgument($listener).AddArgument($routes).AddArgument($seen)
        $pending = $server.BeginInvoke()
        $base = "http://127.0.0.1:$port"
        $realTemp = $env:TEMP
        try {
            $env:TEMP = Join-Path $scratch 'temp'; [void][IO.Directory]::CreateDirectory($env:TEMP)
            $routes['/dl/setup.exe'] = @{ Type = 'application/octet-stream'; Body = $asset }
            $routes['/dl/redirect.exe'] = @{ Redirect = "$base/dl/setup.exe" }
            $routes['/dl/away.exe'] = @{ Redirect = "http://localhost:$port/dl/setup.exe" }
            $release = {
                param([string]$name, [string]$tag, $assets = @(), [bool]$draft = $false, [bool]$prerelease = $false)
                $json = [ordered]@{ tag_name = $tag; name = "Nukkoro Recompiled $tag"; draft = $draft; prerelease = $prerelease
                                    html_url = "https://github.com/ZenKazeX/NukkoroRecomp/releases/tag/$tag"; body = "## What's new`n- **Faster** loading"; assets = @($assets) } | ConvertTo-Json -Depth 5
                $routes["/api/$name"] = @{ Type = 'application/json'; Body = [Text.Encoding]::UTF8.GetBytes($json) }
            }
            $setupAsset = { param([string]$version, [string]$path = '/dl/setup.exe', $digest = "sha256:$assetSha", [string]$url = '')
                [ordered]@{ name = "NukkoroRecomp-$version-Setup.exe"; size = $asset.Length; digest = $digest
                            browser_download_url = $(if ($url) { $url } else { "$base$path" }) } }
            & $release 'newer' 'v0.0.7' @((& $setupAsset '0.0.7'), [ordered]@{ name = 'NukkoroRecomp-0.0.7.zip'; size = 1; digest = $null; browser_download_url = "$base/dl/zip" })
            & $release 'same' 'v0.0.6' @(& $setupAsset '0.0.6')
            & $release 'older' 'v0.0.5' @(& $setupAsset '0.0.5')
            & $release 'draft' 'v0.0.9' @(& $setupAsset '0.0.9') $true
            & $release 'pre' 'v0.0.9' @(& $setupAsset '0.0.9') $false $true
            & $release 'noasset' 'v0.0.7' @([ordered]@{ name = 'NukkoroRecomp-0.0.7.zip'; size = 1; digest = $null; browser_download_url = "$base/dl/zip" })
            & $release 'foreign' 'v0.0.7' @(& $setupAsset '0.0.7' -url 'https://example.org/NukkoroRecomp-0.0.7-Setup.exe')
            & $release 'baddigest' 'v0.0.7' @(& $setupAsset '0.0.7' -digest ('sha256:' + ('0' * 64)))
            & $release 'nodigest' 'v0.0.7' @(& $setupAsset '0.0.7' -digest $null)
            & $release 'redirect' 'v0.0.7' @(& $setupAsset '0.0.7' '/dl/redirect.exe')
            & $release 'away' 'v0.0.7' @(& $setupAsset '0.0.7' '/dl/away.exe')
            $use = { param($name) $env:NUKKORO_TEST_UPDATE_URL = if ($name -like 'http*') { $name } else { "$base/api/$name" } }

            & $use 'newer'; $c = Get-UpdateCheck $inst
            Check 'updater: newer: version 0.0.7 is offered over 0.0.6, with plain notes and a checksum' ($c.ok -and $c.state -eq 'newer' -and $c.installed -eq '0.0.6' -and $c.latest -eq '0.0.7' -and $c.asset -eq 'NukkoroRecomp-0.0.7-Setup.exe' -and $c.verifiable -and $c.notes -match '- Faster loading' -and -not $c.blocker -and $c.message -eq 'Version 0.0.7 is available.') ($c | ConvertTo-Json -Compress)
            $api = @($seen | Where-Object { $_.Path -eq '/api/newer' }) | Select-Object -Last 1
            Check 'updater: the request carries only a generic name (User-Agent NukkoroUpdater), no user data' ($api -and $api.Agent -eq 'NukkoroUpdater' -and -not ($api.Headers | Where-Object { $_ -in 'Authorization', 'Cookie', 'Referer', 'From' })) "$($api.Agent) | $($api.Headers -join ',')"
            & $use 'same'; $c = Get-UpdateCheck $inst
            Check 'updater: same: "You have the newest version (0.0.6)"' ($c.ok -and $c.state -eq 'current' -and $c.message -eq 'You have the newest version (0.0.6).') $c.message
            & $use 'older'; $c = Get-UpdateCheck $inst
            Check 'updater: older: nothing is offered when this install is newer than the release' ($c.ok -and $c.state -eq 'ahead') $c.message
            & $use 'draft'; $c1 = Get-UpdateCheck $inst; & $use 'pre'; $c2 = Get-UpdateCheck $inst
            Check 'updater: drafts and prereleases are never offered' ($c1.ok -and $c1.state -eq 'current' -and $c2.ok -and $c2.state -eq 'current') "$($c1.message) | $($c2.message)"
            & $use 'http://127.0.0.1:1/api/none'; $c = Get-UpdateCheck $inst
            Check 'updater: offline: a friendly message, nothing else' (-not $c.ok -and $c.state -eq 'error' -and $c.message -match '^Could not reach GitHub') $c.message
            & $use 'gone'; $c = Get-UpdateCheck $inst
            Check 'updater: no release at the address (404): said in plain words' (-not $c.ok -and $c.message -match 'no release') $c.message
            & $use 'noasset'; $c = Get-UpdateCheck $inst
            Check 'updater: missing asset: the new version is named, nothing to download' (-not $c.ok -and $c.message -match '0\.0\.7' -and $c.message -match 'not on the release page') $c.message
            & $use 'foreign'; $c = Get-UpdateCheck $inst
            Check 'updater: a setup file outside GitHub is not offered' (-not $c.ok -and $c.message -match 'not on the release page') $c.message

            $folder = Join-Path $scratch 'downloads'
            & $use 'baddigest'; $c = Get-UpdateCheck $inst
            $r = Save-UpdateAsset (Select-UpdateAsset (Get-LatestRelease) '0.0.7') $folder
            Check 'updater: bad digest: refused, the file is deleted and not started' ($c.verifiable -and -not $r.Ok -and $r.Message -match 'does not match' -and @(Get-ChildItem -LiteralPath $folder -File).Count -eq 0) $r.Message
            & $use 'nodigest'; $c = Get-UpdateCheck $inst
            $noDigest = Select-UpdateAsset (Get-LatestRelease) '0.0.7'
            $r = Save-UpdateAsset $noDigest $folder
            Check 'updater: no digest: the check says it cannot be verified, and nothing is downloaded without consent' ($c.ok -and $c.state -eq 'newer' -and -not $c.verifiable -and -not $r.Ok -and $r.Message -match 'cannot be verified' -and @(Get-ChildItem -LiteralPath $folder -File).Count -eq 0) $r.Message
            $r = Save-UpdateAsset $noDigest $folder -AllowUnverified
            Check 'updater: no digest, accepted: downloaded, marked as not verified' ($r.Ok -and -not $r.Verified -and $r.Sha256 -eq $assetSha -and $r.Message -match 'could not be verified') $r.Message
            & $use 'away'
            $r = Save-UpdateAsset (Select-UpdateAsset (Get-LatestRelease) '0.0.7') $folder
            Check 'updater: a redirect to another host is not followed' (-not $r.Ok -and $r.Message -match 'unexpected') $r.Message
            & $use 'redirect'
            $progress = New-Object Collections.ArrayList
            $r = Save-UpdateAsset (Select-UpdateAsset (Get-LatestRelease) '0.0.7') $folder -OnProgress { param($f) [void]$progress.Add($f) }
            Check 'updater: newer: downloaded through a redirect, verified, with progress' ($r.Ok -and $r.Verified -and (Test-Path -LiteralPath $r.File) -and $progress.Count -ge 2 -and $progress[-1] -eq 1.0 -and (Split-Path -Leaf $r.File) -eq 'NukkoroRecomp-0.0.7-Setup.exe') $r.Message
            Write-UpdatePending $folder $inst '0.0.7' $r
            $s = Start-UpdateSetup $inst $folder -DryRun
            Check 'updater: the setup is started with the install folder and the disc folder chosen' ($s.Ok -and $s.Arguments -eq ('--target "' + $inst + '" --disc "' + $updDisc + '"')) $s.Arguments
            $s = Start-UpdateSetup (Join-Path $scratch 'another install') $folder -DryRun
            Check 'updater: a download for another folder is not started' (-not $s.Ok) $s.Message
            [IO.File]::WriteAllBytes($r.File, [byte[]](1, 2, 3))
            $s = Start-UpdateSetup $inst $folder -DryRun
            Check 'updater: a setup file changed after the download is not started' (-not $s.Ok -and $s.Message -match 'changed or is gone') $s.Message
            Check 'updater: quoting keeps a path ending in a backslash whole' ((ConvertTo-QuotedArgument 'C:\a b\') -eq '"C:\a b\\"' -and (ConvertTo-QuotedArgument 'x"y') -eq '"x\"y"')

            # The game running from the install folder: the check says so, and nothing is downloaded or started.
            & $use 'newer'
            $gameExe = Join-Path $inst 'ShadowTheHedgehog.exe'
            Copy-Item -LiteralPath (Join-Path $env:SystemRoot 'System32\timeout.exe') -Destination $gameExe -Force
            $start = New-Object Diagnostics.ProcessStartInfo $gameExe, '/t 30 /nobreak'
            $start.UseShellExecute = $false; $start.CreateNoWindow = $true
            $live = [Diagnostics.Process]::Start($start); Start-Sleep -Milliseconds 800
            try {
                $c = Get-UpdateCheck $inst
                $r2 = Save-UpdateAsset (Select-UpdateAsset (Get-LatestRelease) '0.0.7') $folder
                Write-UpdatePending $folder $inst '0.0.7' $r2
                $s = Start-UpdateSetup $inst $folder -DryRun
                $out = & powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass -File (Join-Path $here 'Update.ps1') -InstallPath $inst -Download -Json 2>$null
                $dlExit = $LASTEXITCODE
            } finally { try { $live.Kill() } catch {}; [void]$live.WaitForExit(5000) }
            Check 'updater: game running: the check names it, plainly' ($c.ok -and $c.state -eq 'newer' -and $c.blocker -eq 'The game is running. Close it, then select Check again.') $c.blocker
            Check 'updater: game running: the setup is not started' (-not $s.Ok -and $s.Message -match 'game is running') $s.Message
            $last = $null; try { $last = @($out)[-1] | ConvertFrom-Json } catch {}
            Check 'updater: game running: Update.ps1 -Download refuses before downloading' ($dlExit -eq 1 -and $last -and $last.type -eq 'error' -and $last.message -match 'game is running') "exit $dlExit $($out -join ' ')"
            Remove-Item -LiteralPath $gameExe -Force -ErrorAction SilentlyContinue

            # Update.ps1 as the window runs it (powershell.exe -File ... -Json): check, download, start (dry run).
            $runUpdate = { $o = & powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass -File (Join-Path $here 'Update.ps1') -InstallPath $inst -Json @args 2>$null; [pscustomobject]@{ Exit = $LASTEXITCODE; Out = @($o) } }
            $u = & $runUpdate -Check
            $parsed = $null; try { $parsed = $u.Out[-1] | ConvertFrom-Json } catch {}
            Check 'updater: Update.ps1 -Check answers in one line of JSON' ($u.Exit -eq 0 -and $u.Out.Count -eq 1 -and $parsed.state -eq 'newer' -and $parsed.latest -eq '0.0.7') "exit $($u.Exit): $($u.Out -join ' ')"
            $u = & $runUpdate -Download
            $events = @($u.Out | ForEach-Object { try { $_ | ConvertFrom-Json } catch { $null } } | Where-Object { $_ })
            $done = $events | Where-Object { $_.type -eq 'done' }
            Check 'updater: Update.ps1 -Download streams progress and ends with done, verified' ($u.Exit -eq 0 -and @($events | Where-Object { $_.type -eq 'progress' }).Count -ge 2 -and $done -and $done.verified -and $done.version -eq '0.0.7' -and (Test-Path -LiteralPath (Join-Path $env:TEMP 'NukkoroUpdate\NukkoroRecomp-0.0.7-Setup.exe'))) "exit $($u.Exit): $($u.Out -join ' ')"
            $u = & $runUpdate -Run -DryRun
            $parsed = $null; try { $parsed = $u.Out[-1] | ConvertFrom-Json } catch {}
            Check 'updater: Update.ps1 -Run starts the downloaded setup for this folder (dry run)' ($u.Exit -eq 0 -and $parsed.ok -and $parsed.arguments -match [regex]::Escape($inst)) "exit $($u.Exit): $($u.Out -join ' ')"
            & $use 'nodigest'
            $u = & $runUpdate -Download
            $parsed = $null; try { $parsed = $u.Out[-1] | ConvertFrom-Json } catch {}
            Check 'updater: Update.ps1 -Download of an unverifiable file needs -AllowUnverified' ($u.Exit -eq 1 -and $parsed.type -eq 'error' -and $parsed.message -match 'cannot be verified') "exit $($u.Exit): $($u.Out -join ' ')"
            & $use 'http://127.0.0.1:1/api/none'
            $u = & $runUpdate -Check
            $parsed = $null; try { $parsed = $u.Out[-1] | ConvertFrom-Json } catch {}
            Check 'updater: Update.ps1 -Check offline: JSON with the friendly message' ($u.Exit -eq 0 -and -not $parsed.ok -and $parsed.message -match 'Could not reach GitHub') "exit $($u.Exit): $($u.Out -join ' ')"
            $o = & powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass -File (Join-Path $here 'Update.ps1') -InstallPath $scratch -Check -Json 2>$null
            $parsed = $null; try { $parsed = @($o)[-1] | ConvertFrom-Json } catch {}
            Check 'updater: Update.ps1 refuses a folder the setup did not install' ($LASTEXITCODE -eq 1 -and -not $parsed.ok -and $parsed.message -match 'not a folder the setup installed') "$o"

            # An install without a recorded version: the newest release is offered.
            & $use 'newer'
            [IO.File]::WriteAllText((Join-Path $inst 'install-info.json'), '{"installed":"2026-12-08T10:00:00"}')
            $c = Get-UpdateCheck $inst
            Check 'updater: an install without a recorded version is offered the newest release' ($c.ok -and $c.state -eq 'newer' -and $c.installed -eq '') $c.message
        } finally {
            $env:TEMP = $realTemp; $env:NUKKORO_TEST_UPDATE_URL = $null
            $listener.Stop(); $server.Dispose()
        }
    }

    # The install side: the version recorded, the Start menu shortcut, the uninstaller or update check in use.
    $pkg2 = Join-Path $scratch 'pkg2\NukkoroRecomp\1.2.3'
    New-Item -ItemType Directory -Force -Path "$pkg2\installer" | Out-Null
    foreach ($name in 'InstallCore.psm1', 'Updater.psm1') { Copy-Item (Join-Path $here $name) "$pkg2\installer\$name" }
    $ask = { param($module) $ps = [powershell]::Create().AddScript({ param($m) Import-Module $m -Force; Get-PackageVersion }).AddArgument($module); try { [string]($ps.Invoke() | Select-Object -Last 1) } finally { $ps.Dispose() } }
    $fromFolder = & $ask "$pkg2\installer\InstallCore.psm1"
    Set-Content -LiteralPath "$pkg2\installer\version.txt" -Value '0.0.7' -Encoding ASCII
    $fromFile = & $ask "$pkg2\installer\InstallCore.psm1"
    Check 'install: the package version comes from installer\version.txt, else from its folder name' ($fromFolder -eq '1.2.3' -and $fromFile -eq '0.0.7') "$fromFolder / $fromFile"
    Check 'install: a clone has no package version' ((Get-PackageVersion) -eq '' -or (Test-Path (Join-Path $here 'version.txt'))) (Get-PackageVersion)

    $fakeInstall = Join-Path $scratch 'fake install'
    $menu = Join-Path $scratch 'menu\Shadow the Hedgehog'
    New-Item -ItemType Directory -Force -Path $fakeInstall | Out-Null
    foreach ($name in 'Uninstall.exe', 'Update.ps1') { [IO.File]::WriteAllBytes((Join-Path $fakeInstall $name), [byte[]](1)) }
    $made = @(New-GameShortcuts $fakeInstall $false $true (Join-Path $scratch 'desk') $menu)
    $link = Join-Path $menu 'Check for updates.lnk'
    $lnk = if (Test-Path -LiteralPath $link) { (New-Object -ComObject WScript.Shell).CreateShortcut($link) } else { $null }
    Check 'install: a "Check for updates" shortcut in the Start menu opens the update window for this folder' ($made -contains $link -and $lnk -and $lnk.TargetPath -ieq (Join-Path $fakeInstall 'Uninstall.exe') -and $lnk.Arguments -eq ('--update "' + $fakeInstall + '"')) "$($made -join '; ')"
    $runningUninstaller = Join-Path $fakeInstall 'Uninstall.exe'
    Copy-Item -LiteralPath (Join-Path $env:SystemRoot 'System32\timeout.exe') -Destination $runningUninstaller -Force
    $start = New-Object Diagnostics.ProcessStartInfo $runningUninstaller, '/t 30 /nobreak'
    $start.UseShellExecute = $false; $start.CreateNoWindow = $true
    $live = [Diagnostics.Process]::Start($start); Start-Sleep -Milliseconds 800
    try { $r = Test-InstallFolder $fakeInstall (Join-Path $scratch 'upd disc') 1MB } finally { try { $live.Kill() } catch {}; [void]$live.WaitForExit(5000) }
    Check 'install: an open update check (Uninstall.exe) of the folder is named before the install starts' (-not $r.Ok -and $r.Message -match 'update check') $r.Message
} finally {
    Remove-Item -LiteralPath $scratch -Recurse -Force -ErrorAction SilentlyContinue
}
Write-Host "$script:passed passed, $script:failed failed"
if ($script:failed) { exit 1 }
