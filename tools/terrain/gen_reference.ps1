# Generates reference chunks with the game's own generator, headless, for tools/terrain/compare.cpp (the 1:1 terrain check).
#
# A Paper 26.3 server runs with no window (its console is this script's stdin/stdout, the process is BelowNormal priority and creates no console window). For every place asked for it runs
# `locate biome` inside the server itself, force-loads a square of chunks round what it found, saves, and releases them again. The chunks are the game's, written by Minecraft's own
# generator into ordinary region files, so the comparison never needs a Minecraft client, a window or a display.
#
# Nothing in the player's .minecraft or Falcon folders is touched: everything is made in a scratch folder of its own.
#
# The server insists on an eula.txt with eula=true: pass -AcceptEula to say you agree to Mojang's EULA (https://aka.ms/MinecraftEULA) for that scratch folder.
#
#   powershell -File tools\terrain\gen_reference.ps1 -Seed 12345 -OutDir D:\scratch\terrain -AcceptEula
#   powershell -File tools\terrain\gen_reference.ps1 -Seed 1,2,3 -OutDir D:\scratch\terrain -AcceptEula -Radius 5
#
# -> <OutDir>\seed-<n>\world\...        the region files (dimensions\minecraft\{overworld,the_nether,the_end}\region)
#    <OutDir>\seed-<n>\manifest.json    every area that was generated: dimension, chunk, biome the server found, how many chunks
#    <OutDir>\seed-<n>\server.log       the server's whole console output
param(
    [Parameter(Mandatory = $true)][string[]]$Seed,   # (strings: powershell.exe -File passes "-Seed 1,2" as one string; it is split below)
    [Parameter(Mandatory = $true)][string]$OutDir,
    [string]$Paper = '',                       # the Paperclip jar (the one that patches and launches the server); default: %TEMP%\paper-26.3-273.jar
    [string]$PaperBase = '',                   # the folder holding the Paperclip's libraries\ and versions\ (default: %TEMP%\paper26)
    [string]$Java = 'C:\Program Files\Java\jdk-25\bin\java.exe',
    [int]$MemoryMB = 2048,
    [int]$Radius = 5,                          # a place is (2 * Radius + 1) x (2 * Radius + 1) chunks; the server force-loads at most 256 at a time
    [string[]]$Target = @(),                   # <dimension>:<biome>, or <dimension>:origin; default: see $defaultTargets
    [switch]$AcceptEula,
    [int]$ReadySeconds = 240,                  # how long the server may take to start
    [int]$AreaSeconds = 180                    # how long one force-loaded square may take to generate
)
$ErrorActionPreference = 'Stop'
if (-not $AcceptEula) {
    throw "The server will not start without eula=true, which is YOUR agreement to Mojang's EULA (https://aka.ms/MinecraftEULA). Read it, and pass -AcceptEula if you agree."
}
if (-not $Paper) {
    $candidates = @(
        (Join-Path $env:TEMP 'paper-26.3-273.jar'),
        (Join-Path $env:TEMP 'paper-26.3.jar')
    )
    $Paper = $candidates | Where-Object { Test-Path $_ } | Select-Object -First 1
    if (-not $Paper) { throw "no Paper 26.3 jar found; pass -Paper <the server jar>" }
}
if (-not $PaperBase) {
    $PaperBase = Join-Path $env:TEMP 'paper26'
    if (-not (Test-Path (Join-Path $PaperBase 'libraries'))) {
        $beside = Split-Path -Parent $Paper
        if (Test-Path (Join-Path $beside 'libraries')) { $PaperBase = $beside }
    }
}
if (-not (Test-Path (Join-Path $PaperBase 'libraries'))) { throw "no Paper libraries under $PaperBase; pass -PaperBase <the folder Paperclip made>" }
if (-not (Test-Path $Java)) { throw "no Java at $Java; pass -Java <java.exe>" }
if ($Radius -lt 1 -or $Radius -gt 7) { throw "-Radius must be 1..7 (7 is 15 x 15 = 225 chunks, under the server's 256 limit)" }
# powershell.exe -File passes a comma-separated list as ONE string: split it, so both `-Target a,b` and an array work.
$Target = @($Target | ForEach-Object { $_ -split ',' } | Where-Object { $_ -ne '' })
$worldSeeds = @($Seed | ForEach-Object { $_ -split ',' } | Where-Object { $_ -ne '' } | ForEach-Object { [long]$_ })
if ($worldSeeds.Count -eq 0) { throw "no seed" }

