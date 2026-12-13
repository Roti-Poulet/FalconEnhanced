# Runs Falcon against the anticheat lab, row by row, and prints a pass/fail table. Each row is one action of the player (walk,
# throw a pearl, ride a boat ...) recorded in tools/anticheat/TESTS.md: the client is started hidden and scripted (--key, --press,
# --type), the server is steered over RCON while it runs (aim the player, summon what is attacked, teleport), and afterwards the
# client's own log and the server's log are read: an alert line from Grim, a "moved wrongly!" or a kick fails the row. The whole
# run is unattended and writes one folder: summary.md, results.csv, and each row's text.
#
#   tools\anticheat\run-matrix.ps1                          # every core row, from a clean server, then stops the server
#   tools\anticheat\run-matrix.ps1 -Only walk,sprint         # some rows
#   tools\anticheat\run-matrix.ps1 -List                     # the rows and what each does, nothing started
#   tools\anticheat\run-matrix.ps1 -ReuseServer              # use the server that is already up (no reset, no stop)
#   tools\anticheat\run-matrix.ps1 -IncludeOptional          # the rows that need tuning: mace, elytra, boat, minecart ...
#   tools\anticheat\run-matrix.ps1 -Exe dist\Falcon.exe -Assets D:\assets -Data D:\exports
#
# The client is the build in build\Falcon.exe (another agent owns dist/ while it builds); its assets and data tables come from the
# client's own defaults unless -Assets / -Data are given, and its scratch game folder is under %TEMP% unless -GameDir is given.
param(
    [string] $Exe = 'build\Falcon.exe',
    [string[]] $Only = @(),
    [switch] $IncludeOptional,
    [switch] $List,
    [string] $Assets = '',
    [string] $Data = '',
    [string] $GameDir = "$env:TEMP\falcon-anticheat\game",
    [string] $OutDir = '',
    [int] $Port = 25565,
    [int] $RconPort = 25575,
    [string] $Password = 'falconlab',
    [string] $Username = 'Tester',
    [double] $TimeoutScale = 1.0,
    [switch] $ReuseServer,
    [switch] $NoReset,
    [switch] $VerboseChecks,
    [switch] $KeepPngs
)
$ErrorActionPreference = 'Stop'

$Root = Split-Path -Parent $MyInvocation.MyCommand.Path
$ServerDir = Join-Path $Root 'server'
$LogFile = Join-Path $ServerDir 'logs\latest.log'
. (Join-Path $Root 'rcon.ps1')

