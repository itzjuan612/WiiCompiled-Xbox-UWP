# Starts one race straight away, without the menus: a window to pick everything, or the same as options.
#
#   Start-Race.cmd                      opens the window
#   Start-Race.cmd -Track "Rainbow Road" -Character "Dry Bowser" -Vehicle "Piranha Prowler" -Racers 1024 -Record
#   Start-Race.cmd -Racers 1024 -Chaos "size:50,cc:400"    small karts at 400cc
#   Start-Race.cmd -Racers 255 -GiveMe bulletfirst -FromLap 1    items for you once you come over the line
#   Start-Race.cmd -Racers 255 -Laps 15 -Chaos "knockout:30"    ten rounds, 30 seconds each
#   Start-Race.cmd -Racers 1000 -Rivals "500 Bowser on Bowser Bike, 500 Wario on Wario Bike"    who you race against, and how many of each
#   Start-Race.cmd -Racers 1001 -Rivals "500 fk-23 for red, 500 mr-5 for blue"    skins from your Retro Rewind or Character Expansion folder
#   Start-Race.cmd -Surprise            another track, character and chaos each time; what else you name stays as named
#   Start-Race.cmd -Racers 1024 -Chaos "size:300" -Save Giants    keeps that under a name, and Start-Race.cmd -Setup Giants starts it
#   Start-Race.cmd -List                every track, character, vehicle and chaos option with its name
#
# It only puts the options of the game together (docs/mkw100/race-studio.md) and starts it. Nothing is saved
# in the game's settings; the window remembers its own choices in UserData\race-studio.json, setups are in UserData\race-setups.json.
param(
    [string]$Track, [string]$Character, [string]$Vehicle,
    [int]$Racers = 0, [int]$Laps = 0, [string]$Start = '',        # Start: a place, 'last' or 'first'
    [ValidateSet('', 'you', 'computer')][string]$Driver = '',
    [string]$Rivals = '',                                             # varied, standard, or '<how many> <character or any> on <vehicle or any>, ...'; 'together': each kind in one block; fk-23 for a character: with that skin
    [string]$GiveMe = '', [int]$FromLap = -1,                         # items for you while you race, from this lap on (0: from the start)
    [string]$ItemOdds = '',                                           # item:times,... e.g. "bullet:3,star:0.5": more or less often from item boxes
    [string]$Chaos = '',                                              # name:number,... (-List shows them)
    [ValidateSet('', 'you', 'leader', 'crowd', 'tv')][string]$Camera = '',   # whom it follows; tv: a new view every few seconds
    [ValidateRange(-1, 60)][int]$CameraFrom = -1,                     # your own view first, until this many seconds after GO
    [ValidateRange(-1, 60)][int]$CameraStay = -1,                     # leader: a new one is shown after at least so many seconds in front (0: at once)
    [string]$CameraBack = '',                                         # back to your own view in between: '20:5' is every 20 seconds, for 5
    [ValidateSet('', 'usual', 'rr', 'cx', 'everybody')][string]$Looks = '',   # the other racers' looks: Retro Rewind's or Character Expansion's; everybody: each one a custom character
    [string]$OwnLook = '',                                            # a custom character for you, by its file in the folder: fk-23 (pick Funky Kong for fk)
    [string]$Setup = '', [string]$Save = '', [switch]$Surprise,
    [switch]$AnyVehicle,                                              # any character in any vehicle: -Vehicle and -Rivals "any on Sprinter" go for all weight classes
    [ValidateRange(-1, 600)][int]$EndAfterFirst = -1,                  # the race ends this many seconds after the first racer finished; -1: as usual
    [string]$RaceNumber = '',                                         # random: another race every time, also when the computer drives you; or the number of one to see again
    [switch]$Record, [switch]$ScrollResults, [switch]$CarefulCpus, [switch]$List, [switch]$ShowCommand, [string]$Game = ''
)
$ErrorActionPreference = 'Stop'
trap { Write-Host $_.Exception.Message; exit 1 }  # a sentence, not a script error
$repo = Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path))

$tracks = 'Mario Circuit', 'Moo Moo Meadows', 'Mushroom Gorge', 'Grumble Volcano', "Toad's Factory", 'Coconut Mall', 'DK Summit',
    "Wario's Gold Mine", 'Luigi Circuit', 'Daisy Circuit', 'Moonview Highway', 'Maple Treeway', "Bowser's Castle", 'Rainbow Road',
    'Dry Dry Ruins', 'Koopa Cape', 'GCN Peach Beach', 'GCN Mario Circuit', 'GCN Waluigi Stadium', 'GCN DK Mountain', 'DS Yoshi Falls',
    'DS Desert Hills', 'DS Peach Gardens', 'DS Delfino Square', 'SNES Mario Circuit 3', 'SNES Ghost Valley 2', 'N64 Mario Raceway',
    'N64 Sherbet Land', "N64 Bowser's Castle", "N64 DK's Jungle Parkway", 'GBA Bowser Castle 3', 'GBA Shy Guy Beach'
$characters = 'Mario', 'Baby Peach', 'Waluigi', 'Bowser', 'Baby Daisy', 'Dry Bones', 'Baby Mario', 'Luigi', 'Toad', 'Donkey Kong', 'Yoshi',
    'Wario', 'Baby Luigi', 'Toadette', 'Koopa Troopa', 'Daisy', 'Peach', 'Birdo', 'Diddy Kong', 'King Boo', 'Bowser Jr.', 'Dry Bowser',
    'Funky Kong', 'Rosalina'
$weights = 1, 0, 2, 2, 0, 0, 0, 1, 0, 2, 1, 2, 0, 0, 0, 1, 1, 1, 1, 2, 1, 2, 2, 2          # 0 small, 1 medium, 2 large
$vehicles = 'Standard Kart S', 'Standard Kart M', 'Standard Kart L', 'Booster Seat', 'Classic Dragster', 'Offroader', 'Mini Beast', 'Wild Wing',
    'Flame Flyer', 'Cheep Charger', 'Super Blooper', 'Piranha Prowler', 'Tiny Titan', 'Daytripper', 'Jetsetter', 'Blue Falcon', 'Sprinter',
    'Honeycoupe', 'Standard Bike S', 'Standard Bike M', 'Standard Bike L', 'Bullet Bike', 'Mach Bike', 'Flame Runner', 'Bit Bike', 'Sugarscoot',
    'Wario Bike', 'Quacker', 'Zip Zip', 'Shooting Star', 'Magikruiser', 'Sneakster', 'Spear', 'Jet Bubble', 'Dolphin Dasher', 'Phantom'
# What the PAL game calls those with another name there.
$pal = @{ 3 = 'Baby Booster'; 4 = 'Nostalgia 1'; 6 = 'Concerto'; 10 = 'Turbo Blooper'; 12 = 'Rally Romper'; 13 = 'Royal Racer'; 14 = 'Aero Glider'; 16 = 'B Dasher Mk. 2'; 17 = 'Dragonetti'
    23 = 'Bowser Bike'; 24 = 'Nanobike'; 25 = 'Bon Bon'; 28 = 'Rapide'; 29 = 'Twinkle Star'; 31 = 'Nitrocycle'; 32 = 'Torpedo'; 33 = 'Bubble Bike' }
$vehicleNames = 0..35 | ForEach-Object { if ($pal[$_]) { "$($vehicles[$_]) ($($pal[$_]))" } else { $vehicles[$_] } }
$classes = 'small', 'medium', 'large'
$short = 'mr', 'bpc', 'wl', 'kp', 'bds', 'ka', 'bmr', 'lg', 'ko', 'dk', 'ys', 'wr', 'blg', 'kk', 'nk', 'ds', 'pc', 'ca', 'dd', 'kt', 'jr', 'bk', 'fk', 'rs'  # in file names
# The chaos options as in runtime/src/hle/chaos.cpp: name, lowest, highest, normal, what the window calls it, and names for the numbers from the lowest on.
$items = 'Completely random', 'As usual', 'Only Green Shells', 'Only Red Shells', 'Only Bananas', 'Only Fake Item Boxes', 'Only Mushrooms', 'Only Triple Mushrooms',
    'Only Bob-ombs', 'Only Spiny Shells', 'Only Lightning', 'Only Stars', 'Only Golden Mushrooms', 'Only Mega Mushrooms', 'Only Bloopers', 'Only POW Blocks',
    'Only Thunder Clouds', 'Only Bullet Bills', 'Only Triple Green Shells', 'Only Triple Red Shells', 'Only Triple Bananas'
