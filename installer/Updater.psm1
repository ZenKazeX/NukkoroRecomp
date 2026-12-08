# "Check for updates": the logic of the updater, with no user interface (Update.ps1 is its command line, the setup
# program's update mode its window). It asks GitHub's API for the latest release, compares its version with the
# installed one, downloads only that release's own Setup.exe from GitHub's addresses, checks the file against the
# SHA-256 the API publishes, and starts it with the install folder and the disc folder chosen.
#
# Also used by the setup (InstallCore.psm1): Find-RunningProgram, the check that a program of the install is running.
#
# Test hook: NUKKORO_TEST_UPDATE_URL replaces the API address (a local server serves the release JSON and the asset;
# the asset's address must then be on the same server).

Set-StrictMode -Version 2.0

$script:UpdateApi = 'https://api.github.com/repos/ZenKazeX/NukkoroRecomp/releases/latest'
$script:UpdateAgent = 'NukkoroUpdater'
# The hosts a release's Setup.exe may come from: the address the API gives (github.com) and the hosts GitHub sends that
# address on to (it has used both names for its file storage).
$script:UpdateHosts = @('github.com', 'objects.githubusercontent.com', 'release-assets.githubusercontent.com')
# The programs of an install that must be closed before it is updated, with the names players know them by.
$script:ProgramNames = [ordered]@{
    'ShadowTheHedgehog.exe' = 'The game'
    'Settings.exe'          = 'Settings'
    'ModManager.exe'        = 'The Mod Manager'
}

# ---- running programs ------------------------------------------------------------------------------------------------

# The first of $programs (file names in $folder) that is running, or that cannot be written: @{ Program; Running; Message }
# (Running false: the file is there but cannot be opened for writing, Message says why). $null when none is.
# A running program: Windows lets its file be opened for writing and refuses only the write itself, so the processes
# are asked by name and path first.
function Find-RunningProgram([string]$folder, [string[]]$programs = @($script:ProgramNames.Keys)) {
    foreach ($program in $programs) {
        $file = Join-Path $folder $program
        if (-not (Test-Path -LiteralPath $file -PathType Leaf)) { continue }
        $name = [System.IO.Path]::GetFileNameWithoutExtension($program)
        $running = @(Get-Process -Name $name -ErrorAction SilentlyContinue | Where-Object { try { $_.Path -ieq $file } catch { $false } })
        if ($running.Count) { return [pscustomobject]@{ Program = $program; Running = $true; Message = '' } }
        try { [System.IO.File]::Open($file, 'Open', 'ReadWrite', 'None').Dispose() }
        catch [System.IO.IOException] { return [pscustomobject]@{ Program = $program; Running = $true; Message = '' } }
        catch { return [pscustomobject]@{ Program = $program; Running = $false; Message = $_.Exception.Message } }
    }
    return $null
}

# '' when the game, Settings and the Mod Manager of this install are closed; otherwise what to close, in plain words.
function Get-UpdateBlocker([string]$root) {
    $found = Find-RunningProgram $root
    if (-not $found) { return '' }
    $who = $script:ProgramNames[$found.Program]
    if (-not $found.Running) { return "$($found.Program) in the game folder cannot be replaced: $($found.Message)" }
    if ($found.Program -eq 'ShadowTheHedgehog.exe') { return 'The game is running. Close it, then select Check again.' }
    return "$who is open. Close it, then select Check again."
}

# ---- versions --------------------------------------------------------------------------------------------------------

# "v1.2.3" or "1.2.3" as three numbers, or $null for anything else (a pre-release name such as 1.2.3-rc1 included).
function ConvertTo-UpdateVersion([string]$text) {
    if ("$text".Trim() -match '^[vV]?(\d{1,6})\.(\d{1,6})\.(\d{1,6})$') { return ,([int[]]@([int]$Matches[1], [int]$Matches[2], [int]$Matches[3])) }
    return $null
}

# -1, 0 or 1 as version $left is older than, the same as, or newer than $right (each as ConvertTo-UpdateVersion gives).
function Compare-UpdateVersion([int[]]$left, [int[]]$right) {
    for ($i = 0; $i -lt 3; $i++) {
        if ($left[$i] -lt $right[$i]) { return -1 }
        if ($left[$i] -gt $right[$i]) { return 1 }
    }
    return 0
}