# The places of the comparison: spawn area, a mountain, a desert, a swamp, an ocean, a jungle, a cold ocean (icebergs), the deep dark, a dripstone cave, in the Overworld; a place in
# each kind of Nether biome; the main island and the outer islands of the End. "origin" is the square at chunk 0,0 that `Falcon --compare-vanilla` looks at.
$defaultTargets = @(
    'overworld:origin',
    'overworld:minecraft:plains',
    'overworld:minecraft:windswept_hills',
    'overworld:minecraft:desert',
    'overworld:minecraft:swamp',
    'overworld:minecraft:ocean',
    'overworld:minecraft:jungle',
    'overworld:minecraft:cold_ocean',
    'overworld:minecraft:deep_dark',
    'overworld:minecraft:dripstone_caves',
    'nether:origin',
    'nether:minecraft:nether_wastes',
    'nether:minecraft:crimson_forest',
    'nether:minecraft:soul_sand_valley',
    'nether:minecraft:basalt_deltas',
    'the_end:origin',
    'the_end:minecraft:end_highlands',
    'the_end:minecraft:end_midlands',
    'the_end:minecraft:small_end_islands',
    'the_end:minecraft:end_barrens'
)
if ($Target.Count -eq 0) { $Target = $defaultTargets }

function ConvertFrom-Target([string]$spec) {
    $colon = $spec.IndexOf(':')
    if ($colon -lt 0) { throw "target '$spec' is not <dimension>:<biome|origin>" }
    $dim = $spec.Substring(0, $colon)
    $what = $spec.Substring($colon + 1)
    $dir = switch ($dim) {
        'overworld' { 'overworld' }
        'nether' { 'the_nether' }
        'the_end' { 'the_end' }
        default { throw "unknown dimension '$dim'" }
    }
    $mc = switch ($dim) {
        'overworld' { 'minecraft:overworld' }
        'nether' { 'minecraft:the_nether' }
        'the_end' { 'minecraft:the_end' }
    }
    [pscustomobject]@{ name = $spec; dimension = $dim; dimensionDir = $dir; dimensionId = $mc; what = $what }
}

# How many chunks of a square (inclusive chunk coordinates) the region files hold **fully generated**. A written chunk entry is not enough: the game also saves the chunks that
# only hold a structure start (Status "minecraft:structure_starts") and the ones caught at "biomes"/"terrain"/"initialize_light" while generating, and all of those are air as far
# as the terrain is concerned. region_status.mjs reads each chunk's Status and counts only "minecraft:full".
function Get-FullChunks([string]$regionDir, [int]$cx1, [int]$cz1, [int]$cx2, [int]$cz2) {
    $line = (node (Join-Path $PSScriptRoot 'region_status.mjs') $regionDir $cx1 $cz1 $cx2 $cz2) 2>$null
    if ($line -match 'full=(\d+) total=(\d+)') { return [pscustomobject]@{ full = [int]$matches[1]; total = [int]$matches[2] } }
    return [pscustomobject]@{ full = 0; total = 0 }
}