$options = @(
    @('cc', 0, 9999, 0, 'Engine class (0: 150cc)'), @('size', 5, 1000, 100, 'Size of the karts %'), @('my_size', 0, 1000, 0, 'Your size % (0: same)'),
    @('size_mix', 0, 1, 0, 'Every kart another size'), @('size_wave', 0, 60, 0, 'Grow and shrink, seconds'), @('bullet_size', 0, 1000, 0, 'Bullet Bill size % (0: as kart)'), @('gravity', 5, 1000, 100, 'Gravity %'),
    @('weight', 1, 1000, 100, 'Weight %'), @('my_weight', 0, 1000, 0, 'Your weight % (0: same)'), @('handling', 10, 500, 100, 'Handling %'), @('acceleration', 5, 1000, 100, 'Acceleration %'),
    @('grip', 5, 200, 100, 'Grip in turns %'), @('off_road', 0, 1, 1, 'Off-road slows karts down'), @('item', -2, 18, -1, 'Item boxes', $items),
    @('bullets', 0, 5000, 0, 'Bullet Bills at once (0: one)'),
    @('everyone', 0, 3, 0, 'Everybody starts with', @('Nothing', 'A star', 'A Mega Mushroom', 'A Bullet Bill')),
    @('everyone_first', 0, 120, 0, '... first after, seconds (0: at GO)'), @('everyone_again', 0, 120, 0, '... again every, seconds'), @('everyone_who', 0, 3, 0, '... who gets it', @('Everybody', 'Light characters', 'Medium characters', 'Heavy characters')), @('items_every', 0, 600, 0, 'Items for all, seconds'), @('item_rain', 0, 60, 0, 'Item rain, a second'), @('all_land', -1, 1, -1, 'Every item can lie on the road', @('With more than 12 racers', 'No', 'Yes, with fewer too')), @('rain_cloud', 0, 1, 0, 'Item rain with Thunder Clouds'), @('rain_power', 0, 100, 20, '... stars, megas and Bullet Bills %'), @('lightning', 0, 600, 0, 'Lightning every, seconds'), @('lightning_length', 10, 2000, 100, 'Lightning lasts %'),
    @('explosions', 10, 2000, 100, 'Size of explosions %'), @('blue_shells', 0, 300, 0, 'Blue shells a minute'),
    @('bombs_every', 0, 600, 0, 'Bob-ombs for others, seconds'), @('bombs_racers', 1, 100, 10, '... for how many %'),
    @('extra_boxes', 0, 20, 0, 'Extra rows of item boxes'), @('box_rain', 0, 10, 0, 'Item box rain, a second'), @('knockout', 0, 600, 0, 'Knockout every, seconds'),
    @('knockout_racers', 0, 5000, 0, '... racers out (0: a tenth)'), @('knockout_lap', 0, 1, 0, 'Lap KO: knockout after every lap'),
    @('knockout_lap_racers', 0, 5000, 0, '... racers out each lap (0: fits the laps)'), @('knockout_me', 0, 1, 1, '... it can be you'),
    @('knockout_fall', 0, 1, 0, 'Whoever falls off is out'), @('knockout_hit', 0, 3, 0, 'Whoever is hit is out', @('No', 'By any hit but lightning, POW', 'By an explosion', 'By any hit')), @('knockout_no_blue', 0, 1, 0, '... but not by a blue shell'), @('knockout_still', 0, 120, 10, '... or stands still, seconds (0: no)'),
    @('knockout_players', 0, 1, 0, 'Race ends when all players are out'),
    @('mega_swap', 0, 120, 0, 'Giants in turn, seconds'),
    @('random_hits', 0, 1, 0, 'Every hit does something else'), @('go', 0, 1, 0, 'You never stop accelerating'))

# Items for the player's racer: name, what the window calls it, and what the game gets for each (runtime/src/hle/race_studio.cpp, --race-help).
$gifts = @(
    @('none', 'Nothing'), @('star', 'A star, again and again', 'repeat=star'), @('mega', 'A Mega Mushroom, again and again', 'repeat=mega'),
    @('bullet', 'A Bullet Bill, again and again', 'repeat=bullet'), @('starmega', 'Star and mega in turn', 'repeat=starmega'),
    @('turns', 'Star, mega and bullet in turn', 'repeat=turns'), @('starbombs', 'A star, throwing Bob-ombs', 'repeat=starbombs'),
    @('bulletfirst', 'A Bullet Bill, then star and mega', 'bullet', 'repeat=starmega'))

$cameras = @(@('you', 'Behind you'), @('leader', 'Behind the leader'), @('crowd', 'The biggest crowd'), @('tv', 'TV: a new view every few seconds'))
$looksOf = @(@('usual', 'As usual'), @('cx', 'Character Expansion (lower FPS)'), @('everybody', 'All of them custom characters'), @('rr', 'Retro Rewind (lower FPS)'))
# What "Surprise me" picks from: plays well, nothing extreme.
$fun = @{ cc = 100, 200, 300, 400; size = 30, 50, 70, 150, 200, 300; my_size = 30, 200, 400; size_mix = 1; size_wave = 5, 10, 20; bullet_size = 30, 300; gravity = 30, 50, 200
    my_weight = 30, 300; handling = 60, 200; acceleration = 300; grip = 40, 150; off_road = 0; item = -2, 0, 4, 6, 9, 10, 11, 15; everyone = 1, 2, 3
    item_rain = 3, 8, 15; all_land = 1; lightning = 20, 30, 60; explosions = 200, 300, 500; blue_shells = 10, 30; extra_boxes = 5, 10; box_rain = 2, 5; random_hits = 1 }

# The one entry that is meant: the exact name, else the only one holding the text.
function Find-Entry([string[]]$names, [string]$text, [string]$what) {
    $key = { param($s) ($s -replace "[^A-Za-z0-9]", '').ToLowerInvariant() }
    $want = & $key $text
    $exact = @(0..($names.Count - 1) | Where-Object { (& $key $names[$_]) -eq $want })
    if ($exact.Count -eq 1) { return $exact[0] }
    $some = @(0..($names.Count - 1) | Where-Object { $want -and (& $key $names[$_]).Contains($want) })
    if ($some.Count -eq 1) { return $some[0] }
    if ($some.Count) { throw "$what '$text' could be: $(($some | ForEach-Object { $names[$_] }) -join ', ')" }
    throw "No $what '$text'. Start-Race.cmd -List shows them all."
}