# The installed version: @{ Version = "x.y.z"; Source } or $null. The setup writes it into install-info.json; installs
# made before that have it only in their Installed apps entry (when the setup ran from its unpacked version folder).
function Get-InstalledVersion([string]$root) {
    $info = Join-Path $root 'install-info.json'
    if (Test-Path -LiteralPath $info -PathType Leaf) {
        try {
            $parsed = Get-Content -LiteralPath $info -Raw -Encoding UTF8 | ConvertFrom-Json
            if ($parsed.PSObject.Properties['version'] -and (ConvertTo-UpdateVersion ([string]$parsed.version))) {
                return [pscustomobject]@{ Version = [string]$parsed.version; Source = 'install-info.json' }
            }
        } catch {}
    }
    $keys = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall'
    foreach ($key in @(Get-ChildItem -LiteralPath $keys -ErrorAction SilentlyContinue | Where-Object { $_.PSChildName -like 'NukkoroShadowTheHedgehog_*' })) {
        $values = Get-ItemProperty -LiteralPath $key.PSPath -ErrorAction SilentlyContinue
        if (-not $values -or -not $values.PSObject.Properties['InstallLocation'] -or -not $values.PSObject.Properties['DisplayVersion']) { continue }
        if (([string]$values.InstallLocation).TrimEnd('\') -ine $root.TrimEnd('\')) { continue }
        if (ConvertTo-UpdateVersion ([string]$values.DisplayVersion)) { return [pscustomobject]@{ Version = [string]$values.DisplayVersion; Source = 'Installed apps' } }
    }
    return $null
}

# What install-info.json recorded about the install, as an object, or $null.
function Read-InstallInfo([string]$root) {
    $info = Join-Path $root 'install-info.json'
    if (-not (Test-Path -LiteralPath $info -PathType Leaf)) { return $null }
    try { return Get-Content -LiteralPath $info -Raw -Encoding UTF8 | ConvertFrom-Json } catch { return $null }
}

# ---- talking to GitHub -----------------------------------------------------------------------------------------------

function Get-UpdateApiUrl { if ($env:NUKKORO_TEST_UPDATE_URL) { return $env:NUKKORO_TEST_UPDATE_URL } return $script:UpdateApi }

# May a file be downloaded from $url? https on GitHub's hosts; under the test hook, also the test server's own address.
function Test-UpdateUrl([string]$url) {
    $uri = $null
    if (-not [Uri]::TryCreate($url, [UriKind]::Absolute, [ref]$uri)) { return $false }
    if ($uri.Scheme -eq 'https' -and $script:UpdateHosts -contains $uri.Host.ToLowerInvariant() -and $uri.IsDefaultPort) { return $true }
    if ($env:NUKKORO_TEST_UPDATE_URL) {
        $test = [Uri]$env:NUKKORO_TEST_UPDATE_URL
        if ($uri.Scheme -eq $test.Scheme -and $uri.Host -eq $test.Host -and $uri.Port -eq $test.Port) { return $true }
    }
    return $false
}

# A GET request as the updater sends it: a generic name, nothing about the player or the PC.
function New-UpdateRequest([string]$url, [int]$timeoutMs) {
    [Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12
    $request = [System.Net.HttpWebRequest]::Create($url)
    $request.Method = 'GET'
    $request.UserAgent = $script:UpdateAgent
    $request.Timeout = $timeoutMs
    $request.ReadWriteTimeout = $timeoutMs
    $request.AllowAutoRedirect = $false
    $request.UseDefaultCredentials = $false
    return $request
}

# The WebException inside what PowerShell threw (it wraps a .NET method's exception), or $null.
function Get-WebException($exception) {
    while ($exception -and -not ($exception -is [System.Net.WebException])) { $exception = $exception.InnerException }
    return $exception
}

# A failed request in plain words.
function Get-UpdateNetMessage($exception) {
    $exception = Get-WebException $exception
    if ($exception) {
        $status = [string]$exception.Status
        if ($exception.Response) {
            $code = [int]$exception.Response.StatusCode
            if ($code -eq 403 -or $code -eq 429) { return 'GitHub is not answering update checks from this network right now (too many checks). Try again in an hour.' }
            if ($code -eq 404) { return 'GitHub has no release of the game to offer right now. Try again later.' }
            return "GitHub answered with an error ($code). Try again later."
        }
        if ($status -in 'NameResolutionFailure', 'ConnectFailure', 'ProxyNameResolutionFailure', 'SendFailure', 'ConnectionClosed') {
            return 'Could not reach GitHub. Check the internet connection, then select Check again.'
        }
        if ($status -eq 'Timeout') { return 'GitHub did not answer in time. Check the internet connection, then select Check again.' }
        if ($status -eq 'TrustFailure' -or $status -eq 'SecureChannelFailure') { return 'The secure connection to GitHub could not be made. Check the PC''s date and time, then try again.' }
    }
    return 'Could not check for updates. Check the internet connection, then select Check again.'
}

# The latest release, as the API describes it (an object), or throws with a plain message.
function Get-LatestRelease([string]$url = (Get-UpdateApiUrl)) {
    try {
        $request = New-UpdateRequest $url 20000
        $request.Accept = 'application/vnd.github+json'
        $response = $request.GetResponse()
        try {
            if ([int]$response.StatusCode -ne 200) { throw "GitHub answered with $([int]$response.StatusCode). Try again later." }
            $reader = New-Object System.IO.StreamReader($response.GetResponseStream(), [System.Text.Encoding]::UTF8)
            $text = $reader.ReadToEnd()
        } finally { $response.Close() }
    } catch {
        if (-not (Get-WebException $_.Exception) -and $_.Exception.Message -like 'GitHub answered*') { throw }
        throw (Get-UpdateNetMessage $_.Exception)
    }
    try { return $text | ConvertFrom-Json } catch { throw 'GitHub''s answer could not be read. Try again later.' }
}

# Release notes as short plain text: no Markdown marks, links as their words, at most $maxLines lines and $maxChars.
function ConvertTo-PlainNotes([string]$body, [int]$maxLines = 14, [int]$maxChars = 900) {
    if (-not $body) { return '' }
    $text = $body -replace "`r", ''
    $text = $text -replace '<!--[\s\S]*?-->', '' -replace '<[^>]+>', ''
    $text = $text -replace '!\[[^\]]*\]\([^)]*\)', ''                  # pictures
    $text = $text -replace '\[([^\]]+)\]\([^)]*\)', '$1'                # links: their words
    $text = $text -replace '(?m)^\s{0,3}#{1,6}\s*', '' -replace '(?m)^\s*>\s?', ''
    $text = $text -replace '(?m)^(\s*)[*+]\s+', '$1- '
    $text = $text -replace '\*\*|__|`', '' -replace '(?<![\w*])\*(?=\S)|(?<=\S)\*(?![\w*])', ''
    $text = $text -replace '(?m)^\s*([-=_*])\1{2,}\s*$', ''             # rules
    $text = $text -replace '[ \t]+(?=\n)', '' -replace '\n{3,}', "`n`n"
    $lines = @($text.Trim() -split "`n")
    $cut = $false
    if ($lines.Count -gt $maxLines) { $lines = $lines[0..($maxLines - 1)]; $cut = $true }
    $text = ($lines -join "`n").Trim()
    if ($text.Length -gt $maxChars) {
        $text = $text.Substring(0, $maxChars)
        $space = $text.LastIndexOfAny([char[]]" `n")
        if ($space -gt $maxChars / 2) { $text = $text.Substring(0, $space) }
        $cut = $true
    }
    if ($cut) { $text = $text.TrimEnd() + "`n..." }
    return $text
}

# The release's own Setup.exe: @{ Name; Url; Size; Sha256 (hex, or $null when the API gives no digest) } or $null.
function Select-UpdateAsset($release, [string]$version) {
    $wanted = "NukkoroRecomp-$version-Setup.exe"
    if (-not $release.PSObject.Properties['assets']) { return $null }
    foreach ($asset in @($release.assets)) {
        if (-not $asset -or [string]$asset.name -ne $wanted) { continue }
        $url = [string]$asset.browser_download_url
        if (-not (Test-UpdateUrl $url)) { continue }
        $sha = $null
        if ($asset.PSObject.Properties['digest'] -and [string]$asset.digest -match '^sha256:([0-9a-fA-F]{64})$') { $sha = $Matches[1].ToLowerInvariant() }
        $size = if ($asset.PSObject.Properties['size']) { [long]$asset.size } else { [long]0 }
        return [pscustomobject]@{ Name = $wanted; Url = $url; Size = $size; Sha256 = $sha }
    }
    return $null
}

# The whole check for the install in $root. State: newer (an update can be installed), current (this is the newest),
# ahead (this is newer than the newest release), error (Message says why). Installed/Latest are version strings.
function Get-UpdateCheck([string]$root, $release = $null) {
    $r = [ordered]@{ ok = $false; state = 'error'; installed = ''; latest = ''; notes = ''; page = ''; message = ''
                     asset = ''; size = 0; verifiable = $false; blocker = '' }
    $installed = Get-InstalledVersion $root
    if ($installed) { $r.installed = $installed.Version }
    if (-not $release) {
        try { $release = Get-LatestRelease } catch { $r.message = [string]$_.Exception.Message; return [pscustomobject]$r }
    }
    $tag = if ($release.PSObject.Properties['tag_name']) { [string]$release.tag_name } else { '' }
    $latest = ConvertTo-UpdateVersion $tag
    $draft = $release.PSObject.Properties['draft'] -and $release.draft
    $preview = $release.PSObject.Properties['prerelease'] -and $release.prerelease
    if (-not $latest -or $draft -or $preview) {
        # Drafts and test versions are never offered; nothing else counts as the newest release.
        $r.ok = $true; $r.state = 'current'
        $r.message = if ($installed) { "You have the newest version ($($installed.Version))." } else { 'No newer version is available.' }
        return [pscustomobject]$r
    }
    $r.latest = '{0}.{1}.{2}' -f $latest[0], $latest[1], $latest[2]
    if ($release.PSObject.Properties['html_url'] -and (Test-UpdateUrl ([string]$release.html_url))) { $r.page = [string]$release.html_url }
    $order = if ($installed) { Compare-UpdateVersion (ConvertTo-UpdateVersion $installed.Version) $latest } else { -1 }
    if ($order -eq 0) { $r.ok = $true; $r.state = 'current'; $r.message = "You have the newest version ($($r.installed))."; return [pscustomobject]$r }
    if ($order -gt 0) { $r.ok = $true; $r.state = 'ahead'; $r.message = "You have version $($r.installed), newer than the latest release ($($r.latest))."; return [pscustomobject]$r }
    $r.notes = ConvertTo-PlainNotes $(if ($release.PSObject.Properties['body']) { [string]$release.body } else { '' })
    $asset = Select-UpdateAsset $release $r.latest
    if (-not $asset) {
        $r.message = "Version $($r.latest) is out, but its setup file is not on the release page yet. Try again later."
        return [pscustomobject]$r
    }
    $r.ok = $true; $r.state = 'newer'
    $r.asset = $asset.Name; $r.size = $asset.Size; $r.verifiable = [bool]$asset.Sha256
    $r.message = "Version $($r.latest) is available."
    $r.blocker = Get-UpdateBlocker $root
    return [pscustomobject]$r
}

# ---- the download ----------------------------------------------------------------------------------------------------

# The folder downloads go to, and the record of the last one (what -Run may start).
function Get-UpdateFolder { Join-Path $env:TEMP 'NukkoroUpdate' }

# Downloads $asset (Select-UpdateAsset) into $folder, following GitHub's redirects only to allowed https hosts, and
# checks it. $OnProgress gets a fraction 0..1. Returns @{ Ok; File; Sha256; Verified; Message }. A file whose SHA-256
# differs from the published one is deleted. Without a published SHA-256 the file is kept only with -AllowUnverified.
function Save-UpdateAsset($asset, [string]$folder = (Get-UpdateFolder), [switch]$AllowUnverified,
                          [scriptblock]$OnProgress = { param($fraction) }) {
    $r = [pscustomobject]@{ Ok = $false; File = $null; Sha256 = $null; Verified = $false; Message = '' }
    if (-not $asset.Sha256 -and -not $AllowUnverified) { $r.Message = 'GitHub gives no checksum for this file, so it cannot be verified. Nothing was downloaded.'; return $r }
    if (-not (Test-UpdateUrl $asset.Url)) { $r.Message = 'The setup file is not on GitHub. Nothing was downloaded.'; return $r }
    try { [void][System.IO.Directory]::CreateDirectory($folder) } catch { $r.Message = "Cannot create the download folder $($folder): $($_.Exception.Message)"; return $r }
    # Earlier downloads go first: only one setup file is ever kept.
    foreach ($old in @(Get-ChildItem -LiteralPath $folder -File -Force -ErrorAction SilentlyContinue)) { Remove-Item -LiteralPath $old.FullName -Force -ErrorAction SilentlyContinue }
    $file = Join-Path $folder $asset.Name
    $partial = "$file.partial"
    $url = $asset.Url
    $response = $null
    try {
        for ($hop = 0; ; $hop++) {
            if ($hop -gt 5) { throw 'Too many redirects.' }
            if (-not (Test-UpdateUrl $url)) { $r.Message = 'GitHub sent the download somewhere unexpected; it was stopped.'; return $r }
            $request = New-UpdateRequest $url 30000
            $request.Accept = 'application/octet-stream'
            try { $response = $request.GetResponse() }
            catch {
                $web = Get-WebException $_.Exception
                if ($web -and $web.Response) { $response = $web.Response } else { throw }
            }
            $code = [int]$response.StatusCode
            if ($code -ge 300 -and $code -lt 400) {
                $next = $response.Headers['Location']; $response.Close(); $response = $null
                if (-not $next) { throw 'A redirect without an address.' }
                $url = ([Uri]::new([Uri]$url, $next)).AbsoluteUri
                continue
            }
            if ($code -ne 200) { $response.Close(); $response = $null; $r.Message = "The download failed (GitHub answered $code). Try again later."; return $r }
            break
        }
        $total = if ($response.ContentLength -gt 0) { $response.ContentLength } else { $asset.Size }
        $sha = [System.Security.Cryptography.SHA256]::Create()
        $body = $response.GetResponseStream()   # not $input: PowerShell's own pipeline variable
        $output = [System.IO.File]::Create($partial)
        try {
            $buffer = New-Object byte[] 262144
            $done = [long]0; $shown = -1
            while (($read = $body.Read($buffer, 0, $buffer.Length)) -gt 0) {
                $output.Write($buffer, 0, $read)
                [void]$sha.TransformBlock($buffer, 0, $read, $null, 0)
                $done += $read
                if ($total -gt 0) {
                    $percent = [int][Math]::Floor(100 * [Math]::Min(1.0, $done / $total))
                    if ($percent -ne $shown) { $shown = $percent; & $OnProgress ($percent / 100.0) }
                }
            }
            [void]$sha.TransformFinalBlock($buffer, 0, 0)
        } finally { $output.Dispose(); $body.Dispose() }
        $r.Sha256 = -join ($sha.Hash | ForEach-Object { $_.ToString('x2') })
        if ($asset.Size -gt 0 -and $done -ne $asset.Size) {
            Remove-Item -LiteralPath $partial -Force -ErrorAction SilentlyContinue
            $r.Message = 'The download was incomplete. Select Update to try again.'; return $r
        }
    } catch {
        Remove-Item -LiteralPath $partial -Force -ErrorAction SilentlyContinue
        $r.Message = "The download failed. $(Get-UpdateNetMessage $_.Exception)" -replace 'Could not check for updates\. ', ''
        return $r
    } finally { if ($response) { $response.Close() } }
    if ($asset.Sha256) {
        if ($r.Sha256 -ne $asset.Sha256) {
            Remove-Item -LiteralPath $partial -Force -ErrorAction SilentlyContinue
            $r.Message = 'The downloaded file does not match the checksum GitHub publishes for it, so it was deleted and not started. Try again later.'
            return $r
        }
        $r.Verified = $true
    }
    Move-Item -LiteralPath $partial -Destination $file -Force
    $r.File = $file
    $r.Ok = $true
    $r.Message = if ($r.Verified) { 'Downloaded and verified.' } else { 'Downloaded. It could not be verified: GitHub gives no checksum for it.' }
    return $r
}

# Writes what -Run may start: the file, its SHA-256 and the install it is for.
function Write-UpdatePending([string]$folder, [string]$root, [string]$version, $saved) {
    $record = [ordered]@{ file = $saved.File; sha256 = $saved.Sha256; verified = [bool]$saved.Verified; version = $version; root = $root }
    [System.IO.File]::WriteAllText((Join-Path $folder 'pending.json'), ($record | ConvertTo-Json -Compress), (New-Object System.Text.UTF8Encoding $false))
}

# One argument quoted for CommandLineToArgvW (a path that ends in a backslash included).
function ConvertTo-QuotedArgument([string]$value) {
    $out = New-Object System.Text.StringBuilder '"'
    $slashes = 0
    foreach ($c in $value.ToCharArray()) {
        if ($c -eq [char]'\') { $slashes++; continue }
        if ($c -eq [char]'"') { [void]$out.Append([char]'\', $slashes * 2 + 1) } elseif ($slashes) { [void]$out.Append([char]'\', $slashes) }
        $slashes = 0
        [void]$out.Append($c)
    }
    if ($slashes) { [void]$out.Append([char]'\', $slashes * 2) }
    return $out.Append('"').ToString()
}

# Starts the downloaded setup for the install in $root, with that folder and the recorded disc folder chosen. The file
# must still be the one that was downloaded (its SHA-256 as recorded), and the game must be closed. -DryRun starts
# nothing and returns the command line (the tests). Returns @{ Ok; Message; File; Arguments }.
function Start-UpdateSetup([string]$root, [string]$folder = (Get-UpdateFolder), [switch]$DryRun) {
    $r = [pscustomobject]@{ Ok = $false; Message = ''; File = $null; Arguments = '' }
    $pending = Join-Path $folder 'pending.json'
    $record = $null
    try { $record = Get-Content -LiteralPath $pending -Raw -Encoding UTF8 | ConvertFrom-Json } catch {}
    if (-not $record -or -not $record.file -or ([string]$record.root).TrimEnd('\') -ine $root.TrimEnd('\')) { $r.Message = 'There is no downloaded update for this folder. Select Check again.'; return $r }
    $file = [string]$record.file
    if (-not (Test-Path -LiteralPath $file -PathType Leaf) -or (Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash -ine [string]$record.sha256) {
        $r.Message = 'The downloaded setup file has changed or is gone. Select Check again to download it again.'; return $r
    }
    $blocker = Get-UpdateBlocker $root
    if ($blocker) { $r.Message = $blocker; return $r }
    $arguments = '--target ' + (ConvertTo-QuotedArgument $root)
    $info = Read-InstallInfo $root
    if ($info -and $info.PSObject.Properties['disc_folder'] -and $info.disc_folder -and (Test-Path -LiteralPath ([string]$info.disc_folder) -PathType Container)) {
        $arguments += ' --disc ' + (ConvertTo-QuotedArgument ([string]$info.disc_folder))
    }
    $r.File = $file; $r.Arguments = $arguments
    if ($DryRun) { $r.Ok = $true; $r.Message = 'Not started (dry run).'; return $r }
    try {
        # .NET, not Start-Process: a path with [ ] in it would start nothing.
        $start = New-Object System.Diagnostics.ProcessStartInfo
        $start.FileName = $file
        $start.Arguments = $arguments
        $start.WorkingDirectory = Split-Path -Parent $file
        $start.UseShellExecute = $true
        [void][System.Diagnostics.Process]::Start($start)
    } catch { $r.Message = "The setup could not be started: $($_.Exception.Message)"; return $r }
    $r.Ok = $true
    $r.Message = "The setup of version $($record.version) is starting."
    return $r
}

Export-ModuleMember -Function Find-RunningProgram, Get-UpdateBlocker, ConvertTo-UpdateVersion, Compare-UpdateVersion, Get-InstalledVersion,
    Read-InstallInfo, Get-UpdateApiUrl, Test-UpdateUrl, Get-LatestRelease, ConvertTo-PlainNotes, Select-UpdateAsset, Get-UpdateCheck,
    Get-UpdateFolder, Save-UpdateAsset, Write-UpdatePending, ConvertTo-QuotedArgument, Start-UpdateSetup