function Remove-ScratchRoot([string]$root) {
    # The Paperclip junctions must go by themselves: a recursive delete that follows one would empty the Paper installation they point at.
    if (-not (Test-Path $root)) { return }
    foreach ($name in 'libraries', 'versions', 'cache') {
        $link = Join-Path $root $name
        if (-not (Test-Path $link)) { continue }
        $item = Get-Item $link -Force -ErrorAction SilentlyContinue
        if ($item -and ($item.Attributes -band [System.IO.FileAttributes]::ReparsePoint)) { [System.IO.Directory]::Delete($link) }
    }
    Remove-Item $root -Recurse -Force -ErrorAction SilentlyContinue
}

function Start-ReferenceServer([string]$dir, [long]$seed, [string]$logPath) {
    New-Item -ItemType Directory -Force $dir | Out-Null
    # Paperclip reads its libraries\ and versions\ (the patched server jar) from its working directory, which has to be the scratch folder (that is where the world, eula.txt and
    # server.properties live). Junctions give it the ones it already made, without copying or downloading anything.
    foreach ($name in 'libraries', 'versions', 'cache') {
        $source = Join-Path $PaperBase $name
        if (-not (Test-Path $source)) { continue }
        $link = Join-Path $dir $name
        if (-not (Test-Path $link)) { New-Item -ItemType Junction -Path $link -Target $source | Out-Null }
    }
    "eula=true" | Set-Content (Join-Path $dir 'eula.txt') -Encoding ascii
    @"
level-seed=$seed
level-name=world
online-mode=false
server-port=25597
server-ip=127.0.0.1
spawn-protection=0
view-distance=3
simulation-distance=3
max-tick-time=-1
enable-status=false
generate-structures=true
gamemode=creative
difficulty=peaceful
spawn-monsters=false
spawn-animals=false
spawn-npcs=false
sync-chunk-writes=false
region-file-compression=deflate
pause-when-empty-seconds=-1
max-players=1
allow-nether=true
max-world-size=29999984
"@ | Set-Content (Join-Path $dir 'server.properties') -Encoding ascii

    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $Java
    $psi.Arguments = "-Xms512M -Xmx${MemoryMB}M -XX:+UseG1GC -jar `"$Paper`" --nogui"
    $psi.WorkingDirectory = $dir
    $psi.RedirectStandardInput = $true
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $psi.UseShellExecute = $false
    $psi.CreateNoWindow = $true
    $process = [System.Diagnostics.Process]::Start($psi)
    try { $process.PriorityClass = 'BelowNormal' } catch {}
    $script:queue = [System.Collections.Concurrent.ConcurrentQueue[string]]::new()
    $script:lines = [System.Collections.Generic.List[string]]::new()
    $null = Register-ObjectEvent -InputObject $process -EventName OutputDataReceived -Action { if ($EventArgs.Data) { $Event.MessageData.Enqueue($EventArgs.Data) } } -MessageData $script:queue
    $null = Register-ObjectEvent -InputObject $process -EventName ErrorDataReceived -Action { if ($EventArgs.Data) { $Event.MessageData.Enqueue($EventArgs.Data) } } -MessageData $script:queue
    $process.BeginOutputReadLine()
    $process.BeginErrorReadLine()
    return $process
}

function Pump([string]$logPath) {
    $line = $null
    while ($script:queue.TryDequeue([ref]$line)) {
        $line = $line -replace ([string][char]27 + '\[[0-9;]*m'), ''   # (the console's colours: Windows PowerShell has no `e escape, so the ESC is a char)
        $script:lines.Add($line)
        Add-Content -Path $logPath -Value $line -Encoding ascii
    }
}

function Wait-Line([string]$pattern, [int]$seconds, [string]$logPath) {
    $deadline = (Get-Date).AddSeconds($seconds)
    $from = $script:lines.Count
    while ((Get-Date) -lt $deadline) {
        Pump $logPath
        for ($i = $from; $i -lt $script:lines.Count; ++$i) {
            if ($script:lines[$i] -match $pattern) { return $script:lines[$i] }
        }
        Start-Sleep -Milliseconds 250
    }
    return $null
}