# Team colours in the game's order (runtime/src/hle/teams.cpp), and the order in which kinds without one get theirs (rivals.cpp).
$teamColours = 'red', 'orange', 'yellow', 'green', 'blue', 'purple', 'pink', 'cyan', 'lime', 'brown', 'white', 'magenta'
$teamOrder = 0, 4, 2, 3, 1, 5, 6, 7, 8, 9, 10, 11
$anyOf = 'any light', 'any medium', 'any heavy'                                                   # characters -2, -3, -4
function Get-Weight([int]$character) { if ($character -ge 0) { $weights[$character] } elseif ($character -le -2) { -2 - $character } else { -1 } }  # -1: any
function Get-Who([int]$character) { if ($character -ge 0) { $characters[$character] } elseif ($character -le -2) { $anyOf[-2 - $character] } else { 'any' } }
function Find-Vehicle([string]$text) {
    $k = ($text -replace '[^A-Za-z0-9]', '').ToLowerInvariant()
    foreach ($i in $pal.Keys) { if (($pal[$i] -replace '[^A-Za-z0-9]', '').ToLowerInvariant() -eq $k) { return $i } }
    Find-Entry $vehicleNames $text 'vehicle'
}
# '500 Bowser on Bowser Bike, 500 any on Quacker, together' as a list of kinds (-1: any) and whether each starts in one block.
# '1000 Mario for red, 1000 any light for green': teams, a colour each (team -1: none).
# '500 fk-23 for red, 500 ma-5 for blue': a skin, by the character and number in the names of its files (skin 0: the normal look).
function Read-Rivals([string]$text) {
    $kinds = @(); $together = $false; $teams = $false
    foreach ($one in ($text -split ',' | ForEach-Object { $_.Trim() } | Where-Object { $_ })) {
        if ($one -eq 'together') { $together = $true; continue }
        if ($one -eq 'teams') { $teams = $true; continue }
        $team = -1
        if ($one -match '^(.+?)\s+for\s+(?:the\s+)?(?:team\s+)?([a-z]+)(?:\s+team)?$') {
            $one = $Matches[1]; $team = [array]::IndexOf($teamColours, $Matches[2].ToLowerInvariant()); $teams = $true
            if ($team -lt 0) { throw "Rivals: no team colour '$($Matches[2])'. They are: $($teamColours -join ', ')." }
        }
        if ($one -notmatch '^(?:(\d+)\s*%?\s+)?(.+?)(?:\s+(?:on|in)\s+(?:the\s+)?(.+))?$') { throw "Rivals: '$one' is not like '500 Bowser on Wario Bike'." }
        $many = if ($Matches[1]) { [int]$Matches[1] } else { 1 }; $who = $Matches[2]; $what = $Matches[3]
        if ($many -lt 1 -or $many -gt 10240) { throw 'Rivals: 1 to 10240 of each.' }
        $skin = 0
        $character = if ($who -match '^([a-z]{2,3})-(\d{1,3})s?$') {
            $code = $Matches[1].ToLowerInvariant(); $skin = [int]$Matches[2]; if ($code -eq 'ma') { $code = 'mr' }  # Mario's files say mr
            $found = [array]::IndexOf($short, $code)
            if ($found -lt 0) { throw "Rivals: no character '$code' for the skin '$who'. They are: $($short -join ' ')." }
            if ($skin -lt 1 -or $skin -gt 100) { throw "Rivals: skins have the numbers 1 to 100, not '$who'." }
            $found
        } elseif ($who -match '^(any|anybody|all)$') { -1 } elseif ($who -match '^(?:any |all )?(light|medium|heavy|heavies)(?:weights?| ones?)?$') { -2 - [array]::IndexOf(@('light', 'medium', 'heavy'), ($Matches[1].ToLowerInvariant() -replace "ies$", "y")) } else { try { Find-Entry $characters $who 'character' } catch { if ($who -notmatch 's$') { throw }; Find-Entry $characters $who.TrimEnd('s') 'character' } }
        $vehicle = if (!$what -or $what -match '^(any|anything|all)$') { -1 } else { Find-Vehicle $what }
        if (!$AnyVehicle -and $character -ne -1 -and $vehicle -ge 0 -and $vehicle % 3 -ne (Get-Weight $character)) {
            throw "$(Get-Who $character) is $($classes[(Get-Weight $character)]) and cannot drive the $($vehicleNames[$vehicle]) ($($classes[$vehicle % 3]))."
        }
        $kinds += [pscustomobject]@{ many = $many; character = $character; vehicle = $vehicle; team = $team; skin = $skin }
    }
    if ($teams) {
        foreach ($k in $kinds) { if ($k.team -lt 0) { $k.team = @(@($teamOrder | Where-Object { @($kinds.team) -notcontains $_ }) + 0)[0] } }
    }
    if (!$kinds.Count -or $kinds.Count -gt 12) { throw "Rivals: 'varied', 'standard', or 1 to 12 kinds like '500 Bowser on Bowser Bike, 500 Wario on Wario Bike'." }
    [pscustomobject]@{ kinds = $kinds; together = $together }
}
function Get-Skin($kind) { if ($kind.skin) { "$($short[$kind.character])-$($kind.skin)" } }
# The skins in the player's folder: 'fk-23' -> the vehicles it is there for. Which folder: as the game chooses it (runtime/src/hle/base_skins.cpp).
function Get-LooksFolder([string]$which) {
    $name = @{ rr = 'play-rr'; cx = 'play-rr-cx' }[$which]; $key = @{ rr = 'skins_retro_rewind'; cx = 'skins_character_expansion' }[$which]
    foreach ($file in 'UserData\Config.toml', 'Config.toml') {
        $path = Join-Path $stage $file
        if (!(Test-Path $path)) { continue }
        $line = Select-String -Path $path -Pattern "^\s*$key\s*=\s*[`"'](.+?)[`"']" | Select-Object -First 1
        if (!$line) { continue }
        $base = $line.Matches[0].Groups[1].Value -replace '\\\\', '\'
        if (![IO.Path]::IsPathRooted($base)) { $base = Join-Path (Split-Path -Parent $path) $base }
        foreach ($in in 'RetroRewind6\Character', 'Character', '') { $at = [IO.Path]::Combine($base, $in); if (Test-Path -LiteralPath $at -PathType Container) { return $at } }  # Join-Path stops at a drive that is not there
        return
    }
    foreach ($folder in @(Get-ChildItem (Split-Path -Parent $stage) -Directory -Filter "$name*" | Where-Object { $_.Name -eq $name -or $_.Name -like "$name-*" } | Sort-Object { $_.Name -ne $name }, Name)) {
        foreach ($in in 'RetroRewind6\Character', 'Character') { $at = Join-Path $folder.FullName $in; if (Test-Path $at -PathType Container) { return $at } }
    }
}
$vehicleCodes = 0..35 | ForEach-Object { 'sml'[$_ % 3] + ('df', 'a', 'b', 'c', 'd', 'e')[[Math]::Floor($_ % 18 / 3)] + $(if ($_ -lt 18) { '_kart' } else { '_bike' }) }
$skinLists = @{}
function Get-Skins {
    $which = if ($c.looks -eq 'rr') { 'rr' } elseif ($c.looks -ne 'usual' -or (Get-LooksFolder 'cx')) { 'cx' } else { 'rr' }
    if (!$skinLists.ContainsKey($which)) {
        $all = @{}; $folder = Get-LooksFolder $which
        if ($folder) {
            foreach ($file in [IO.Directory]::GetFiles($folder, '*.szs')) {
                if ([IO.Path]::GetFileName($file) -notmatch '^([a-z_]+)-([a-z]+-\d+)\.szs$') { continue }
                $v = [array]::IndexOf($vehicleCodes, $Matches[1]); if ($v -lt 0) { continue }
                if (!$all.ContainsKey($Matches[2])) { $all[$Matches[2]] = New-Object Collections.Generic.List[int] }
                $all[$Matches[2]].Add($v)
            }
        }
        $skinLists[$which] = $all
    }
    $skinLists[$which]
}
# What will not go as wished with the skins of a mix, in sentences. The race starts all the same: those racers have their normal look.
function Get-SkinTrouble($mix) {
    $with = @($mix.kinds | Where-Object { $_.skin }); if (!$with.Count) { return }
    $there = Get-Skins
    if (!$there.Count) { return 'No Retro Rewind or Character Expansion folder next to the game: the racers with a skin have their normal look.' }
    foreach ($k in $with) {
        $name = Get-Skin $k
        if (!$there.ContainsKey($name)) { "Your folder has no $($name): these racers have their normal look." }
        elseif ($k.vehicle -ge 0 -and !$there[$name].Contains($k.vehicle)) { "$name is not there for the $($vehicleNames[$k.vehicle]): these racers have their normal look." }
    }
}
function Write-Rivals($mix) {
    $t = @($mix.kinds | ForEach-Object {
        "$($_.many) $(if ($_.skin) { Get-Skin $_ } else { Get-Who $_.character })$(if ($_.vehicle -ge 0) { " on $($vehicles[$_.vehicle])" })$(if ($_.team -ge 0) { " for $($teamColours[$_.team])" })" })
    if ($mix.together) { $t += 'together' }
    $t -join ', '
}
# How many of each there are against $racers racers, as the game deals them (runtime/src/hle/rivals.cpp).
function Count-Rivals($mix, [int]$racers) {
    $all = ($mix.kinds | Measure-Object many -Sum).Sum; $left = $racers; $i = 0
    $t = @($mix.kinds | ForEach-Object { $n = [Math]::Floor($_.many * $racers / $all); $left -= $n; [pscustomobject]@{ at = $i++; n = $n; cut = ($_.many * $racers) % $all; kind = $_ } })
    foreach ($k in ($t | Sort-Object @{ Expression = 'cut'; Descending = $true }, at)) { if ($left -gt 0) { $k.n++; $left-- } }
    ($t | ForEach-Object { "$($_.n) $(if ($_.kind.character -eq -1) { 'of any character' } else { Get-Who $_.kind.character })$(if ($_.kind.skin) { " $(Get-Skin $_.kind)" })$(if ($_.kind.vehicle -ge 0) { " on $($vehicleNames[$_.kind.vehicle])" })$(if ($_.kind.team -ge 0) { " ($($teamColours[$_.kind.team]))" })" }) -join ', '
}