# --- the rows ------------------------------------------------------------------------------------------------------------
# Seconds is how long the client runs before it captures and exits (the join takes about five to ten seconds of it). Timeline
# entries are server commands sent while it runs: At is seconds into the client's run, Retry means "send it again a second later
# while the server says it cannot find the player". Expect is a list of regular expressions that must appear in the row's text;
# Forbid is what must not (on top of the checks every row gets: no Grim alert, no kick, no "moved wrongly").
# ProbeAt is the second the server is asked the row's After commands while the client is still running (default Seconds-3): a fall,
# a jump or a knockback is only there for a moment, so a row that is about one asks before the moment is over. Every row starts from
# a world with no mobs in it (they spawn at night, and a zombie one row summoned would hit the next row's player): the harness clears
# the world and sets the time to day first.
$allRows = @(
    @{ Name = 'join'; Title = 'join and stand still'; Seconds = 14; Optional = $false
       Args = @()
       Timeline = @(@{ At = 4; Retry = $true; Rcon = 'tp ' + $Username + ' 0.5 1 0.5 0 0' })
       After = @('data get entity ' + $Username + ' Pos')
       Expect = @('join: in the world')
       Note = 'the login, the configuration phase and Grim starting to watch: no alert at all is the pass.' },

    @{ Name = 'walk'; Title = 'walk forward, then stop'; Seconds = 20; Optional = $false
       Args = @('--key', '87@9+', '--key', '87@15-')
       # (the world spawn is jittered and the teleport can lose a race with the login, so the row reads where the player is before it
       # walks and measures the distance itself, rather than trusting the block it started from)
       Timeline = @(@{ At = 4; Retry = $true; Rcon = 'tp ' + $Username + ' 0.5 1 0.5 0 0' },
                    @{ At = 6; Retry = $false; Rcon = 'data get entity ' + $Username + ' Pos' })
       After = @('data get entity ' + $Username + ' Pos')
       Expect = @()
       Check = {
           param($ctx)
           $start = Get-Position $ctx.TimelineText
           $end = Get-Position $ctx.AfterText
           if ($null -eq $start -or $null -eq $end) { return @{ Ok = $false; Why = 'no position in the answer' } }
           if ([math]::Abs($end[1] - 1.0) -gt 0.1) { return @{ Ok = $false; Why = "y $($end[1]): off the ground" } }
           # Six seconds of walking is 6 x 4.317 = 25.9 blocks.
           $dx = $end[0] - $start[0]
           $dz = $end[2] - $start[2]
           $distance = [math]::Sqrt($dx * $dx + $dz * $dz)
           if ($distance -gt 15.0) { return @{ Ok = $true; Why = "walked $([math]::Round($distance, 1)) blocks in six seconds (25.9 is the game's own, less when a stalled frame loses ticks)" } }
           return @{ Ok = $false; Why = "walked $([math]::Round($distance, 1)) blocks in six seconds: it did not walk" }
       }
       Note = 'ServerboundMovePlayerPacket.Pos every tick while moving (threshold 4.0E-8, the 20-tick reminder); Grim Simulation.' },

    @{ Name = 'sprint'; Title = 'sprint forward'; Seconds = 22; Optional = $false
       Args = @('--key', '341@9+', '--key', '87@9.2+', '--key', '87@17-', '--key', '341@17.2-')
       Timeline = @(@{ At = 4; Retry = $true; Rcon = 'tp ' + $Username + ' 0.5 1 0.5 0 0' },
                    # the player is at its full sprinting speed three seconds in: the distance is measured from there, because the first
                    # half second of any run is the acceleration (nine ticks of it), which is a tenth of the whole in eight seconds
                    @{ At = 12; Retry = $false; Rcon = 'data get entity ' + $Username + ' Pos' })
       After = @('data get entity ' + $Username + ' Pos')
       Expect = @()
       Check = {
           param($ctx)
           $start = Get-Position $ctx.TimelineText
           $end = Get-Position $ctx.AfterText
           if ($null -eq $start -or $null -eq $end) { return @{ Ok = $false; Why = 'no position in the answer' } }
           # Five seconds of sprinting is 5 x 5.612 = 28.1 blocks, of walking 21.6 (the key is let go two seconds before the probe, and
           # the player coasts a fifth of a block further): the distance is what tells the two apart.
           $dx = $end[0] - $start[0]
           $dz = $end[2] - $start[2]
           $distance = [math]::Sqrt($dx * $dx + $dz * $dz)
           if ($distance -gt 26.0 -and $distance -lt 30.5) { return @{ Ok = $true; Why = "sprinted $([math]::Round($distance, 1)) blocks in five seconds" } }
           return @{ Ok = $false; Why = "reached $([math]::Round($distance, 1)) blocks in five seconds: walking speed, not sprinting (28.1)" }
       }
       Note = 'START_SPRINTING/STOP_SPRINTING and the player_input byte; Grim Sprint + Simulation (sprinting speed 0.13).' },

    @{ Name = 'sneak'; Title = 'sneak forward'; Seconds = 20; Optional = $false
       Args = @('--key', '340@9+', '--key', '87@9.2+', '--key', '87@15-', '--key', '340@15.2-')
       Timeline = @(@{ At = 4; Retry = $true; Rcon = 'tp ' + $Username + ' 0.5 1 0.5 0 0' },
                    @{ At = 6; Retry = $false; Rcon = 'data get entity ' + $Username + ' Pos' })
       After = @('data get entity ' + $Username + ' Pos')
       Expect = @()
       Check = {
           param($ctx)
           $start = Get-Position $ctx.TimelineText
           $end = Get-Position $ctx.AfterText
           if ($null -eq $start -or $null -eq $end) { return @{ Ok = $false; Why = 'no position in the answer' } }
           # Sneaking is a fifth of the walking distance, and walking would be 25.9: the band is wide because the speed is low, the frames
           # here are 110 ms and the measured runs came out between 3.7 and 5.5 blocks (vanilla's 7.5 is not what this client does: a
           # slower client is not a cheat, and Grim's NoSlow only flags a client that is faster than the 0.3 multiplier allows). The row
           # proves the shift bit slows the walk; the exact sneak speed is listed as an open difference in TESTS.md.
           $dx = $end[0] - $start[0]
           $dz = $end[2] - $start[2]
           $distance = [math]::Sqrt($dx * $dx + $dz * $dz)
           if ($distance -gt 2.5 -and $distance -lt 11.0) { return @{ Ok = $true; Why = "sneaked $([math]::Round($distance, 1)) blocks in six seconds" } }
           return @{ Ok = $false; Why = "reached $([math]::Round($distance, 1)) blocks: not the sneaking speed (7.5 in vanilla)" }
       }
       Note = 'the shift bit of player_input; Grim NoSlow (sneaking speed 0.3x) and the pose.' },

    @{ Name = 'stop'; Title = 'walk, stop, stand for three seconds'; Seconds = 22; Optional = $false
       Args = @('--key', '87@9+', '--key', '87@13-')
       Timeline = @(@{ At = 4; Retry = $true; Rcon = 'tp ' + $Username + ' 0.5 1 0.5 0 0' },
                    @{ At = 6; Retry = $false; Rcon = 'data get entity ' + $Username + ' Pos' })
       # read after the key is let go and the player has stood still for five seconds: a client that kept walking would be far past this
       ProbeAt = 18
       After = @('data get entity ' + $Username + ' Pos')
       Expect = @()
       Check = {
           param($ctx)
           $start = Get-Position $ctx.TimelineText
           $end = Get-Position $ctx.AfterText
           if ($null -eq $start -or $null -eq $end) { return @{ Ok = $false; Why = 'no position in the answer' } }
           # Four seconds of walking is 17.3 blocks: it walked, and then stayed there (a client that kept going is past 25).
           $dx = $end[0] - $start[0]
           $dz = $end[2] - $start[2]
           $distance = [math]::Sqrt($dx * $dx + $dz * $dz)
           if ($distance -gt 14.0 -and $distance -lt 21.0) { return @{ Ok = $true; Why = "walked $([math]::Round($distance, 1)) blocks and stopped there" } }
           return @{ Ok = $false; Why = "ended $([math]::Round($distance, 1)) blocks on: not the 17.3 of four seconds of walking" }
       }
       Note = 'after stopping, only the 20-tick position reminder goes; Grim Timer must see an idle client, not a fast one.' },

    @{ Name = 'jump'; Title = 'jump while walking'; Seconds = 16; Optional = $false
       Args = @('--key', '87@9+', '--key', '32@12.5', '--key', '87@15-')
       Timeline = @(@{ At = 4; Retry = $true; Rcon = 'tp ' + $Username + ' 0.5 1 0.5 0 0' })
       # The jump is 0.7 s long (the peak is about 0.35 s in): the server is asked while the player is off the ground.
       ProbeAt = 12.85
       After = @('data get entity ' + $Username + ' Pos')
       Expect = @()
       Check = {
           param($ctx)
           if ($ctx.AfterText -match 'entity data: \[(-?[0-9.]+)d, (-?[0-9.]+)d, (-?[0-9.]+)d') {
               $y = [double]$matches[2]
               if ($y -gt 1.05) { return @{ Ok = $true; Why = "off the ground at y $y" } }
               return @{ Ok = $false; Why = "still at y ${y}: the jump key did nothing" }
           }
           return @{ Ok = $false; Why = 'no position in the answer' }
       }
       Note = 'onGround flips in the movement flags each landing; Grim Simulation/GroundSpoof read the same flags.' },

    @{ Name = 'step'; Title = 'walk over a half-block step'; Seconds = 22; Optional = $false
       Args = @('--key', '87@9+', '--key', '87@15-')
       # A slab, not a whole block: a player steps up 0.6 of a block and a whole one has to be jumped (vanilla's step height, which is what
       # this row is about). The slabs are put two blocks south of the spawn, where the player walks into them.
       Timeline = @(@{ At = 4; Retry = $true; Rcon = 'tp ' + $Username + ' 0.5 1 0.5 0 0' },
                    @{ At = 6; Retry = $false; Rcon = 'data get entity ' + $Username + ' Pos' },
                    @{ At = 8; Retry = $true; Rcon = 'setblock 0 1 2 stone_slab[type=bottom]' }, @{ At = 8.2; Retry = $true; Rcon = 'setblock 0 1 3 stone_slab[type=bottom]' })
       After = @('data get entity ' + $Username + ' Pos')
       Expect = @()
       Check = {
           param($ctx)
           $start = Get-Position $ctx.TimelineText
           $end = Get-Position $ctx.AfterText
           if ($null -eq $start -or $null -eq $end) { return @{ Ok = $false; Why = 'no position in the answer' } }
           # Over the slabs and down the far side: twenty blocks on (a client stopped by them is not) and back at the ground's height.
           $dx = $end[0] - $start[0]
           $dz = $end[2] - $start[2]
           $distance = [math]::Sqrt($dx * $dx + $dz * $dz)
           if ($distance -gt 8.0 -and [math]::Abs($end[1] - 1.0) -lt 0.1) { return @{ Ok = $true; Why = "over the slabs, $([math]::Round($distance, 1)) blocks on at y $($end[1])" } }
           return @{ Ok = $false; Why = "ended $([math]::Round($distance, 1)) blocks on at y $($end[1]): it did not walk over the step" }
       }
       Note = 'the 0.6 step-up: the server sees a y jump that Grim Simulation accepts.' },

    @{ Name = 'fall'; Title = 'fall eight blocks and land'; Seconds = 22; Optional = $false
       Args = @()
       Timeline = @(@{ At = 9; Retry = $true; Rcon = 'tp ' + $Username + ' 0 9 0 0 0' })
       # The landing is at 10.3 s and natural regeneration starts at once (4 HP back by 20 s, which is why the first run read 19.5):
       # the health is read half a second after the landing, where the fall's own damage is still the whole of it.
       ProbeAt = 10.8
       After = @(('data get entity ' + $Username + ' Health'), ('data get entity ' + $Username + ' Pos'))
       Expect = @()
       Check = {
           param($ctx)
           # Eight blocks is ceil(8 - 3) = 5 damage, so 15 of 20: a live player that was hurt by the fall it was made to take.
           if ($ctx.AfterText -match 'entity data: ([0-9.]+)f') {
               $health = [double]$matches[1]
               if ($health -gt 13.9 -and $health -lt 16.1) { return @{ Ok = $true; Why = "health $health after eight blocks" } }
               if ($health -le 0.0) { return @{ Ok = $false; Why = 'the fall killed the player (health 0)' } }
               return @{ Ok = $false; Why = "health ${health}: not the 15 an eight-block fall leaves" }
           }
           return @{ Ok = $false; Why = 'no health in the answer' }
       }
       Note = 'falling (no packet carries fall distance); Grim Simulation/NoFall compare the y delta with the ground.' },

    @{ Name = 'teleport'; Title = 'the server teleports the player while walking'; Seconds = 24; Optional = $false
       Args = @('--key', '87@9+', '--key', '87@14-')
       Timeline = @(@{ At = 12; Retry = $true; Rcon = 'tp ' + $Username + ' 60 1 60 90 0' })
       After = @('data get entity ' + $Username + ' Pos')
       Expect = @()
       Check = {
           param($ctx)
           # The teleport is the only thing that could have put the player anywhere near 60,60 (it came from 0.5, 0.5). The two seconds
           # of walking after it go wherever the client's yaw is - the packet's 90 was not exactly the line the body walked in one run
           # (z 64.9) - so what is checked is the place within a dozen blocks, not the exact line.
           if ($ctx.AfterText -match 'entity data: \[(-?[0-9.]+)d, -?[0-9.]+d, (-?[0-9.]+)d') {
               $x = [double]$matches[1]
               $z = [double]$matches[2]
               if ([math]::Abs($x - 60.0) -lt 12.0 -and [math]::Abs($z - 60.0) -lt 12.0) { return @{ Ok = $true; Why = "ended at $x, $z after the teleport to 60 60" } }
               return @{ Ok = $false; Why = "ended at ${x}, ${z}: the teleport did not land" }
           }
           return @{ Ok = $false; Why = 'no position in the answer' }
       }
       Note = 'player_position + accept_teleportation (id, x, y, z, yaw, pitch), then the movement that follows; Grim reads both.' },

    @{ Name = 'pearl'; Title = 'throw an ender pearl'; Seconds = 26; Optional = $false
       Args = @('--press', '320,180,1@13', '--release', '320,180,1@13.4')
       # (the throw is measured from a fixed place: the world spawn is jittered, and a spawn a few blocks out would pass the check by itself)
       Timeline = @(@{ At = 4; Retry = $true; Rcon = 'tp ' + $Username + ' 0.5 1 0.5 0 0' },
                    @{ At = 6; Retry = $true; Rcon = 'clear ' + $Username }, @{ At = 6.3; Retry = $true; Rcon = 'item replace entity ' + $Username + ' hotbar.0 with ender_pearl 4' },
                    @{ At = 9; Retry = $true; Rcon = 'rotate ' + $Username + ' 0 0' })
       After = @('data get entity ' + $Username + ' Pos')
       Check = {
           param($ctx)
           if ($ctx.AfterText -match 'entity data: \[(-?[0-9.]+)d, -?[0-9.]+d, (-?[0-9.]+)d') {
               $x = [double]$matches[1]
               $z = [double]$matches[2]
               if (([math]::Abs($x) -gt 3.0) -or ([math]::Abs($z) -gt 3.0)) { return @{ Ok = $true; Why = "teleported to $x, $z" } }
               return @{ Ok = $false; Why = "did not move ($x, $z): the pearl never landed" }
           }
           return @{ Ok = $false; Why = 'no position in the answer' }
       }
       Note = 'use_item (with yaw/pitch), the pearl entity, then a server teleport to where it lands; Grim Simulation sees a position jump.' },

    @{ Name = 'wind_charge'; Title = 'wind charge, aimed down (a wind jump)'; Seconds = 20; Optional = $false
       Args = @('--press', '320,180,1@11', '--release', '320,180,1@11.4')
       Timeline = @(@{ At = 4; Retry = $true; Rcon = 'tp ' + $Username + ' 0.5 1 0.5 0 0' },
                    @{ At = 6; Retry = $true; Rcon = 'clear ' + $Username }, @{ At = 6.3; Retry = $true; Rcon = 'item replace entity ' + $Username + ' hotbar.0 with wind_charge 4' },
                    @{ At = 9; Retry = $true; Rcon = 'rotate ' + $Username + ' 0 90' })
       # The burst lands at the player's feet a tenth of a second after the throw and the jump is over in 0.7 s: read then, not 20 s later.
       ProbeAt = 11.6
       After = @('data get entity ' + $Username + ' Pos')
       Expect = @()
       Check = {
           param($ctx)
           if ($ctx.AfterText -match 'entity data: \[-?[0-9.]+d, (-?[0-9.]+)d') {
               $y = [double]$matches[1]
               if ($y -gt 1.5) { return @{ Ok = $true; Why = "thrown up to y $y" } }
               # The lab's Paper sends this explosion's knockback in ClientboundExplodePacket with the optional EMPTY (read from the bytes, three
               # kinds: wind charge, TNT, creeper), so no client can be moved by it here. The client's own path for a server velocity is the
               # damage row (a zombie's hit moves the body by 0.6 of a block), and the packet's parse is unit-tested in falcon_net_tests.
               return @{ Ok = $false; Why = "still at y ${y}: the burst gave no knockback (the lab's server sends none in the packet)" }
           }
           return @{ Ok = $false; Why = 'no position in the answer' }
       }
       Note = 'set_entity_motion from the burst, then the tick-by-tick fall that follows it; Grim Simulation checks the velocity spike.' },

    @{ Name = 'chat'; Title = 'type a chat line'; Seconds = 20; Optional = $false
       Args = @('--key', '84@11', '--type', 'hello falcon@12', '--key', '257@13')
       Timeline = @()
       After = @()
       Expect = @('hello falcon')
       Note = 'chat (signed when the session has a key) and the chat ack; the server''s own line in its log is what is checked.' },

    @{ Name = 'place_break'; Title = 'place a block and break it'; Seconds = 24; Optional = $false
       Args = @('--press', '320,180,1@12', '--release', '320,180,1@12.3', '--press', '320,180,0@16', '--release', '320,180,0@18')
       Timeline = @(@{ At = 4; Retry = $true; Rcon = 'tp ' + $Username + ' 0.5 1 0.5 0 0' },
                    @{ At = 6; Retry = $true; Rcon = 'clear ' + $Username }, @{ At = 6.3; Retry = $true; Rcon = 'item replace entity ' + $Username + ' hotbar.0 with dirt 8' },
                    @{ At = 9; Retry = $true; Rcon = 'rotate ' + $Username + ' 0 45' },
                    # after the break: the block the game put down and took away again, read from the server's own world (`data get block`
                    # only answers for a block entity, so the block itself is asked with a test: execute if block ... minecraft:air)
                    @{ At = 19.5; Retry = $false; Rcon = 'execute if block 0 1 2 minecraft:air' })
       # between the place and the break: the stone is there only for those four seconds
       ProbeAt = 14
       After = @('execute if block 0 1 2 minecraft:dirt')
       Expect = @()
       Check = {
           param($ctx)
           # What the click did is in the server's world, not in a chat line: the block under the player went from air to stone, and the
           # world's own answer after the break (in the row's timeline) says it is air again.
           if ($ctx.AfterText -notmatch 'Test passed') { return @{ Ok = $false; Why = 'the right click placed no block (the block is not the dirt the row gave)' } }
           if ($ctx.TimelineText -match '> execute if block 0 1 2 minecraft:air\n((?:.|\n)*)$') {
               if ($matches[1] -match 'Test passed') { return @{ Ok = $true; Why = 'placed a dirt block and broke it again' } }
               return @{ Ok = $false; Why = 'the block was placed but the left click did not break it' }
           }
           return @{ Ok = $false; Why = 'the block was never read after the break' }
       }
       Note = 'use_item_on + player_action START/STOP_DESTROY with the sequence number; the block_changed_ack that follows.' },

    @{ Name = 'inventory'; Title = 'open and close the inventory'; Seconds = 20; Optional = $false
       Args = @('--key', '69@12', '--key', '69@15')
       Timeline = @()
       After = @()
       Expect = @()
       Note = 'no packet at all is sent; what is checked is that the server does not say "interacted with invalid menu".' },

    # --- the rows that need their own timing: an aim, a boarding, a mob to hit, a fall on a mob -----------------------------------
    @{ Name = 'mace'; Title = 'fall onto a zombie with a mace'; Seconds = 14; Optional = $true
       # The click lands 0.5 s into a fall from five blocks: 1.2 blocks of fall (a smash needs more than 1.5, so the minus-1 block of the zombie's
       # own height is what makes it one), and the zombie's middle is 2.2 blocks below the crosshair, inside the three of the reach.
       Args = @('--press', '320,180,0@6.5', '--release', '320,180,0@6.8')
       Timeline = @(@{ At = 3; Retry = $true; Rcon = 'clear ' + $Username }, @{ At = 3.3; Retry = $true; Rcon = 'item replace entity ' + $Username + ' hotbar.0 with mace 1' },
                    @{ At = 3.6; Retry = $true; Rcon = 'summon zombie 0 1 2 {NoAI:1b,Silent:1b,Invulnerable:0b}' },
                    @{ At = 4.5; Retry = $true; Rcon = 'rotate ' + $Username + ' 0 90' },
                    @{ At = 5.8; Retry = $true; Rcon = 'tp ' + $Username + ' 0 5 2 0 90' })
       ProbeAt = 7.2
       After = @(('data get entity @e[type=zombie,limit=1] Health'), ('data get entity ' + $Username + ' Pos'))
       Expect = @()
       Check = {
           param($ctx)
           # A mace hit takes the zombie's 20 health away in one blow (a smash is far more than that): the entity is gone or under half health.
           if ($ctx.AfterText -match 'No entity was found') { return @{ Ok = $true; Why = 'the smash killed the zombie' } }
           if ($ctx.AfterText -match 'entity data: ([0-9.]+)f') {
               $health = [double]$matches[1]
               if ($health -lt 10.0) { return @{ Ok = $true; Why = "the zombie is at $health after the smash" } }
               return @{ Ok = $false; Why = "the zombie is still at ${health}: the click did not land on it" }
           }
           return @{ Ok = $false; Why = 'no zombie and no health in the answer' }
       }
       Note = 'attack while falling: the smash is server-side, the client only swings; Grim KillAura/Reach and the fall are read.' },

    @{ Name = 'elytra'; Title = 'elytra glide from 60 blocks up'; Seconds = 20; Optional = $true
       # Two jump taps open the wings, and they have to land while the player is still in the air: a fall from 60 blocks is over in
       # about 1.3 s, so they come 0.3 s and 0.6 s after the teleport up (the phase 2 row tapped at 6.4 s from y 40 and landed on
       # the ground first).
       Args = @('--key', '32@6.3', '--key', '32@6.6')
       Timeline = @(@{ At = 5; Retry = $true; Rcon = 'item replace entity ' + $Username + ' armor.chest with elytra 1' },
                    @{ At = 6; Retry = $true; Rcon = 'tp ' + $Username + ' 0 60 0 0 20' })
       # Read 2.5 s after the teleport: a free fall from 60 is on the ground (and dead) by then, a glide is still some 30 blocks up.
       ProbeAt = 8.5
       After = @(('data get entity ' + $Username + ' Pos'), ('data get entity ' + $Username + ' Health'))
       Expect = @()
       Check = {
           param($ctx)
           $health = $null
           if ($ctx.AfterText -match 'entity data: ([0-9.]+)f') { $health = [double]$matches[1] }
           if ($null -eq $health -or $health -le 0.0) { return @{ Ok = $false; Why = 'the player is dead: it fell instead of gliding' } }
           if ($ctx.AfterText -match 'entity data: \[-?[0-9.]+d, (-?[0-9.]+)d') {
               $y = [double]$matches[1]
               # The server's own body is gliding (LivingEntity.travelFallFlying): a fall from 60 without the wings is on the ground
               # within 1.3 s, so a body still high in the air two and a half seconds later has the wings the server accepted.
               if ($y -gt 15.0) { return @{ Ok = $true; Why = "still gliding at y $y two and a half seconds after the teleport up" } }
               return @{ Ok = $false; Why = "y ${y}: the body fell to the ground instead of gliding" }
           }
           return @{ Ok = $false; Why = 'no position in the answer' }
       }
       Note = 'START_FALL_FLYING, then the gliding movement; Grim PredictionEngine has its own elytra check.' },

    @{ Name = 'riptide'; Title = 'riptide a trident in the rain (in a pool of water)'; Seconds = 20; Optional = $true
       Args = @('--press', '320,180,1@8', '--release', '320,180,1@9')
       # The rain is set and is real for the server (a blaze at the spawn loses health to it), but this Paper build does not count it
       # for the *player*: a riptide trident's use starts and its release is refused there, while the same two packets launch the player
       # from water. The pool is what makes the row deterministic: the trident's own rule is "in water or in rain", and the server's
       # launch is the behaviour the row wants to see.
       Timeline = @(@{ At = 3; Retry = $true; Rcon = 'clear ' + $Username }, @{ At = 3.3; Retry = $true; Rcon = 'item replace entity ' + $Username + ' hotbar.0 with trident[enchantments={riptide:3}] 1' },
                    @{ At = 4; Retry = $true; Rcon = 'weather rain 9999' }, @{ At = 6; Retry = $true; Rcon = 'tp ' + $Username + ' 0.5 1 0.5 0 0' },
                    @{ At = 6.4; Retry = $true; Rcon = 'setblock 0 1 0 water' }, @{ At = 6.7; Retry = $true; Rcon = 'setblock 0 2 0 water' },
                    @{ At = 7; Retry = $true; Rcon = 'rotate ' + $Username + ' 0 20' })
       ProbeAt = 17
       After = @('data get entity ' + $Username + ' Pos')
       Expect = @()
       Check = {
           param($ctx)
           # The throw is the server's: the player is carried where it looked. No keys are pressed in this row, so any distance at all is
           # the launch (the riptide throws about four blocks at this look).
           if ($ctx.AfterText -match 'entity data: \[(-?[0-9.]+)d, -?[0-9.]+d, (-?[0-9.]+)d') {
               $x = [double]$matches[1]
               $z = [double]$matches[2]
               if ([math]::Sqrt(($x - 0.5) * ($x - 0.5) + ($z - 0.5) * ($z - 0.5)) -gt 1.5) { return @{ Ok = $true; Why = "launched to $x, $z" } }
               return @{ Ok = $false; Why = "at ${x}, ${z}: the riptide never launched the player" }
           }
           return @{ Ok = $false; Why = 'no position in the answer' }
       }
       Note = 'use_item, then the velocity the server gives the riptide; the same set_entity_motion path as a wind charge.' },

    @{ Name = 'boat'; Title = 'board a boat and paddle'; Seconds = 26; Optional = $true
       Args = @('--press', '320,180,1@10', '--release', '320,180,1@10.3', '--key', '87@12+', '--key', '87@18-')
       Timeline = @(@{ At = 4; Retry = $true; Rcon = 'tp ' + $Username + ' 0.5 1 0.5 0 0' }, @{ At = 4.3; Retry = $true; Rcon = 'summon oak_boat 0.5 1 2.5' },
                    @{ At = 7; Retry = $true; Rcon = 'rotate ' + $Username + ' 0 40' })
       ProbeAt = 23
       After = @(('data get entity ' + $Username + ' Pos'), ('data get entity @e[type=oak_boat,limit=1] Pos'))
       Expect = @()
       Check = {
           param($ctx)
           # The boat is the server's and the rider's place is the boat's: both are where the boat was paddled to, not where it was put down.
           if ($ctx.AfterText -notmatch '@e\[type=oak_boat,limit=1\] Pos\nOak Boat has the following entity data: \[(-?[0-9.]+)d, -?[0-9.]+d, (-?[0-9.]+)d') {
               return @{ Ok = $false; Why = 'the boat is gone: it was never boarded, or the ride took it out of the world' }
           }
           $bx = [double]$matches[1]
           $bz = [double]$matches[2]
           $moved = [math]::Sqrt(($bx - 0.5) * ($bx - 0.5) + ($bz - 2.5) * ($bz - 2.5))
           if ($moved -lt 2.0) { return @{ Ok = $false; Why = "the boat is still at ${bx}, ${bz}: it was never paddled" } }
           if ($ctx.AfterText -match 'Tester has the following entity data: \[(-?[0-9.]+)d, -?[0-9.]+d, (-?[0-9.]+)d') {
               $px = [double]$matches[1]
               $pz = [double]$matches[2]
               if ([math]::Abs($px - $bx) -lt 2.0 -and [math]::Abs($pz - $bz) -lt 2.0) { return @{ Ok = $true; Why = "the boat and its rider went to $bx, $bz" } }
               return @{ Ok = $false; Why = "the boat went to $bx, $bz but the player is at $px, $pz" }
           }
           return @{ Ok = $false; Why = 'no player position in the answer' }
       }
       Note = 'paddle_boat, move_vehicle and the rider''s Rot-only movement; Grim VehicleA-D are the checks to watch.' },

    @{ Name = 'minecart'; Title = 'ride a minecart on a rail'; Seconds = 22; Optional = $true
       Args = @('--press', '320,180,1@9', '--release', '320,180,1@9.3', '--press', '320,180,0@13', '--release', '320,180,0@13.2')
       # (the rails are laid clear of where the player stands: a rail under the player's own feet pushes it about, which is not a ride)
       Timeline = @(@{ At = 3; Retry = $true; Rcon = 'fill -1 1 2 1 1 8 rail' }, @{ At = 3.4; Retry = $true; Rcon = 'summon minecart 0 1 3' },
                    @{ At = 5; Retry = $true; Rcon = 'tp ' + $Username + ' 0.5 1 0.5 0 30' })
       ProbeAt = 11.5
       After = @(('data get entity ' + $Username + ' Pos'), ('data get entity @e[type=minecart,limit=1] Pos'))
       Expect = @()
       Check = {
           param($ctx)
           # A passenger's place is the vehicle's: the two positions have to be the same place (and the cart has to still be under the player).
           if ($ctx.AfterText -notmatch '@e\[type=minecart,limit=1\] Pos\nMinecart has the following entity data: \[(-?[0-9.]+)d, -?[0-9.]+d, (-?[0-9.]+)d') {
               return @{ Ok = $false; Why = 'the cart is gone' }
           }
           $cx = [double]$matches[1]
           $cz = [double]$matches[2]
           if ($ctx.AfterText -match 'Tester has the following entity data: \[(-?[0-9.]+)d, -?[0-9.]+d, (-?[0-9.]+)d') {
               $px = [double]$matches[1]
               $pz = [double]$matches[2]
               if ([math]::Abs($px - $cx) -lt 1.5 -and [math]::Abs($pz - $cz) -lt 1.5) { return @{ Ok = $true; Why = "riding: the player and the cart are both at $cx, $cz" } }
               return @{ Ok = $false; Why = "the player is at ${px}, ${pz} and the cart at ${cx}, ${cz}: not riding" }
           }
           return @{ Ok = $false; Why = 'no player position in the answer' }
       }
       Note = 'the rider is a passenger: Rot only, and no position from the client at all.' },

    @{ Name = 'damage'; Title = 'a zombie hits the player (knockback)'; Seconds = 16; Optional = $true
       Args = @()
       Timeline = @(@{ At = 4; Retry = $true; Rcon = 'tp ' + $Username + ' 0.5 1 0.5 0 0' },
                    @{ At = 5; Retry = $true; Rcon = 'effect give ' + $Username + ' instant_health 1 100 true' },
                    @{ At = 6; Retry = $true; Rcon = 'summon zombie 1 1 1 {PersistenceRequired:1b}' })
       # 20 s of a normal-difficulty zombie kills an unarmoured player: the health is read while the fight is on, not after it.
       ProbeAt = 12
       After = @('data get entity ' + $Username + ' Health')
       Expect = @()
       Check = {
           param($ctx)
           if ($ctx.AfterText -match 'entity data: ([0-9.]+)f') {
               $health = [double]$matches[1]
               if ($health -lt 20.0 -and $health -gt 0.0) { return @{ Ok = $true; Why = "health $health" } }
               if ($health -le 0.0) { return @{ Ok = $false; Why = 'the zombie killed the player (health 0)' } }
           }
           return @{ Ok = $false; Why = 'the zombie never landed a hit' }
       }
       Note = 'set_entity_motion for the knockback, then the client''s own physics; Grim Simulation.' },

    @{ Name = 'container'; Title = 'open a chest and move an item'; Seconds = 24; Optional = $true
       Args = @('--press', '320,180,1@10', '--release', '320,180,1@10.3', '--click', '248,122@13', '--key', '256@16')
       Timeline = @(@{ At = 4; Retry = $true; Rcon = 'fill -4 1 -4 4 4 4 air' }, @{ At = 4.2; Retry = $true; Rcon = 'setblock 0 1 2 chest' },
                    @{ At = 4.4; Retry = $true; Rcon = 'item replace block 0 1 2 container.0 with diamond 5' }, @{ At = 6; Retry = $true; Rcon = 'tp ' + $Username + ' 0.5 1 0.5 0 0' },
                    @{ At = 8; Retry = $true; Rcon = 'rotate ' + $Username + ' 0 40' },
                    @{ At = 5; Retry = $true; Rcon = 'data get block 0 1 2 Items' })
       ProbeAt = 21
       After = @('data get block 0 1 2 Items')
       Expect = @()
       Check = {
           param($ctx)
           # The click took the diamond out of the chest's first slot: the server's own copy of the chest says so. (`data get block 0 1 2
           # Items` answers "Block at 0, 1, 2 has the following block data: [...]:" with the slots it still holds.)
           if ($ctx.AfterText -notmatch 'block data: ') { return @{ Ok = $false; Why = 'the chest was never read (its chunk is not loaded: was the player alive?)' } }
           if ($ctx.AfterText -match 'block data: \[\]') { return @{ Ok = $true; Why = 'the chest is empty: the diamond went to the player' } }
           if ($ctx.AfterText -match 'Slot: 0b') { return @{ Ok = $false; Why = 'the diamond is still in the chest''s first slot' } }
           return @{ Ok = $true; Why = 'the chest no longer holds the slot the diamond was in' }
       }
       Note = 'container_click with the state id and the hashed stacks; the server answers with the slots it really has. The click is at
           248,122: the chest window''s first slot in a 640x360 window at GUI scale 1 (auto picks 1 here, so the window is 176x168 at
           232,96 and a slot is 18 pixels from its top left; the client logs "container window ... in a NxM gui" at every open). It used
           to be 178,68, which is a slot only at GUI scale 2.' },

    @{ Name = 'creative_fly'; Title = 'creative: double-tap jump and fly'; Seconds = 26; Optional = $true
       # (the two taps have to be inside the game's seven-tick double-tap window, and the frames here are 110 ms: a fifth of a second
       # apart, not a third, which landed outside it in one run)
       Args = @('--key', '32@10', '--key', '32@10.2', '--key', '32@14+', '--key', '32@17-')
       Timeline = @(@{ At = 4; Retry = $true; Rcon = 'gamemode creative ' + $Username }, @{ At = 5; Retry = $true; Rcon = 'tp ' + $Username + ' 0 6 0 0 0' })
       ProbeAt = 22
       After = @(('data get entity ' + $Username + ' abilities'), ('data get entity ' + $Username + ' Pos'))
       Expect = @()
       Check = {
           param($ctx)
           # What proves the row: the server's own copy of the player's abilities says it is flying, and the y went up. (The NBT printer
           # writes "flying: 1b" with a space; without one the pattern never matched, which is how this row "failed" while it flew.)
           $flying = $ctx.AfterText -match 'entity data: \{.*flying: 1b'
           if ($ctx.AfterText -match 'entity data: \[-?[0-9.]+d, (-?[0-9.]+)d') {
               $y = [double]$matches[1]
               if ($flying -and $y -gt 6.0) { return @{ Ok = $true; Why = "flying on the server, y $y" } }
               if (-not $flying) { return @{ Ok = $false; Why = "the server does not have the player flying (y ${y}): no player_abilities packet" } }
               return @{ Ok = $false; Why = "flying on the server but at y ${y}" }
           }
           return @{ Ok = $false; Why = 'no position in the answer' }
       }
       Note = 'creative: the server must be told the player flies (ServerboundPlayerAbilitiesPacket, bit 2).' }
)

$rows = $allRows | Where-Object { if ($Only.Count -gt 0) { $Only -contains $_.Name } else { (-not $_.Optional) -or $IncludeOptional } }
if ($List) {
    $rows | ForEach-Object { '{0,-13} {1}{2}' -f $_.Name, $_.Title, $(if ($_.Optional) { '   (optional)' } else { '' }) }
    return
}
if ($rows.Count -eq 0) { throw 'no row was selected' }

$exePath = (Resolve-Path -LiteralPath $Exe -ErrorAction SilentlyContinue)
if (-not $exePath) {
    # A relative -Exe is taken from the repository's root, where the build is, not from the folder this script is in.
    $fromRoot = Join-Path (Split-Path -Parent $Root) $Exe
    $exePath = (Resolve-Path -LiteralPath $fromRoot -ErrorAction SilentlyContinue)
}
if (-not $exePath) { throw "no client at $Exe (build it with: cmake --build --preset release -j 3)" }
$Exe = $exePath.Path

# --- the run's folder -------------------------------------------------------------------------------------------------------
if (-not $OutDir) { $OutDir = Join-Path $Root ('runs\' + (Get-Date -Format 'yyyyMMdd-HHmmss')) }
New-Item -ItemType Directory -Force $OutDir | Out-Null
New-Item -ItemType Directory -Force $GameDir | Out-Null
$clientLog = Join-Path $GameDir 'logs\client.log'
Write-Host "client:  $Exe"
Write-Host "server:  127.0.0.1:$Port (RCON $RconPort)"
Write-Host "run:     $OutDir"

function Quote-Arg {
    param([string] $Value)
    if ($Value -match '[\s"]') { return '"' + ($Value -replace '"', '\"') + '"' }
    return $Value
}

# The last "[x, y, z]" the server printed for the player in a text, as numbers. A row that is about how far the player went reads the
# position it started from that way (the row asks the server right after the teleport) and the one it ended at, so a world spawn that
# is jittered or a teleport that did not take cannot pass the row by itself.
function Get-Position {
    param([string] $Text)
    $found = $null
    foreach ($m in [regex]::Matches($Text, 'Tester has the following entity data: \[(-?[0-9.]+)d, (-?[0-9.]+)d, (-?[0-9.]+)d')) {
        $found = @([double]$m.Groups[1].Value, [double]$m.Groups[2].Value, [double]$m.Groups[3].Value)
    }
    return $found
}

function Get-ServerLogLines {
    if (-not (Test-Path $LogFile)) { return @() }
    return @(Get-Content $LogFile -ErrorAction SilentlyContinue)
}

function Get-GrimAlerts {
    # Grim prints one line per alert to the console (alerts.print-to-console: true): "Tester failed Simulation (x1) ...".
    param([string[]] $Lines, [string] $Who)
    $out = @()
    foreach ($line in $Lines) {
        if ($line -match [regex]::Escape($Who) -and $line -match 'failed') { $out += $line }
    }
    return $out
}

function Get-GrimHistoryCount {
    param([string] $Text)
    # The history's entries are lines like "- Simulation (12/12/2026 03:04:05) 0.0001"; anything else (the help menu, an empty
    # answer) is not an entry.
    return @([regex]::Matches($Text, '(?m)^.*?[-\u2502] ([A-Za-z]+) \(')).Count
}

# --- the server -------------------------------------------------------------------------------------------------------------
if (-not $ReuseServer) {
    if (-not $NoReset) { & (Join-Path $Root 'reset-server.ps1') -RconPort $RconPort -Password $Password | Out-Null }
    & (Join-Path $Root 'start-server.ps1') -Port $Port -RconPort $RconPort -Password $Password | Out-Null
} else {
    try { Invoke-Rcon -Command 'list' -Port $RconPort -Password $Password -TimeoutMs 2000 | Out-Null }
    catch { & (Join-Path $Root 'start-server.ps1') -Port $Port -RconPort $RconPort -Password $Password | Out-Null }
}
if ($VerboseChecks) { $null = Invoke-Rcon -Command 'grim verbose' -Port $RconPort -Password $Password }

$results = New-Object System.Collections.Generic.List[object]
$historyBefore = 0
try {
    try { $historyBefore = Get-GrimHistoryCount (Invoke-Rcon -Command ('grim history ' + $Username) -Port $RconPort -Password $Password) } catch { }
    foreach ($row in $rows) {
        Write-Host ''
        Write-Host "== $($row.Name): $($row.Title)"
        $rowDir = Join-Path $OutDir $row.Name
        New-Item -ItemType Directory -Force $rowDir | Out-Null
        $startLine = (Get-ServerLogLines).Count
        # Every row starts from the same player: the saved one is thrown away before the client starts, so it spawns at the world
        # spawn with full health. Without this each row began where the last one ended (a walked distance then meant nothing) and a
        # row that killed the player left a dead body that ignores every later /tp.
        # 26.3 keeps the players in world\players\data (older versions used world\playerdata, and the world is made by whichever the
        # jar is): both are emptied, or a dead body from a row before was carried into every row after it - a server sends exactly
        # one empty chunk to a dead player, so every row began on "Loading terrain" with one chunk and no world.
        foreach ($playerData in @((Join-Path $ServerDir 'world\players\data'), (Join-Path $ServerDir 'world\playerdata'))) {
            if (-not (Test-Path $playerData)) { continue }
            foreach ($saved in Get-ChildItem -LiteralPath $playerData -Filter '*.dat*' -ErrorAction SilentlyContinue) {
                Remove-Item -LiteralPath $saved.FullName -Force -ErrorAction SilentlyContinue
            }
        }
        # The world a row starts in: day (mobs spawn on the surface at night, and a superflat world has nothing else to stand on), no
        # mobs at all (a zombie one row summoned would otherwise find the next row's player and kill it, which is how the damage row's
        # zombie went on to kill the container row's player without a word), and the ground round the spawn cleared of what the rows
        # before it put down (a stone a place_break row placed is a wall the walk rows behind it stop at). It goes in the row's own
        # timeline, a second and a half in, because the world's chunks are only loaded while somebody is in it (the spawn is not kept
        # loaded, so the same commands sent before the client starts answer "That position is not loaded").

        # Everything a row needs in the world done once (the player exists by then: the timeline waits for them).
        $stdout = Join-Path $rowDir 'client.out.txt'
        $stderr = Join-Path $rowDir 'client.err.txt'
        $png = Join-Path $rowDir 'frame.png'
        $seconds = [string]::Format([Globalization.CultureInfo]::InvariantCulture, '{0}', $row.Seconds)
        $clientArgs = @('--connect', "127.0.0.1:$Port", '--username', $Username, '--mute', '--background',
                        '--game-dir', $GameDir, '--size', '640x360', '--capture', $png, '--capture-after', $seconds)
        if ($Assets) { $clientArgs += @('--assets', $Assets) }
        if ($Data) { $clientArgs += @('--data', $Data) }
        $clientArgs += $row.Args
        $argString = ($clientArgs | ForEach-Object { Quote-Arg $_ }) -join ' '
        $watch = [Diagnostics.Stopwatch]::StartNew()
        # Start-Process with redirected output gives a process object whose ExitCode is always empty on PowerShell 5.1, so the
        # client is started through .NET directly: same hidden window, but the exit code is there afterwards.
        $startInfo = New-Object Diagnostics.ProcessStartInfo
        $startInfo.FileName = $Exe
        $startInfo.Arguments = $argString
        $startInfo.WorkingDirectory = (Split-Path -Parent $Exe)
        $startInfo.UseShellExecute = $false
        $startInfo.CreateNoWindow = $true
        $startInfo.RedirectStandardOutput = $true
        $startInfo.RedirectStandardError = $true
        $startInfo.StandardOutputEncoding = [Text.Encoding]::UTF8
        $startInfo.StandardErrorEncoding = [Text.Encoding]::UTF8
        $process = New-Object Diagnostics.Process
        $process.StartInfo = $startInfo
        [void]$process.Start()
        try { $process.PriorityClass = 'BelowNormal' } catch { }
        # Read both pipes while it runs: a full pipe buffer would freeze a client that prints a lot.
        $outText = $process.StandardOutput.ReadToEndAsync()
        $errText = $process.StandardError.ReadToEndAsync()

        # The timeline: server commands at their second into the run, retried while the player or the block is not there yet. The row's
        # own entries come after the three that put the world back the way every row expects it (see the comment above).
        $pending = @()
        $cleanup = @(@{ At = 1.5; Retry = $true; Rcon = 'time set day' }, @{ At = 1.7; Retry = $true; Rcon = 'kill @e[type=!player]' },
                     @{ At = 1.9; Retry = $true; Rcon = 'fill -8 1 -8 8 4 8 air' })
        foreach ($entry in @($cleanup) + @($row.Timeline)) { $pending += [pscustomobject]@{ At = [double]$entry.At; Rcon = $entry.Rcon; Retry = [bool]$entry.Retry; Next = [double]$entry.At; Done = $false } }
        $timedOut = $false
        $limit = $row.Seconds + 90.0
        # The server's answers about the player (health, position, a block) have to be read while the player is still online: three seconds
        # before the client captures, every After command is run once into the row's text - or at the row's own ProbeAt, because a fall's
        # damage, a jump and a knockback are only there for a moment (three seconds before the end they are long over).
        $probeText = ''
        $probed = $false
        $probeAt = if ($row.ContainsKey('ProbeAt')) { [double]$row.ProbeAt } else { $row.Seconds - 3.0 }
        $timelineLog = New-Object System.Collections.Generic.List[string]
        while ($true) {
            $elapsed = $watch.Elapsed.TotalSeconds
            if (-not $probed -and $elapsed -ge $probeAt) {
                $probed = $true
                $probeParts = New-Object System.Collections.Generic.List[string]
                foreach ($command in @($row.After)) {
                    if (-not $command) { continue }
                    try { $probeParts.Add("> $command`n" + (Invoke-Rcon -Command $command -Port $RconPort -Password $Password)) } catch { $probeParts.Add("> $command`n(error: $($_.Exception.Message))") }
                }
                $probeText = $probeParts -join "`n"
            }
            foreach ($entry in $pending) {
                if ($entry.Done -or $elapsed -lt $entry.Next) { continue }
                if ($elapsed -gt $entry.At + 30.0) { $entry.Done = $true; $timelineLog.Add("$([math]::Round($entry.Next, 1))s > $($entry.Rcon)`n(gave up)"); continue }
                try {
                    $answer = Invoke-Rcon -Command $entry.Rcon -Port $RconPort -Password $Password -TimeoutMs 4000
                    # Every command and what it answered goes in the row's file: a timeline step that did nothing is otherwise invisible.
                    $timelineLog.Add("$([math]::Round($elapsed, 1))s > $($entry.Rcon)`n$($answer.Trim())")
                    if ($entry.Retry -and $answer -match 'No (entity|player) was found|That position is not loaded') { $entry.Next = $elapsed + 1.0 }
                    else { $entry.Done = $true }
                } catch {
                    if ($elapsed -gt $entry.At + 15.0) { $entry.Done = $true; $timelineLog.Add("$([math]::Round($elapsed, 1))s > $($entry.Rcon)`n(error: $($_.Exception.Message))") } else { $entry.Next = $elapsed + 1.0 }
                }
            }
            if ($process.HasExited) { break }
            if ($elapsed -gt $limit) { $timedOut = $true; break }
            Start-Sleep -Milliseconds 150
        }
        $exitCode = $null
        if (-not $process.HasExited) { try { $process.Kill() } catch { } }
        try { $process.WaitForExit(); $exitCode = $process.ExitCode } catch { }
        $watch.Stop()
        Set-Content -Encoding utf8 -Path $stdout -Value ($outText.Result)
        Set-Content -Encoding utf8 -Path $stderr -Value ($errText.Result)

        # What the row left behind: the client's own log, the server's lines since it started, Grim's history for the player.
        $serverLines = @(Get-ServerLogLines | Select-Object -Skip $startLine)
        $alerts = Get-GrimAlerts -Lines $serverLines -Who $Username
        $afterParts = New-Object System.Collections.Generic.List[string]
        foreach ($command in @($row.After)) {
            if (-not $command) { continue }
            try { $afterParts.Add("> $command`n" + (Invoke-Rcon -Command $command -Port $RconPort -Password $Password)) } catch { $afterParts.Add("> $command`n(error: $($_.Exception.Message))") }
        }
        $afterText = ''
        $afterBody = $afterParts -join "`n"
        if ($probeText) { $afterText = $probeText + "`n--- after the client had gone ---`n" + $afterBody } else { $afterText = $afterBody }
        $historyText = ''
        try { $historyText = Invoke-Rcon -Command ('grim history ' + $Username) -Port $RconPort -Password $Password } catch { }
        $historyCount = Get-GrimHistoryCount $historyText
        $clientText = ''
        foreach ($file in @($stdout, $stderr)) { if (Test-Path $file) { $clientText += (Get-Content $file -Raw -ErrorAction SilentlyContinue) } }
        if (Test-Path $clientLog) { $clientText += (Get-Content $clientLog -Tail 400 -ErrorAction SilentlyContinue | Out-String) }
        Add-Content -Encoding utf8 -Path (Join-Path $rowDir 'row.txt') -Value @(
            "row: $($row.Name) - $($row.Title)",
            "client args: $argString",
            "exit: $(if ($null -eq $exitCode) { 'unknown' } else { $exitCode }) after $([math]::Round($watch.Elapsed.TotalSeconds, 1)) s$(if ($timedOut) { ' (TIMED OUT)' } else { '' })",
            '',
            '--- client output ---', $clientText,
            '--- server log since the row started ---', ($serverLines -join "`n"),
            '--- timeline (the server commands the row sent, and their answers) ---', ($timelineLog -join "`n"),
            '--- server answers (three seconds before the capture, then again after the client left) ---', $afterText,
            '--- grim history ---', $historyText,
            '--- note ---', $row.Note
        )

        # Pass or fail.
        $failures = New-Object System.Collections.Generic.List[string]
        if ($timedOut) { $failures.Add('the client did not finish (timeout)') }
        elseif ($null -eq $exitCode) { $failures.Add('the client gave no exit code') }
        elseif ($exitCode -ne 0) { $failures.Add("the client exited with $exitCode") }
        if ($alerts.Count -gt 0) { $failures.Add("$($alerts.Count) Grim alert(s)") }
        if ($serverLines -match 'moved wrongly!|moved too quickly!|invalid_player_movement|Flying is not enabled|chat validation failed') { $failures.Add('the server complained about the movement') }
        if ($clientText -match 'Disconnected:|kicked|Illegal characters') { $failures.Add('the client saw a disconnect') }
        $expectFails = @()
        foreach ($pattern in @($row.Expect)) {
            if (-not $pattern) { continue }
            $found = ($clientText -match $pattern) -or (($serverLines -join "`n") -match $pattern) -or ($afterText -match $pattern)
            if (-not $found) { $expectFails += $pattern }
        }
        if ($expectFails.Count -gt 0) { $failures.Add("missing: $($expectFails -join ', ')") }
        if ($historyCount -gt $historyBefore) { $failures.Add("Grim history grew from $historyBefore to $historyCount") }
        $why = ''
        if ($row.ContainsKey('Check')) {
            # (TimelineText is what the server answered the row's own commands while the client ran: a block read after a break, say.)
            $check = & $row.Check @{ AfterText = $afterText; ClientText = $clientText; ServerText = ($serverLines -join "`n"); TimelineText = ($timelineLog -join "`n") }
            if (-not $check.Ok) { $failures.Add($check.Why) }
            $why = $check.Why
        }
        $historyBefore = $historyCount
        if (-not $KeepPngs -and (Test-Path $png)) { Remove-Item $png -Force -ErrorAction SilentlyContinue }
        $pass = ($failures.Count -eq 0)
        $detail = if ($pass) { ($(if ($why) { "ok: $why" } else { '' })) } else { $failures -join '; ' }
        $results.Add([pscustomobject]@{ Row = $row.Name; Pass = $pass; Alerts = $alerts.Count; History = $historyCount; Detail = $detail.Trim() })
        Write-Host ("   " + $(if ($pass) { 'PASS' } else { 'FAIL' }) + $(if ($results[$results.Count - 1].Detail) { "  $($results[$results.Count - 1].Detail)" } else { '' }))
    }
} finally {
    if ($VerboseChecks) { try { $null = Invoke-Rcon -Command 'grim verbose' -Port $RconPort -Password $Password } catch { } }
    if (-not $ReuseServer) { & (Join-Path $Root 'stop-server.ps1') -RconPort $RconPort -Password $Password -ForceKill -Quiet | Out-Null }
}

# --- one summary -------------------------------------------------------------------------------------------------------------
$passed = @($results | Where-Object Pass).Count
$lines = New-Object System.Collections.Generic.List[string]
$lines.Add("# Anticheat matrix, $(Get-Date -Format 'yyyy-MM-dd HH:mm')")
$lines.Add('')
$lines.Add("client: ``$Exe``   server: 127.0.0.1:$Port, Grim 2.3.75   passed $passed of $($results.Count)")
$lines.Add('')
$lines.Add('| row | result | Grim alerts | Grim history | what was wrong |')
$lines.Add('|---|---|---|---|---|')
foreach ($r in $results) {
    $lines.Add("| $($r.Row) | $(if ($r.Pass) { 'PASS' } else { 'FAIL' }) | $($r.Alerts) | $($r.History) | $($r.Detail) |")
}
$lines.Add('')
$lines.Add('Each row''s client output, the server lines it produced, Grim''s history and the row''s note are in the folder named after it.')
$summary = $lines -join "`n"
Set-Content -Encoding utf8 -Path (Join-Path $OutDir 'summary.md') -Value $summary
$results | Export-Csv -NoTypeInformation -Encoding utf8 -Path (Join-Path $OutDir 'results.csv')
Write-Host ''
Write-Host $summary
Write-Host ''
Write-Host "wrote $OutDir"
if ($passed -ne $results.Count) { exit 1 }