function Send-Command([System.Diagnostics.Process]$process, [string]$command, [string]$logPath) {
    Add-Content -Path $logPath -Value ("> " + $command) -Encoding ascii
    $process.StandardInput.WriteLine($command)
    $process.StandardInput.Flush()
}

$areas = $Target | ForEach-Object { ConvertFrom-Target $_ }
foreach ($worldSeed in $worldSeeds) {   # (the parameter itself is not reused: it is the string list)
    $root = Join-Path $OutDir ("seed-" + $worldSeed)
    $worldDir = Join-Path $root 'world'
    $logPath = Join-Path $root 'server.log'
    Remove-ScratchRoot $root
    New-Item -ItemType Directory -Force $root | Out-Null
    Set-Content -Path $logPath -Value '' -Encoding ascii

    Write-Host "seed ${worldSeed}: starting the server (no window; this takes a minute)"
    $server = Start-ReferenceServer $root $worldSeed $logPath
    try {
        if (-not (Wait-Line 'Done \(' $ReadySeconds $logPath)) { throw "the server did not start (see $logPath)" }
        Start-Sleep -Seconds 2   # (the very first command right after "Done" races the delayed init tasks and is dropped as an unknown command)

        $manifest = @()
        foreach ($area in $areas) {
            $cx = $null; $cz = $null; $wy = $null; $found = $null
            if ($area.what -eq 'origin') {
                # The square `Falcon --compare-vanilla` looks at (16 x 16 chunks from -8, -8 to 7, 7), and a good sample of the middle of a seed.
                $x1 = -8; $z1 = -8; $x2 = 7; $z2 = 7
                $cx = 0; $cz = 0; $wy = 64; $found = 'origin'
            } else {
                # `locate biome` searches a bounded square round where it is run: if a biome is not near the origin, ask from further out (the same world, the same seed).
                $answer = $null
                foreach ($origin in @(@(0, 0), @(5000, 0), @(-5000, 0), @(0, 5000), @(0, -5000), @(5000, 5000), @(-5000, -5000))) {
                    Send-Command $server ("execute in " + $area.dimensionId + " positioned " + $origin[0] + " 64 " + $origin[1] + " run locate biome " + $area.what) $logPath
                    $answer = Wait-Line 'nearest|Could not find|No biome' 60 $logPath
                    if ($answer -match 'nearest') { break }
                }
                if ($answer -eq $null -or $answer -match 'Could not find|No biome') {
                    Write-Host ("  {0}: not found" -f $area.name)
                    $manifest += [pscustomobject]@{ name = $area.name; dimension = $area.dimension; status = 'not found' }
                    continue
                }
                if ($answer -match '\[\s*(-?\d+),\s*(-?\d+),\s*(-?\d+)\s*\]') {
                    $bx = [int]$matches[1]; $wy = [int]$matches[2]; $bz = [int]$matches[3]
                    $cx = [Math]::Floor($bx / 16.0); $cz = [Math]::Floor($bz / 16.0)
                    $found = $answer.Trim()
                } else {
                    Write-Host ("  {0}: cannot read the answer: {1}" -f $area.name, $answer)
                    $manifest += [pscustomobject]@{ name = $area.name; dimension = $area.dimension; status = 'unreadable answer'; answer = $answer }
                    continue
                }
            }
            if ($area.what -ne 'origin') {
                $radius = $Radius
                if ($area.what -match 'cold_ocean') { $radius = 7 }   # (an iceberg is a large feature: give it a wider square)
                $x1 = $cx - $radius; $z1 = $cz - $radius; $x2 = $cx + $radius; $z2 = $cz + $radius
            }
            $expected = ($x2 - $x1 + 1) * ($z2 - $z1 + 1)

            # /forceload takes BLOCK positions, not chunks: a chunk square becomes the block square [cx1*16 .. cx2*16+15].
            $bx1 = $x1 * 16; $bz1 = $z1 * 16; $bx2 = $x2 * 16 + 15; $bz2 = $z2 * 16 + 15
            Write-Host ("  {0}: chunks {1},{2} .. {3},{4} ({5} chunks)" -f $area.name, $x1, $z1, $x2, $z2, $expected)
            $marked = $null
            for ($attempt = 0; $attempt -lt 4; ++$attempt) {
                Send-Command $server ("execute in " + $area.dimensionId + " run forceload add " + $bx1 + " " + $bz1 + " " + $bx2 + " " + $bz2) $logPath
                $marked = Wait-Line 'Marked.*force loaded|Cannot|Unknown or incomplete' 30 $logPath
                if ($marked -match 'Marked') { break }
                Start-Sleep -Seconds 2
            }
            if ($marked -notmatch 'Marked') { Write-Host ("    the server did not force-load the square: {0}" -f $marked) }

            # Force-loaded chunks are kept in memory and only written by a save: flush in rounds until the region files hold the whole square, every chunk fully generated.
            $regionDir = Join-Path $worldDir ("dimensions\minecraft\" + $area.dimensionDir + "\region")
            $deadline = (Get-Date).AddSeconds($AreaSeconds)
            $written = 0
            $total = 0
            while ((Get-Date) -lt $deadline) {
                Send-Command $server 'save-all flush' $logPath
                $null = Wait-Line 'Saved the game|Saved the world' 90 $logPath
                $counts = Get-FullChunks $regionDir $x1 $z1 $x2 $z2
                $written = $counts.full
                $total = $counts.total
                if ($written -ge $expected) { break }
                Start-Sleep -Seconds 3   # (the generation of a whole square takes a few seconds after the first flush)
            }
            Send-Command $server ("execute in " + $area.dimensionId + " run forceload remove " + $bx1 + " " + $bz1 + " " + $bx2 + " " + $bz2) $logPath
            $status = if ($written -ge $expected) { 'ok' } else { 'incomplete' }
            Write-Host ("    {0}: {1}/{2} chunks fully generated ({3} chunks present)" -f $status, $written, $expected, $total)
            $manifest += [pscustomobject]@{
                name = $area.name; dimension = $area.dimension; dimensionDir = $area.dimensionDir; status = $status
                biome = $area.what; chunkX = $cx; chunkZ = $cz; blockY = $wy
                x1 = $x1; z1 = $z1; x2 = $x2; z2 = $z2; expected = $expected; written = $written; present = $total
                locate = $found
            }
        }
        Send-Command $server 'save-all flush' $logPath
        $null = Wait-Line 'Saved the game|Saved the world' 180 $logPath
        Send-Command $server 'stop' $logPath
        if (-not $server.WaitForExit(120000)) { try { $server.Kill() } catch {} }
    } finally {
        Pump $logPath
        if (-not $server.HasExited) { try { $server.Kill() } catch {} }
    }
    Pump $logPath
    # A dedicated server does not write data/minecraft/world_gen_settings.dat (the seed stays in server.properties). The one field the older comparison reads is put there, so
    # `Falcon --compare-vanilla <this world>` works on the same reference chunks.
    $settings = Join-Path $worldDir 'data\minecraft\world_gen_settings.dat'
    if (-not (Test-Path $settings)) { node (Join-Path $PSScriptRoot 'seed_settings.mjs') $settings $worldSeed | Out-Null }
    $manifestJson = [pscustomobject]@{ seed = $worldSeed; world = $worldDir; areas = $manifest } | ConvertTo-Json -Depth 6
    [System.IO.File]::WriteAllText((Join-Path $root 'manifest.json'), $manifestJson, (New-Object System.Text.UTF8Encoding $false))  # (no BOM: node's JSON.parse reads it)
    Write-Host "seed ${worldSeed}: $(Join-Path $root 'manifest.json')"
}