if ($List) {
    'Tracks:'; $tracks | ForEach-Object { "  $_" }
    'Characters and their vehicles:'
    foreach ($w in 0..2) {
        "  $($classes[$w]): " + ((0..23 | Where-Object { $weights[$_] -eq $w } | ForEach-Object { $characters[$_] }) -join ', ')
        "    drive: " + ((0..35 | Where-Object { $_ % 3 -eq $w } | ForEach-Object { $vehicleNames[$_] }) -join ', ')
    }
    'Chaos options (-Chaos "name:number,..."):'
    foreach ($o in $options) {
        "  $($o[0]): $($o[1]) to $($o[2]), normal $($o[3]). $($o[4])"
        if ($o.Count -gt 5) { "    " + ((0..($o[5].Count - 1) | ForEach-Object { "$($_ + $o[1]) $($o[5][$_])" }) -join ', ') }
    }
    'Items for you (-GiveMe, with -FromLap):'
    foreach ($g in $gifts) { "  $($g[0]): $($g[1])" }
    exit 0
}

if (!$Game) { $Game = Join-Path $repo 'play\WiiCompiled.exe' }
if (!(Test-Path $Game)) { Write-Host "The game is not there: $Game`nRun Install-MKW100.cmd first."; exit 1 }
$stage = Split-Path -Parent (Resolve-Path $Game)
$memory = Join-Path $stage 'UserData\race-studio.json'
$setupFile = Join-Path $stage 'UserData\race-setups.json'

# What to start with: the last choices, then what the command line names.
$c = @{ track = 8; character = 22; vehicle = 23; racers = 100; laps = 3; start = 'last'; driver = 'you'; rivals = 'varied'; record = $false; scroll = $false; careful = $false; chaos = ''; giveme = 'none'; fromlap = 0; camera = 'you'; camerafrom = 0; camerastay = 8; cameraback = ''; looks = 'usual'; ownlook = ''; itemodds = ''; endafter = -1; number = '' }
$usual = $c.Clone()
function Use-Choices($from) { foreach ($k in @($c.Keys)) { $c[$k] = if ($null -ne $from.$k) { $from.$k } else { $usual[$k] } } }
function Read-Setups {
    $t = [ordered]@{}
    if (Test-Path $setupFile) { foreach ($p in (Get-Content $setupFile -Raw | ConvertFrom-Json).PSObject.Properties) { $t[$p.Name] = $p.Value } }
    $t
}
function Write-Setups($t) {
    $folder = Split-Path -Parent $setupFile
    if (!(Test-Path $folder)) { throw "Start the game once first: $folder is not there yet." }
    [pscustomobject]$t | ConvertTo-Json -Depth 4 | Set-Content $setupFile -Encoding utf8
}
function Save-Setup([string]$name) { $t = Read-Setups; $t[$name] = [pscustomobject]$c; Write-Setups $t }
function Use-Setup([string]$name) {
    $t = Read-Setups
    if (!$t.Contains($name)) { throw "No setup '$name'. There are: $(@($t.Keys) -join ', ')" }
    Use-Choices $t[$name]
}
# Another track, character with a vehicle that fits, and two to four chaos options. Racers, laps and the rest stay.
function Set-Surprise {
    $c.track = Get-Random -Maximum $tracks.Count
    $c.character = Get-Random -Maximum $characters.Count
    $c.vehicle = 0..35 | Where-Object { $_ % 3 -eq $weights[$c.character] } | Get-Random
    $c.chaos = ($fun.Keys | Get-Random -Count (Get-Random -Minimum 2 -Maximum 5) | ForEach-Object { "${_}:$($fun[$_] | Get-Random)" }) -join ','
}
$window = $PSBoundParameters.Keys.Where({ $_ -notin 'Game', 'ShowCommand' }).Count -eq 0
if ($window -and (Test-Path $memory)) {
    try { Use-Choices (Get-Content $memory -Raw | ConvertFrom-Json) } catch {}
}
if ($Setup) { Use-Setup $Setup }
if ($Surprise) { Set-Surprise }
if ($Track) { $c.track = Find-Entry $tracks $Track 'track' }
if ($Character) { $c.character = Find-Entry $characters $Character 'character' }
if ($Vehicle) { $c.vehicle = Find-Vehicle $Vehicle }
elseif ($Character) { $c.vehicle = $weights[$c.character] }                                    # the standard kart of the size
if ($Racers) { $c.racers = $Racers }; if ($Laps) { $c.laps = $Laps }; if ($Start) { $c.start = $Start }
if ($Driver) { $c.driver = $Driver }; if ($Rivals) { $c.rivals = if ($Rivals -in 'varied', 'standard') { $Rivals } else { Write-Rivals (Read-Rivals $Rivals) } }
if ($GiveMe) { $c.giveme = $GiveMe }; if ($FromLap -ge 0) { $c.fromlap = $FromLap }
if ($Record) { $c.record = $true }; if ($ScrollResults) { $c.scroll = $true }; if ($CarefulCpus) { $c.careful = $true }; if ($Chaos) { $c.chaos = $Chaos }
if ($RaceNumber) { $c.number = $RaceNumber }; if ($Camera) { $c.camera = $Camera }; if ($Looks) { $c.looks = $Looks }
if ($CameraFrom -ge 0) { $c.camerafrom = $CameraFrom }; if ($CameraStay -ge 0) { $c.camerastay = $CameraStay }; if ($CameraBack) { $c.cameraback = $CameraBack }
if ($OwnLook) { $c.ownlook = $OwnLook }; if ($ItemOdds) { $c.itemodds = $ItemOdds }; if ($EndAfterFirst -ge 0) { $c.endafter = $EndAfterFirst }

# 'size:50,cc:400' as a table; only what is not normal.
function Read-Chaos([string]$text) {
    $t = @{}
    foreach ($one in ($text -split ',' | Where-Object { $_.Trim() })) {
        $name, $number = $one.Trim() -split ':', 2; $n = 0
        $o = $options | Where-Object { $_[0] -eq $name } | Select-Object -First 1
        if (!$o) { throw "No chaos option '$name'. Start-Race.cmd -List shows them all." }
        if (![int]::TryParse("$number", [ref]$n) -or $n -lt $o[1] -or $n -gt $o[2]) { throw "Chaos option ${name}: a number from $($o[1]) to $($o[2])." }
        if ($n -ne $o[3]) { $t[$o[0]] = $n }
    }
    $t
}
function Get-Options {
    if (!$AnyVehicle -and $c.vehicle % 3 -ne $weights[$c.character]) {
        throw "$($characters[$c.character]) is $($classes[$weights[$c.character]]) and cannot drive the $($vehicleNames[$c.vehicle]) ($($classes[$c.vehicle % 3]))."
    }
    if ($c.racers -lt 1 -or $c.racers -gt 10240) { throw 'Racers: 1 to 10240.' }
    if ($c.laps -lt 1 -or $c.laps -gt 99) { throw 'Laps: 1 to 99.' }
    $place = switch ("$($c.start)") { 'last' { [int]$c.racers } 'first' { 1 } default { $n = 0; if (![int]::TryParse("$($c.start)", [ref]$n)) { throw "Start: a place, 'first' or 'last'." }; $n } }
    if ($place -lt 1 -or $place -gt $c.racers) { throw "Start: 1 to $($c.racers)." }
    $o = @('--race-studio', ('--race=0x{0:X2}' -f [int]$c.track), "--race-players=$($c.racers)", "--race-laps=$($c.laps)",
           "--race-roster=$(if ($c.rivals -eq 'standard') { 'standard' } else { 'varied' })", "--race-player=0:$($c.character):$($c.vehicle)", "--race-start=$place")
    if ($c.driver -eq 'computer') { $o += '--race-cpu' }
    if ($c.rivals -notin 'varied', 'standard') {
        $mix = Read-Rivals $c.rivals; $id = { param($n) if ($n -le -2) { ('light', 'medium', 'heavy')[-2 - $n] } elseif ($n -lt 0) { 'any' } else { "$n" } }
        $t = @($mix.kinds | ForEach-Object { "$(if ($_.skin) { Get-Skin $_ } else { & $id $_.character }):$(& $id $_.vehicle):$($_.many)$(if ($_.team -ge 0) { ":$($_.team + 1)" })" }); if ($mix.together) { $t += 'together' }
        $o += "--race-rivals=$($t -join ',')"
        if (@($mix.kinds.team | Select-Object -Unique).Count -gt 1) {
            if ($c.racers -le 12) { throw 'Teams of your own need more than 12 racers.' }
            $o += '--race-teams'
        }
    }
    $gift = $gifts | Where-Object { $_[0] -eq $c.giveme } | Select-Object -First 1
    if (!$gift) { throw "No items '$($c.giveme)' to give. Start-Race.cmd -List shows them all." }
    if ($c.fromlap -lt 0 -or $c.fromlap -gt 99) { throw 'From lap: 0 to 99.' }
    if ($gift.Count -gt 2) { $o += '--race-help=' + (($gift[2..($gift.Count - 1)] | ForEach-Object { "$($c.fromlap):$_" }) -join ',') }
    [void](Read-Chaos $c.chaos)
    if ($c.chaos) { $o += "--chaos=$($c.chaos -replace '\s')" }
    if ($c.number -and "$($c.number)" -ne 'random' -and ("$($c.number)" -notmatch '^\d{1,6}$' -or [int]$c.number -lt 1)) { throw 'Race number: random, or 1 to 999999.' }
    if ($c.number) { $o += "--race-number=$($c.number)" }
    if ($c.record) { $o += '--race-record' }
    if ($c.scroll) { $o += '--race-results=scroll' }
    if ($c.careful) { $o += '--race-careful-cpus' }
    if ($c.itemodds) { $o += "--item-odds=$($c.itemodds -replace '\s')" }
    if ([int]$c.endafter -ge 0) { $o += "--race-end-after-first=$($c.endafter)" }
    if ($c.camera -ne 'you') {
        $o += "--race-camera=$($c.camera)"
        if ([int]$c.camerafrom -gt 0) { $o += "--race-camera-from=$($c.camerafrom)" }
        if ([int]$c.camerastay -ne 8) { $o += "--race-camera-stay=$($c.camerastay)" }
        if ($c.cameraback) {
            if ("$($c.cameraback)" -notmatch '^\s*(\d+)\s*:\s*(\d+)\s*$' -or [int]$Matches[1] -lt 1 -or [int]$Matches[1] -gt 600 -or [int]$Matches[2] -lt 1 -or [int]$Matches[2] -gt 60) { throw "Back to you: every so many seconds (1 to 600), for so many (1 to 60), such as 20:5." }
            $o += "--race-camera-own=$($Matches[1]):$($Matches[2])"
        }
    }
    if ($c.looks -ne 'usual') { $o += "--race-skins=$(if ($c.looks -eq 'everybody') { 'cx:all' } else { $c.looks })" }
    if ($c.ownlook) {
        $own = "$($c.ownlook)".Trim().ToLowerInvariant()
        if ($own -notmatch '^([a-z]{2,3})-\d{1,3}$') { throw "Your look: the character and number of a file in the folder, such as fk-23." }
        $who = [array]::IndexOf($short, $Matches[1])
        if ($who -lt 0) { throw "Your look: no character '$($Matches[1])'. They are: $($short -join ' ')." }
        if ($who -ne $c.character) { throw "$own is a look of $($characters[$who]): pick $($characters[$who]) as your character." }
        $o += "--race-own-skin=$own"
        if ($c.looks -eq 'usual') { $o += '--race-skins=cx:1' }  # the folder is only read when somebody wears something from it
    }
    if ($AnyVehicle) { $o = @('--race-any-vehicle') + $o }  # before the vehicles it is for
    $o
}
function Get-Command-Line {
    $t = "Start-Race.cmd -Track `"$($tracks[$c.track])`" -Character `"$($characters[$c.character])`" -Vehicle `"$($vehicles[$c.vehicle])`" -Racers $($c.racers) -Laps $($c.laps) -Start $($c.start) -Driver $($c.driver) -Rivals `"$($c.rivals)`""
    if ($AnyVehicle) { $t += ' -AnyVehicle' }
    if ($c.itemodds) { $t += " -ItemOdds `"$($c.itemodds)`"" }
    if ([int]$c.endafter -ge 0) { $t += " -EndAfterFirst $($c.endafter)" }
    if ($c.giveme -ne 'none') { $t += " -GiveMe $($c.giveme) -FromLap $($c.fromlap)" }
    if ($c.chaos) { $t += " -Chaos `"$($c.chaos)`"" }; if ($c.number) { $t += " -RaceNumber $($c.number)" }; if ($c.record) { $t += ' -Record' }; if ($c.scroll) { $t += ' -ScrollResults' }; if ($c.careful) { $t += ' -CarefulCpus' }
    if ($c.camera -ne 'you') {
        $t += " -Camera $($c.camera)"; if ([int]$c.camerafrom -gt 0) { $t += " -CameraFrom $($c.camerafrom)" }; if ([int]$c.camerastay -ne 8) { $t += " -CameraStay $($c.camerastay)" }
        if ($c.cameraback) { $t += " -CameraBack $($c.cameraback)" }
    }
    if ($c.ownlook) { $t += " -OwnLook $($c.ownlook)" }
    if ($c.looks -ne 'usual') { $t += " -Looks $($c.looks)" }; $t
}
# What the game file does not know of these options: it is older than this window (files updated, not built again). It would end with
# "Unknown command-line option ...; the game runtime only accepts --race[=<course id>], ...".
function Get-Unknown([string[]]$o) {
    try { $text = [IO.File]::ReadAllText($Game, [Text.Encoding]::GetEncoding(28591)) } catch { return }
    foreach ($one in $o) {
        $name, $value = $one -split '=', 2; $names = @($name)
        if ($name -eq '--chaos') { $names += @($value -split ',' | ForEach-Object { ($_ -split ':')[0] }) }
        if ($name -eq '--race-rivals' -and $value -match '[a-z]-\d') { $names += "a skin by its files' name" }  # in the game's own list of what goes there
        $names | Where-Object { $text.IndexOf($_, [StringComparison]::Ordinal) -lt 0 }
    }
}
$older = "The game is older than this window. Run Install-MKW100.cmd again to rebuild it (your settings and saves stay)."
function Start-Game {
    $o = Get-Options
    if ($unknown = @(Get-Unknown $o)) {
        $say = "$older`n`nIt does not know: $($unknown -join ', ')"
        if (!$window) { Write-Host $say; exit 1 }
        if ([Windows.Forms.MessageBox]::Show("$say`n`nStart anyway?", 'MKW100', 'YesNo', 'Warning') -ne 'Yes') { return $false }
    }
    if (!$window -and $c.rivals -notin 'varied', 'standard') { Get-SkinTrouble (Read-Rivals $c.rivals) | ForEach-Object { Write-Host $_ } }
    if ($ShowCommand) { Write-Host "$(Split-Path -Leaf $Game) $($o -join ' ')"; return $true }
    if ((Test-Path (Split-Path -Parent $memory))) { $c | ConvertTo-Json | Set-Content $memory -Encoding utf8 }
    [void](Start-Process $Game -WorkingDirectory $stage -ArgumentList $o)
    $true
}
if (!$window) {
    if ($Save) { [void](Get-Options); Save-Setup $Save; Write-Host "Saved. Start-Race.cmd -Setup `"$Save`" starts it."; exit 0 }
    if ($Surprise) { Write-Host (Get-Command-Line) }
    [void](Start-Game); exit 0
}

Add-Type -AssemblyName System.Windows.Forms, System.Drawing
[Windows.Forms.Application]::EnableVisualStyles()
$f = New-Object Windows.Forms.Form -Property @{ Text = 'MKW100: start a race'; ClientSize = '920,780'; StartPosition = 'CenterScreen'; Font = (New-Object Drawing.Font 'Segoe UI', 10) }
# The choices scroll and the buttons stay below them: on a small screen, or with Windows' scaling at 125 % or more, the whole window does not fit.
$bar = New-Object Windows.Forms.Panel -Property @{ Dock = 'Bottom'; Height = 56 }
$body = New-Object Windows.Forms.Panel -Property @{ Dock = 'Fill'; AutoScroll = $true }
$f.Controls.AddRange(@($body, $bar))
# The mouse wheel moves the page, never the number or list under the pointer.
$wheel = { param($from, $e) $e.Handled = $true; $body.AutoScrollPosition = New-Object Drawing.Point 0, (-$body.AutoScrollPosition.Y - $e.Delta) }
$backs = '', '20:5', '30:10', '60:10'
$script:y = 16; $script:x = 16; $script:step = 36; $script:wide = 300; $script:gap = 134
function Add-Row([string]$label, $control) {
    $body.Controls.Add((New-Object Windows.Forms.Label -Property @{ Text = $label; Location = "$script:x,$($script:y + 4)"; Size = "$($script:gap - 4),24" }))
    $control.Location = "$($script:x + $script:gap),$script:y"; $control.Width = $script:wide; $body.Controls.Add($control); $script:y += $script:step
    if ($control -isnot [Windows.Forms.CheckBox]) { $control.add_MouseWheel($wheel) }; $control
}
function New-List([string[]]$names) { $b = New-Object Windows.Forms.ComboBox -Property @{ DropDownStyle = 'DropDownList'; MaxDropDownItems = 16 }; [void]$b.Items.AddRange($names); $b }
$ends = @(@{ Name = 'As usual'; n = -1 }, @{ Name = 'When the first is over the line'; n = 0 }, @{ Name = '10 seconds after the first'; n = 10 }, @{ Name = '30 seconds after the first'; n = 30 }) | ForEach-Object { [pscustomobject]$_ }
$bSetup = Add-Row 'Setup' (New-Object Windows.Forms.ComboBox)                                  # pick one, or type a name to save
$bSetup.Width = 152
$keep = New-Object Windows.Forms.Button -Property @{ Text = 'Save'; Location = '308,15'; Size = '66,27' }
$drop = New-Object Windows.Forms.Button -Property @{ Text = 'Delete'; Location = '378,15'; Size = '72,27' }
$body.Controls.AddRange(@($keep, $drop))
$bTrack = Add-Row 'Track' (New-List $tracks)
$bCharacter = Add-Row 'Character' (New-List $characters)
$bVehicle = Add-Row 'Vehicle' (New-List @())
$bRacers = Add-Row 'Racers' (New-Object Windows.Forms.NumericUpDown -Property @{ Minimum = 1; Maximum = 10240; ThousandsSeparator = $true })
$bLaps = Add-Row 'Laps' (New-Object Windows.Forms.NumericUpDown -Property @{ Minimum = 1; Maximum = 99 })
$bStart = Add-Row 'You start' (New-Object Windows.Forms.ComboBox)
[void]$bStart.Items.AddRange(@('last', 'first'))                                                # or any place, typed in
$bDriver = Add-Row 'Who drives' (New-List 'You', 'The computer (you watch)')
$bRivals = Add-Row 'Other racers' (New-List 'All characters and vehicles', 'The standard twelve', 'Those you choose'); $bRivals.Width = 214
$choose = New-Object Windows.Forms.Button -Property @{ Text = 'Choose'; Location = "368,$($script:y - $script:step - 1)"; Size = '82,27' }
$body.Controls.Add($choose); $script:mix = ''
$bLooks = Add-Row 'Their looks' (New-List ($looksOf | ForEach-Object { $_[1] }))
$bCamera = Add-Row 'Camera' (New-List ($cameras | ForEach-Object { $_[1] }))
$bFrom = Add-Row '... from second' (New-Object Windows.Forms.NumericUpDown -Property @{ Minimum = 0; Maximum = 60 })       # your own view before that
$bBack = Add-Row '... back to you' (New-List 'Never', 'Every 20 seconds, for 5', 'Every 30 seconds, for 10', 'Every 60 seconds, for 10')
$bOwn = Add-Row 'Your look' (New-Object Windows.Forms.TextBox)
$bGift = Add-Row 'Give me' (New-List ($gifts | ForEach-Object { $_[1] }))
$bFromLap = Add-Row '... from lap' (New-Object Windows.Forms.NumericUpDown -Property @{ Minimum = 0; Maximum = 99 })
$bOdds = Add-Row 'Item odds' (New-Object Windows.Forms.TextBox)
$bEnd = Add-Row 'Race ends' (New-List $ends.Name)
$bRandom = Add-Row '' (New-Object Windows.Forms.CheckBox -Property @{ Text = 'A different race every time' })
$script:y -= 8; $bRecord = Add-Row '' (New-Object Windows.Forms.CheckBox -Property @{ Text = 'Record the race as a video' })
$script:y -= 8; $bScroll = Add-Row '' (New-Object Windows.Forms.CheckBox -Property @{ Text = 'Results roll up to the winner' })
$script:y -= 8; $bCareful = Add-Row '' (New-Object Windows.Forms.CheckBox -Property @{ Text = 'Computer racers fall off and get stuck less' })
$note = New-Object Windows.Forms.Label -Property @{ Location = "16,$script:y"; Size = '438,110'; ForeColor = 'DimGray'; Font = (New-Object Drawing.Font 'Segoe UI', 9) }
$body.Controls.Add($note)
$script:x = 486; $script:y = 14; $script:step = 25; $script:wide = 210; $script:gap = 206
$bChaos = @{}
foreach ($o in $options) {
    $bChaos[$o[0]] = if ($o.Count -gt 5) { Add-Row $o[4] (New-List $o[5]) }
        elseif ($o[1] -eq 0 -and $o[2] -eq 1) { Add-Row $o[4] (New-Object Windows.Forms.CheckBox) }
        else { Add-Row $o[4] (New-Object Windows.Forms.NumericUpDown -Property @{ Minimum = $o[1]; Maximum = $o[2]; Increment = [Math]::Max(1, [int]($o[3] / 10)) }) }
}
$bChaos['cc'].Increment = 50
function Set-Chaos($table) {
    foreach ($o in $options) {
        $n = if ($table.ContainsKey($o[0])) { $table[$o[0]] } else { $o[3] }; $b = $bChaos[$o[0]]
        if ($b -is [Windows.Forms.ComboBox]) { $b.SelectedIndex = $n - $o[1] } elseif ($b -is [Windows.Forms.CheckBox]) { $b.Checked = $n -eq 1 } else { $b.Value = $n }
    }
}
$go = New-Object Windows.Forms.Button -Property @{ Text = 'Start'; Location = '782,10'; Size = '120,34' }
$copy = New-Object Windows.Forms.Button -Property @{ Text = 'Copy as command'; Location = '16,10'; Size = '150,34' }
$calm = New-Object Windows.Forms.Button -Property @{ Text = 'No chaos'; Location = '486,10'; Size = '120,34' }
$dice = New-Object Windows.Forms.Button -Property @{ Text = 'Surprise me'; Location = '614,10'; Size = '120,34' }
$stuff = New-Object Windows.Forms.Button -Property @{ Text = 'My Stuff folder'; Location = '174,10'; Size = '150,34' }
$bar.Controls.AddRange(@($go, $copy, $calm, $dice, $stuff)); $f.AcceptButton = $go
$screen = [Windows.Forms.Screen]::PrimaryScreen.WorkingArea.Height; if ($env:MKW100_STUDIO_SCREEN) { $screen = [int]$env:MKW100_STUDIO_SCREEN }  # tests: a smaller screen
$frame = $f.Height - $f.ClientSize.Height; $f.MinimumSize = New-Object Drawing.Size $f.Width, 360
if ($f.Height -gt $screen) { $f.ClientSize = New-Object Drawing.Size (920 + [Windows.Forms.SystemInformation]::VerticalScrollBarWidth), ($screen - $frame) }

function Set-Vehicles([int]$pick) {
    $w = $weights[$bCharacter.SelectedIndex]; $script:shown = @(0..35 | Where-Object { $_ % 3 -eq $w })
    $bVehicle.Items.Clear(); $script:shown | ForEach-Object { [void]$bVehicle.Items.Add($vehicleNames[$_]) }
    $at = [array]::IndexOf($script:shown, $pick); $bVehicle.SelectedIndex = [Math]::Max($at, 0)
}
# Whether the game finds that folder of looks: next to its own, or named in its settings.
function Test-Looks([string]$which) {
    $name = @{ rr = 'play-rr'; cx = 'play-rr-cx' }[$which]; $key = @{ rr = 'skins_retro_rewind'; cx = 'skins_character_expansion' }[$which]
    foreach ($folder in (Get-ChildItem (Split-Path -Parent $stage) -Directory -Filter "$name*")) {
        foreach ($in in 'RetroRewind6\Character', 'Character') { if (Test-Path (Join-Path $folder.FullName $in)) { return $true } }
    }
    foreach ($file in 'Config.toml', 'UserData\Config.toml') { if ((Test-Path (Join-Path $stage $file)) -and (Select-String -Path (Join-Path $stage $file) -Pattern "^\s*$key\s*=" -Quiet)) { return $true } }
    $false
}
function Set-Note {
    $n = [int]$bRacers.Value; $lines = @()
    if ($n -gt 4096) { $lines += 'More than 4096 racers: a race takes hours on most PCs and needs a lot of memory. A recorded video still runs at full speed.' }
    elseif ($n -gt 255) { $lines += 'More than 255 racers: the race runs in slow motion on most PCs. A recorded video still runs at full speed.' }
    if ($bRivals.SelectedIndex -eq 2 -and $script:mix -and $n -gt 1) { $lines += "Against you: $(Count-Rivals (Read-Rivals $script:mix) ($n - 1))."; $c.looks = $looksOf[$bLooks.SelectedIndex][0]; $lines += @(Get-SkinTrouble (Read-Rivals $script:mix)) }
    if ($bChaos['knockout_lap'].Checked -and $n -gt 1) {  # as Knockout::PlanLaps
        $out = [int]$bChaos['knockout_lap_racers'].Value
        if ($out) { $out = [Math]::Max($out, [int][Math]::Ceiling(($n - 1) / 99)); $lines += "Lap KO: $out out after each lap, $([int][Math]::Ceiling(($n - 1) / $out)) laps whatever Laps says." }
        else { $l = [Math]::Min([int]$bLaps.Value, $n - 1); $lines += "Lap KO: about $([int][Math]::Ceiling(($n - 1) / $l)) out after each of $l laps. More laps: fewer at a time." }
    }
    if ($every = [int]$bChaos['knockout'].Value) {
        $out = [int]$bChaos['knockout_racers'].Value; if (!$out) { $out = [int][Math]::Ceiling($n / 10) }
        $time = $every * [int][Math]::Ceiling([Math]::Max($n - 1, 1) / $out); $laps = [int][Math]::Ceiling($time / 25)
        $lines += "The knockout has a winner after $([int][Math]::Floor($time / 60)):$('{0:00}' -f ($time % 60)). Set about $([Math]::Min($laps, 99)) laps, so that nobody finishes first."
    }
    if ($bLooks.SelectedIndex -gt 0) {
        $which = $looksOf[$bLooks.SelectedIndex][0]; $everybody = $which -eq 'everybody'; if ($everybody) { $which = 'cx' }; $called = @{ rr = 'Retro Rewind'; cx = 'Character Expansion' }[$which]
        if (!(Test-Looks $which)) { $lines += "No $called folder next to the game: the racers keep their usual looks." }
        elseif ($n -gt 256 -and !$everybody) { $lines += 'Up to 255 racers get such a look, the others stay as usual.' }
    }
    $note.Text = $lines -join "`n"
}
function Read-Window {
    $c.track = $bTrack.SelectedIndex; $c.character = $bCharacter.SelectedIndex; $c.vehicle = $script:shown[$bVehicle.SelectedIndex]
    $c.racers = [int]$bRacers.Value; $c.laps = [int]$bLaps.Value; $c.start = $bStart.Text.Trim().ToLowerInvariant()
    $c.driver = ('you', 'computer')[$bDriver.SelectedIndex]; $c.rivals = ('varied', 'standard', $script:mix)[$bRivals.SelectedIndex]
    if ($bRandom.Checked) { if (!$c.number) { $c.number = 'random' } } else { $c.number = '' }; $c.record = $bRecord.Checked; $c.scroll = $bScroll.Checked; $c.careful = $bCareful.Checked; $c.giveme = $gifts[$bGift.SelectedIndex][0]; $c.fromlap = [int]$bFromLap.Value
    $c.camera = $cameras[$bCamera.SelectedIndex][0]; $c.looks = $looksOf[$bLooks.SelectedIndex][0]
    $c.camerafrom = [int]$bFrom.Value; $c.ownlook = $bOwn.Text.Trim(); $c.itemodds = $bOdds.Text.Trim()
    if ($bBack.SelectedIndex -ge 0) { $c.cameraback = $backs[$bBack.SelectedIndex] }; if ($bEnd.SelectedIndex -ge 0) { $c.endafter = $ends[$bEnd.SelectedIndex].n }
    $c.chaos = ($options | ForEach-Object {
        $b = $bChaos[$_[0]]; $n = if ($b -is [Windows.Forms.ComboBox]) { $b.SelectedIndex + $_[1] } elseif ($b -is [Windows.Forms.CheckBox]) { [int]$b.Checked } else { [int]$b.Value }
        if ($n -ne $_[3]) { "$($_[0]):$n" }
    }) -join ','
}
function Show-Choices {
    $at = { param($list, $value) [Math]::Max([array]::IndexOf(@($list | ForEach-Object { $_[0] }), "$value"), 0) }
    $bTrack.SelectedIndex = $c.track; $bCharacter.SelectedIndex = $c.character; Set-Vehicles $c.vehicle
    $bRacers.Value = [Math]::Min([Math]::Max([int]$c.racers, 1), 10240); $bLaps.Value = [Math]::Min([Math]::Max([int]$c.laps, 1), 99); $bStart.Text = "$($c.start)"
    $bDriver.SelectedIndex = [int]($c.driver -eq 'computer'); if ($c.rivals -in 'varied', 'standard') { $bRivals.SelectedIndex = [int]($c.rivals -eq 'standard') } else { $script:mix = "$($c.rivals)"; $bRivals.SelectedIndex = 2 }; $bRandom.Checked = [bool]$c.number; $bRecord.Checked = $c.record; $bScroll.Checked = $c.scroll; $bCareful.Checked = [bool]$c.careful
    $bGift.SelectedIndex = & $at $gifts $c.giveme; $bFromLap.Value = [Math]::Min([Math]::Max([int]$c.fromlap, 0), 99)
    $bCamera.SelectedIndex = & $at $cameras $c.camera; $bLooks.SelectedIndex = & $at $looksOf $c.looks
    $bFrom.Value = [Math]::Min([Math]::Max([int]$c.camerafrom, 0), 60); $bOwn.Text = "$($c.ownlook)"; $bOdds.Text = "$($c.itemodds)"
    $bBack.SelectedIndex = [array]::IndexOf($backs, "$($c.cameraback)"); $bEnd.SelectedIndex = [array]::IndexOf(@($ends.n), [int]$c.endafter)  # -1: another one, from the command line, stays
    try { Set-Chaos (Read-Chaos $c.chaos) } catch { Set-Chaos @{} }
    Set-Note
}
# Who the other racers are: up to eight kinds, each with how many, a character and a vehicle.
function Get-Picked($list) { if ($list.SelectedIndex -gt $characters.Count) { $characters.Count - 1 - $list.SelectedIndex } else { $list.SelectedIndex - 1 } }  # -1: any, -2 to -4: any of a weight
function New-RivalsWindow {
    $w = New-Object Windows.Forms.Form -Property @{ Text = 'The other racers'; ClientSize = '760,392'; FormBorderStyle = 'FixedDialog'; MaximizeBox = $false; MinimizeBox = $false; StartPosition = 'CenterParent'; Font = $f.Font }
    $w.Controls.Add((New-Object Windows.Forms.Label -Property @{ Location = '16,6'; Size = '728,50'; Text = 'How many of each. They fill the whole field: 1 and 1 is half and half. Same colour, same team (more than 12 racers). You are in the team with your character, else in the first. The looks are the skins in your Retro Rewind or Character Expansion folder.' }))
    $mix = try { Read-Rivals $script:mix } catch { [pscustomobject]@{ kinds = @([pscustomobject]@{ many = 1; character = 3; vehicle = 23; team = -1; skin = 0 }, [pscustomobject]@{ many = 1; character = 11; vehicle = 26; team = -1; skin = 0 }); together = $false } }
    $there = Get-Skins
    $rows = foreach ($i in 0..([Math]::Max(8, $mix.kinds.Count) - 1)) {
        $y = 60 + 32 * $i; $kind = if ($i -lt $mix.kinds.Count) { $mix.kinds[$i] } else { [pscustomobject]@{ many = 0; character = -1; vehicle = -1; team = -1; skin = 0 } }
        $many = New-Object Windows.Forms.NumericUpDown -Property @{ Minimum = 0; Maximum = 10240; Location = "16,$y"; Width = 80; Value = $kind.many }
        $who = New-List (@('Any character') + $characters + @('Any light one', 'Any medium one', 'Any heavy one')); $who.Location = "106,$y"; $who.Width = 190; $who.SelectedIndex = $(if ($kind.character -le -2) { $characters.Count - 1 - $kind.character } else { $kind.character + 1 })
        $what = New-List @(); $what.Location = "306,$y"; $what.Width = 226; $what.DropDownWidth = 318
        $look = New-List @(); $look.Location = "542,$y"; $look.Width = 82; $look.Enabled = $there.Count -gt 0 -or $kind.skin
        $side = New-List (@('No team') + $teamColours); $side.Location = "634,$y"; $side.Width = 110; $side.SelectedIndex = $kind.team + 1
        $row = [pscustomobject]@{ many = $many; who = $who; what = $what; side = $side; look = $look; there = $there; ids = @(); busy = $false }
        $fill = {
            param($r, [int]$pick, [string]$skin) $who = Get-Picked $r.who; $size = Get-Weight $who
            $names = @(if ($who -ge 0) { $r.there.Keys | Where-Object { $_ -like "$($short[$who])-*" } | Sort-Object { [int]($_ -split '-')[1] } })
            if ($skin -and $names -notcontains $skin) { $names += $skin }  # one that is not in the folder now stays as it is
            $r.busy = $true
            $r.look.Items.Clear(); [void]$r.look.Items.Add('Usual'); foreach ($one in $names) { [void]$r.look.Items.Add($one) }
            $r.look.SelectedIndex = [Math]::Max($r.look.Items.IndexOf($skin), 0)
            $drives = @(if ($skin -and $r.there.ContainsKey($skin)) { $r.there[$skin] })  # @(): one vehicle is a list too
            $r.ids = @(-1) + @(0..35 | Where-Object { ($size -lt 0 -or $_ % 3 -eq $size) -and (!$drives.Count -or $drives -contains $_) }); $r.what.Items.Clear()
            foreach ($id in $r.ids) { [void]$r.what.Items.Add($(if ($id -lt 0) { 'Any vehicle' } else { $vehicleNames[$id] })) }
            $r.what.SelectedIndex = [Math]::Max([array]::IndexOf($r.ids, $pick), 0)
            $r.busy = $false
        }
        & $fill $row $kind.vehicle "$(Get-Skin $kind)"
        $who.Tag = $look.Tag = @{ row = $row; fill = $fill }
        $look.add_SelectedIndexChanged({ $t = $this.Tag; if (!$t.row.busy) { & $t.fill $t.row $t.row.ids[$t.row.what.SelectedIndex] $(if ($this.SelectedIndex -gt 0) { "$($this.SelectedItem)" }) } })
        $who.add_SelectedIndexChanged({ $t = $this.Tag; & $t.fill $t.row $t.row.ids[$t.row.what.SelectedIndex] ''; if ($t.row.many.Value -eq 0) { $t.row.many.Value = 1 } })
        $w.Controls.AddRange(@($many, $who, $what, $look, $side)); $row
    }
    $y = 60 + 32 * @($rows).Count + 6
    $block = New-Object Windows.Forms.CheckBox -Property @{ Text = 'Each kind starts together, the first in front'; Location = "16,$y"; Size = '380,28'; Checked = $mix.together }
    $ok = New-Object Windows.Forms.Button -Property @{ Text = 'OK'; Location = "544,$y"; Size = '96,30'; DialogResult = 'OK' }
    $no = New-Object Windows.Forms.Button -Property @{ Text = 'Cancel'; Location = "648,$y"; Size = '96,30'; DialogResult = 'Cancel' }
    $w.Controls.AddRange(@($block, $ok, $no)); $w.AcceptButton = $ok; $w.CancelButton = $no; $w.ClientSize = "760,$($y + 44)"
    [pscustomobject]@{ form = $w; rows = @($rows); block = $block }
}
function Read-RivalsWindow($w) {
    $kinds = @($w.rows | Where-Object { $_.many.Value -gt 0 } | ForEach-Object { [pscustomobject]@{ many = [int]$_.many.Value; character = Get-Picked $_.who; vehicle = $_.ids[$_.what.SelectedIndex]; team = $_.side.SelectedIndex - 1; skin = $(if ($_.look.SelectedIndex -gt 0) { [int]("$($_.look.SelectedItem)" -split '-')[1] } else { 0 }) } })
    if (@($kinds | Where-Object { $_.team -ge 0 }).Count) { foreach ($k in $kinds) { if ($k.team -lt 0) { $k.team = @(@($teamOrder | Where-Object { @($kinds.team) -notcontains $_ }) + 0)[0] } } }
    if ($kinds.Count) { Write-Rivals ([pscustomobject]@{ kinds = $kinds; together = $w.block.Checked }) }
}
function Select-Rivals {
    $c.looks = $looksOf[$bLooks.SelectedIndex][0]  # the skins of the folder chosen now
    $w = New-RivalsWindow
    if ($w.form.ShowDialog($f) -eq 'OK' -and ($t = Read-RivalsWindow $w)) { $script:mix = $t }
    $w.form.Dispose(); $bRivals.SelectedIndex = if ($script:mix) { 2 } else { 0 }; Set-Note
}
function Show-Setups { $bSetup.Items.Clear(); try { foreach ($name in @((Read-Setups).Keys)) { [void]$bSetup.Items.Add($name) } } catch {} }
function Show-Error { [void][Windows.Forms.MessageBox]::Show($_.Exception.Message, 'MKW100') }
Show-Choices; Show-Setups
$bCharacter.add_SelectedIndexChanged({ Set-Vehicles $script:shown[$bVehicle.SelectedIndex] })
$bRacers.add_ValueChanged({ Set-Note }); $bLooks.add_SelectedIndexChanged({ Set-Note })
$bChaos['knockout'].add_ValueChanged({ Set-Note }); $bChaos['knockout_racers'].add_ValueChanged({ Set-Note }); $bChaos['knockout_lap'].add_CheckedChanged({ Set-Note }); $bChaos['knockout_lap_racers'].add_ValueChanged({ Set-Note })
$choose.add_Click({ Select-Rivals })
$bRivals.add_SelectionChangeCommitted({ if ($bRivals.SelectedIndex -eq 2 -and !$script:mix) { Select-Rivals } else { Set-Note } })
$calm.add_Click({ Set-Chaos @{} })
$dice.add_Click({ Read-Window; Set-Surprise; Show-Choices })
$bSetup.add_SelectionChangeCommitted({ try { Use-Setup "$($bSetup.SelectedItem)"; Show-Choices } catch { Show-Error } })
$keep.add_Click({
    $name = $bSetup.Text.Trim()
    if (!$name) { $note.Text = 'Type a name for the setup first.'; return }
    Read-Window; try { [void](Get-Options); Save-Setup $name; Show-Setups; $bSetup.Text = $name; $note.Text = "Saved as '$name'." } catch { Show-Error }
})
$drop.add_Click({
    $name = $bSetup.Text.Trim(); try { $t = Read-Setups; if ($t.Contains($name)) { $t.Remove($name); Write-Setups $t; Show-Setups; $bSetup.Text = ''; $note.Text = "Deleted '$name'." } } catch { Show-Error }
})
$stuff.add_Click({  # files that replace the game's: tracks, textures, music (runtime/src/hle/my_stuff.cpp)
    $folder = Join-Path $stage 'MyStuff'; [void](New-Item -ItemType Directory -Force $folder)
    $many = @(Get-ChildItem $folder -Recurse -File).Count
    $note.Text = "My Stuff: $many files. Put tracks (.szs), textures or music there with the names of the game's own files."
    [void](Start-Process explorer.exe "`"$folder`"")
})
$go.add_Click({ Read-Window; try { if (Start-Game) { $f.Close() } } catch { [void][Windows.Forms.MessageBox]::Show($_.Exception.Message, 'MKW100') } })
$copy.add_Click({ Read-Window; try { [void](Get-Options); [Windows.Forms.Clipboard]::SetText((Get-Command-Line)); $note.Text = 'Copied. Paste it into a command window in the MKW100 folder.' } catch { [void][Windows.Forms.MessageBox]::Show($_.Exception.Message, 'MKW100') } })
if ($env:MKW100_STUDIO_RIVALS) {  # tests: the same for the window of the other racers, and what it reads back
    $w = New-RivalsWindow; $r = $w.form; $r.StartPosition = 'Manual'; $r.Location = '-3000,-3000'; $r.Show(); $b = New-Object Drawing.Bitmap $r.Width, $r.Height
    $r.DrawToBitmap($b, (New-Object Drawing.Rectangle 0, 0, $r.Width, $r.Height)); $b.Save($env:MKW100_STUDIO_RIVALS); Write-Host (Read-RivalsWindow $w); $r.Close()
}
if ($env:MKW100_STUDIO_PICTURE) {  # tests: a picture of the window instead of the window
    $f.StartPosition = 'Manual'; $f.Location = '-3000,-3000'; $f.Show(); $b = New-Object Drawing.Bitmap $f.Width, $f.Height; $f.DrawToBitmap($b, (New-Object Drawing.Rectangle 0, 0, $f.Width, $f.Height)); $b.Save($env:MKW100_STUDIO_PICTURE); $f.Close(); exit 0
}
[void]$f.ShowDialog()
