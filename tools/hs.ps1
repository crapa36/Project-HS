[CmdletBinding(PositionalBinding = $false, SupportsShouldProcess = $true)]
param(
    [Parameter(Position = 0)][string]$Command = 'help',
    [Parameter(ValueFromRemainingArguments = $true)][string[]]$Arguments = @(),
    [switch]$Release,
    [switch]$Core,
    [string[]]$Test = @(),
    [string[]]$View = @(),
    [string]$At,
    [string]$Look = '180,20',
    [double]$Dist = 12,
    [int]$Tick = 90,
    [string]$Resolution = '1672x941',
    [string]$Preset = 'ultra',
    [string]$Crop,
    [double]$Captures = 14,
    [switch]$Intermediates,
    [string]$Spec,
    [string]$Plan,
    [string]$Label,
    [int]$Count = 12,
    [double]$Interval,
    [string[]]$Game = @()
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
# DirectXTex CompileShaders.cmd cannot find its tools while this is set (Git Bash sets it).
Remove-Item Env:NoDefaultCurrentDirectoryInExePath -ErrorAction SilentlyContinue
$repoRoot = Split-Path $PSScriptRoot -Parent
$buildRoot = Join-Path $repoRoot 'Build'
$debugRoot = Join-Path $buildRoot 'msvc-debug'
$captureRoot = Join-Path $buildRoot 'captures'
# powershell -File passes a,b as one string.
$View = @($View | ForEach-Object { $_ -split ',' } | Where-Object { $_ })
$Game = @($Game | ForEach-Object { $_ -split ' ' } | Where-Object { $_ })

$help = @'
hs <command> [options]          Project HS agent tools. Every game launch adds --mute.
  build [targets] [-Release]    Build Build/msvc-debug (or msvc-release) under the shared build lock.
  verify [-Core] [-Test name]   tools/verify.ps1 (verify or verify-core) under the build lock.
  run [game args]               Launch Build/msvc-debug/ProjectHS.exe --mute <args>.
  capture [label] [-View a,b]   Capture tools/capture_views.json views in one hidden lockstep launch.
          [label] -At x,y,z [-Look yaw,pitch] [-Dist d] [-Tick n] [-View name]   ad-hoc view.
          [label] -Plan views.json      another view list in the capture_views.json format.
          [label] -Plan tools/capture_charged_shot.json -Game "--skill-vfx-capture=3 --skill-vfx-upgrade-mask=0"   a cast in play.
          -> Build/captures/<label>/<view>.png and _sheet.png. Label defaults to a timestamp.
  vfx <effect id|wildcard>... [-Label name] [-Count 12 | -Interval seconds] [-Look yaw,pitch] [-Dist d]
          Asset test room: one launch plays each effect alone and samples its duration, denser at the start.
          -> Build/captures/<label>/<effect>.png, cropped to the pixels the effect changed; full images in frames/.
  compare <labelA> <labelB> [-Crop x,y,w,h]   Side-by-side per common view; no pass/fail.
  events <run>                  Summarize events.ndjson of a run directory or label.
  gpu-state [label] [-View name | -At ...]   --capture-diagnostics readback (~500 MB; hs clean).
  inspect mesh <name>           Header, per-LOD counts and bounds of ContentSource .hsmesh <name>.
  perf -Spec <json> [label]     Pass timings from hs_experiment_optimized (/O2 /MT). Performance-improvement work only.
  clean [-Captures days] [-Intermediates] [-WhatIf]   Delete old captures (default 14 days);
                                -Intermediates also old Build/<tree>/Artifacts runs.
'@

function Fail([string]$Message) { [Console]::Error.WriteLine("hs: $Message"); exit 1 }

function Enter-BuildLock {
    New-Item -ItemType Directory -Force -Path $buildRoot | Out-Null
    $path = Join-Path $buildRoot '.hs-build.lock'
    $waiting = $false
    while ($true) {
        try {
            $stream = [IO.File]::Open($path, 'OpenOrCreate', 'ReadWrite', 'Read')
            $stream.SetLength(0)
            $owner = [Text.Encoding]::UTF8.GetBytes("pid $PID hs $Command $($Arguments -join ' ') since $(Get-Date -Format s)")
            $stream.Write($owner, 0, $owner.Length)
            $stream.Flush()
            if ($waiting) { Write-Host 'hs: build lock acquired' }
            return $stream
        } catch [IO.IOException] {
            if (!$waiting) {
                $holder = ''
                try {
                    $reader = [IO.File]::Open($path, 'Open', 'Read', 'ReadWrite')
                    $holder = ([IO.StreamReader]::new($reader)).ReadToEnd()
                    $reader.Dispose()
                } catch [IO.IOException] { }
                Write-Host "hs: waiting for the build lock held by $holder"
                $waiting = $true
            }
            Start-Sleep -Milliseconds 500
        }
    }
}

function Quote-Native([string]$Value) {
    if ($Value.Contains('"') -or $Value.EndsWith('\')) { Fail "native argument cannot contain quotes or end in a backslash: $Value" }
    '"' + $Value + '"'
}

function Start-Game([string[]]$GameArguments, [string]$ErrorLog) {
    $exe = Join-Path $debugRoot 'ProjectHS.exe'
    if (!(Test-Path -LiteralPath $exe)) { Fail "missing $exe; run hs build ProjectHS" }
    $all = @('--mute') + $GameArguments
    $start = @{ FilePath = $exe; WorkingDirectory = $repoRoot; Wait = $true; PassThru = $true
        ArgumentList = ($all | ForEach-Object { Quote-Native $_ }); NoNewWindow = $true }
    if ($ErrorLog) { $start.RedirectStandardError = $ErrorLog; $start.RedirectStandardOutput = "$ErrorLog.out" }
    (Start-Process @start).ExitCode
}

function Resolve-CaptureLabel([string]$Label) {
    if (!$Label) { $Label = Get-Date -Format 'yyyyMMdd-HHmmss' }
    if ($Label -notmatch '^[A-Za-z0-9_.-]+$') { Fail "label '$Label' must match [A-Za-z0-9_.-]+" }
    $Label
}

function Get-CapturePlan {
    if ($At) {
        $name = if ($View) { $View[0] } else { 'view' }
        return [ordered]@{ ticks = $Tick; views = @([ordered]@{ name = $name; camera = "$Look,$Dist@$At" }) }
    }
    $source = if ($Plan) { $Plan } else { Join-Path $PSScriptRoot 'capture_views.json' }
    $list = Get-Content -LiteralPath $source -Raw | ConvertFrom-Json
    if (!$View) { return $list }
    $views = foreach ($name in $View) {
        $match = @($list.views | Where-Object name -eq $name)
        if (!$match) { Fail "unknown view '$name'; known: $(($list.views | ForEach-Object name) -join ', ')" }
        $match[0]
    }
    [ordered]@{ ticks = $list.ticks; views = @($views) }
}

function Get-CameraArgument($CapturePlan) {
    $first = @($CapturePlan.views)[0]
    $ticks = if ($first.PSObject.Properties['ticks']) { $first.ticks } elseif ($CapturePlan.ticks) { $CapturePlan.ticks } else { 90 }
    @("--preview-camera=$($first.camera)", "--ticks=$ticks")
}

function Initialize-Drawing { Add-Type -AssemblyName System.Drawing }

function Save-Sheet([object[]]$Cells, [int]$Columns, [int]$CellWidth, [string]$Path) {
    $first = [Drawing.Image]::FromFile(@($Cells[0].Images)[0])
    $sourceWidth = if ($Cells[0].Crop) { $Cells[0].Crop.Width } else { $first.Width }
    $sourceHeight = if ($Cells[0].Crop) { $Cells[0].Crop.Height } else { $first.Height }
    $first.Dispose()
    $panes = @($Cells[0].Images).Count
    $imageWidth = [int]($CellWidth / $panes)
    $imageHeight = [int]($imageWidth * $sourceHeight / $sourceWidth)
    $titleHeight = 22
    $rows = [Math]::Ceiling($Cells.Count / $Columns)
    $sheet = [Drawing.Bitmap]::new($Columns * $CellWidth, $rows * ($imageHeight + $titleHeight))
    $graphics = [Drawing.Graphics]::FromImage($sheet)
    $graphics.Clear([Drawing.Color]::Black)
    $graphics.InterpolationMode = 'HighQualityBicubic'
    $font = [Drawing.Font]::new('Consolas', 11)
    for ($index = 0; $index -lt $Cells.Count; ++$index) {
        $cell = $Cells[$index]
        $x = ($index % $Columns) * $CellWidth
        $y = [Math]::Floor($index / $Columns) * ($imageHeight + $titleHeight)
        $graphics.DrawString($cell.Title, $font, [Drawing.Brushes]::White, $x + 4, $y + 3)
        $pane = 0
        foreach ($imagePath in @($cell.Images)) {
            $image = [Drawing.Image]::FromFile($imagePath)
            $source = if ($cell.Crop) { $cell.Crop } else { [Drawing.Rectangle]::new(0, 0, $image.Width, $image.Height) }
            $target = [Drawing.Rectangle]::new($x + $pane * $imageWidth, $y + $titleHeight, $imageWidth, $imageHeight)
            $graphics.DrawImage($image, $target, $source, [Drawing.GraphicsUnit]::Pixel)
            $image.Dispose()
            ++$pane
        }
    }
    $font.Dispose(); $graphics.Dispose()
    $sheet.Save($Path, [Drawing.Imaging.ImageFormat]::Png)
    $sheet.Dispose()
}

function Invoke-Capture {
    $label = Resolve-CaptureLabel ($Arguments | Select-Object -First 1)
    $directory = Join-Path $captureRoot $label
    New-Item -ItemType Directory -Force -Path $directory | Out-Null
    Get-ChildItem -LiteralPath $directory -Filter '*.png' | Remove-Item
    $capturePlan = Get-CapturePlan
    $planPath = Join-Path $directory 'plan.json'
    [IO.File]::WriteAllText($planPath, ($capturePlan | ConvertTo-Json -Depth 4), [Text.UTF8Encoding]::new($false))
    $views = @($capturePlan.views)
    Write-Host "hs: capturing $($views.Count) views into $directory"
    $exit = Start-Game (@('--smoke', '--smoke-render-lockstep', '--seed=1', "--graphics-preset=$Preset",
        "--resolution=$Resolution", "--capture-plan=$planPath", "--artifacts=$directory") + $Game) (Join-Path $directory 'stderr.log')
    $cells = foreach ($view in $views) {
        $image = Join-Path $directory "$($view.name).png"
        if (Test-Path -LiteralPath $image) { @{ Images = @($image); Title = "$($view.name)  $($view.camera)"; Crop = $null } }
        else { Write-Warning "missing $image" }
    }
    if ($exit -ne 0) { Write-Warning "ProjectHS exited $exit; see $(Join-Path $directory 'stderr.log')" }
    if (!$cells) { Fail 'no views were captured' }
    Initialize-Drawing
    Save-Sheet @($cells) 3 640 (Join-Path $directory '_sheet.png')
    Write-Output (Join-Path $directory '_sheet.png')
    if ($exit -ne 0 -or @($cells).Count -ne $views.Count) { exit 1 }
}

function Get-VfxSpec {
    $effects = [ordered]@{}
    $source = [IO.File]::ReadAllText((Join-Path $repoRoot 'ContentSource/VFX/effects.json')) | ConvertFrom-Json
    foreach ($effect in $source.effects) { $effects[$effect.id] = if ($effect.PSObject.Properties['seconds']) { [double]$effect.seconds } else { 0.0 } }
    $effects
}

function Get-VfxFrames([double]$Seconds) {
    # Effects without a fixed length loop in the test room every two seconds.
    $last = [int][Math]::Ceiling($(if ($Seconds) { $Seconds } else { 2.0 }) * 60) - 1
    if ($Interval) { $step = [Math]::Max(1, [int][Math]::Round($Interval * 60)); return @(for ($f = 0; $f -le $last; $f += $step) { $f }) }
    $power = if ($Seconds) { 1.6 } else { 1.0 }
    @(for ($i = 0; $i -lt $Count; ++$i) { [int][Math]::Round($last * [Math]::Pow($i / [Math]::Max(1, $Count - 1), $power)) }) | Select-Object -Unique
}

function Initialize-VfxBounds {
    if ('HsVfxBounds' -as [type]) { return }
    Initialize-Drawing
    Add-Type -ReferencedAssemblies System.Drawing -TypeDefinition @"
using System; using System.Drawing; using System.Drawing.Imaging; using System.Runtime.InteropServices;
public static class HsVfxBounds {
    static byte[] Load(string path, out int width, out int height) {
        using (var image = new Bitmap(path)) {
            width = image.Width; height = image.Height;
            var data = image.LockBits(new Rectangle(0, 0, width, height), ImageLockMode.ReadOnly, PixelFormat.Format32bppRgb);
            var pixels = new byte[width * height * 4];
            for (int y = 0; y < height; ++y) Marshal.Copy(IntPtr.Add(data.Scan0, y * data.Stride), pixels, y * width * 4, width * 4);
            image.UnlockBits(data);
            return pixels;
        }
    }
    // Union of 8 px blocks where at least a quarter of the pixels differ from the effect-free reference.
    public static Rectangle Changed(string reference, string[] frames, int threshold) {
        int width, height; var basis = Load(reference, out width, out height);
        int left = width, top = height, right = 0, bottom = 0;
        foreach (var path in frames) {
            int w, h; var pixels = Load(path, out w, out h);
            for (int by = 0; by + 8 <= height; by += 8) for (int bx = 0; bx + 8 <= width; bx += 8) {
                int changed = 0;
                for (int y = by; y < by + 8; ++y) for (int x = bx; x < bx + 8; ++x) {
                    int o = (y * width + x) * 4;
                    if (Math.Abs(pixels[o] - basis[o]) + Math.Abs(pixels[o + 1] - basis[o + 1]) + Math.Abs(pixels[o + 2] - basis[o + 2]) > threshold) ++changed;
                }
                if (changed < 16) continue;
                left = Math.Min(left, bx); top = Math.Min(top, by); right = Math.Max(right, bx + 8); bottom = Math.Max(bottom, by + 8);
            }
        }
        return right > left ? Rectangle.FromLTRB(left, top, right, bottom) : Rectangle.Empty;
    }
    public static Rectangle Fit(Rectangle area, int width, int height, int minimumWidth) {
        double w = Math.Max(minimumWidth, area.Width * 1.2), h = area.Height * 1.2, aspect = (double)width / height;
        w = Math.Min(width, Math.Max(w, h * aspect)); h = w / aspect;
        double x = area.X + area.Width / 2.0 - w / 2, y = area.Y + area.Height / 2.0 - h / 2;
        return new Rectangle((int)Math.Max(0, Math.Min(width - w, x)), (int)Math.Max(0, Math.Min(height - h, y)), (int)w, (int)h);
    }
}
"@
}

function Invoke-Vfx {
    if (!$Arguments) { Fail 'usage: hs vfx <effect id|wildcard>... [-Label name] [-Count n | -Interval seconds]' }
    if ($Count -lt 1) { Fail '-Count must be positive' }
    $spec = Get-VfxSpec
    $effects = @($Arguments | ForEach-Object { $_ -split ',' } | Where-Object { $_ } | ForEach-Object {
        $pattern = $_
        $found = @($spec.Keys | Where-Object { $_ -like $pattern })
        if (!$found) { Fail "no effect matches '$pattern'" }
        $found
    } | Select-Object -Unique)
    $directory = Join-Path $captureRoot (Resolve-CaptureLabel $Label)
    $frameRoot = Join-Path $directory 'frames'
    New-Item -ItemType Directory -Force -Path $frameRoot | Out-Null
    Get-ChildItem -LiteralPath $directory, $frameRoot -Filter '*.png' | Remove-Item
    $camera = [string]::Format([Globalization.CultureInfo]::InvariantCulture, '{0},{1}', $Look, $Dist)
    $views = [Collections.Generic.List[object]]::new()
    $index = 0
    $jobs = @(foreach ($effect in $effects) {
        $prefix = 'e{0:d3}' -f $index++
        $frameList = @(Get-VfxFrames $spec[$effect])
        # The runtime starts an exhibit's clock 30 ticks after the previous exhibit's last view; tick 29 is the clean reference.
        $views.Add([ordered]@{ name = "${prefix}_ref"; effect = $effect; camera = $camera; ticks = 30 })
        $previous = -1
        foreach ($frame in $frameList) {
            $views.Add([ordered]@{ name = ('{0}_f{1:d3}' -f $prefix, $frame); effect = $effect; camera = $camera; ticks = $frame - $previous })
            $previous = $frame
        }
        [pscustomobject]@{ Effect = $effect; Prefix = $prefix; Frames = $frameList }
    })
    $planPath = Join-Path $directory 'plan.json'
    [IO.File]::WriteAllText($planPath, ([ordered]@{ views = $views } | ConvertTo-Json -Depth 4), [Text.UTF8Encoding]::new($false))
    Write-Host "hs: $($jobs.Count) effects, $($views.Count) images in one launch -> $directory"
    $exit = Start-Game @("--graphics-preset=$Preset", "--resolution=$Resolution", "--capture-plan=$planPath", "--artifacts=$frameRoot") (Join-Path $directory 'stderr.log')
    $failed = $exit -ne 0
    if ($failed) { Write-Warning "ProjectHS exited $exit; see $(Join-Path $directory 'stderr.log')" }
    Initialize-VfxBounds
    foreach ($job in $jobs) {
        $reference = Join-Path $frameRoot "$($job.Prefix)_ref.png"
        $images = @($job.Frames | ForEach-Object { Join-Path $frameRoot ('{0}_f{1:d3}.png' -f $job.Prefix, $_) })
        if (@(@($reference) + $images | Where-Object { !(Test-Path -LiteralPath $_) })) { Write-Warning "$($job.Effect): missing images"; $failed = $true; continue }
        $area = [HsVfxBounds]::Changed($reference, [string[]]$images, 36)
        $size = $Resolution -split 'x'
        if ($area.IsEmpty) { Write-Warning "$($job.Effect): nothing visible"; $crop = $null }
        else { $crop = [HsVfxBounds]::Fit($area, [int]$size[0], [int]$size[1], 240) }
        $cells = @(for ($i = 0; $i -lt $images.Count; ++$i) {
            @{ Images = @($images[$i]); Title = "f$($job.Frames[$i])  $([Math]::Round($job.Frames[$i] * 1000 / 60)) ms"; Crop = $crop }
        })
        $output = Join-Path $directory "$($job.Effect).png"
        Save-Sheet $cells 4 480 $output
        Write-Output $output
    }
    if ($failed) { exit 1 }
}

function Invoke-Compare {
    if ($Arguments.Count -ne 2) { Fail 'usage: hs compare <labelA> <labelB> [-Crop x,y,w,h]' }
    Initialize-Drawing
    $labelA, $labelB = $Arguments
    $directoryA = Join-Path $captureRoot $labelA
    $directoryB = Join-Path $captureRoot $labelB
    foreach ($directory in @($directoryA, $directoryB)) { if (!(Test-Path -LiteralPath $directory)) { Fail "no capture label $directory" } }
    $crop = $null
    if ($Crop) {
        $parts = $Crop.Split(',') | ForEach-Object { [int]$_ }
        if ($parts.Count -ne 4) { Fail '-Crop expects x,y,w,h' }
        $crop = [Drawing.Rectangle]::new($parts[0], $parts[1], $parts[2], $parts[3])
    }
    $names = Get-ChildItem -LiteralPath $directoryA -Filter '*.png' | Where-Object { $_.Name -notlike '_*' } |
        ForEach-Object BaseName | Where-Object { Test-Path -LiteralPath (Join-Path $directoryB "$_.png") }
    if (!$names) { Fail "no common views between $labelA and $labelB" }
    $output = Join-Path $captureRoot "_compare-$labelA-vs-$labelB"
    New-Item -ItemType Directory -Force -Path $output | Out-Null
    $cells = foreach ($name in $names) {
        $cell = @{ Images = @((Join-Path $directoryA "$name.png"), (Join-Path $directoryB "$name.png"))
            Title = "$name   left: $labelA   right: $labelB"; Crop = $crop }
        Save-Sheet @($cell) 1 2560 (Join-Path $output "$name.png")
        $cell
    }
    Save-Sheet @($cells) 2 960 (Join-Path $output '_sheet.png')
    Write-Output (Join-Path $output '_sheet.png')
}

function Resolve-RunDirectory([string]$Run) {
    foreach ($candidate in @($Run, (Join-Path $captureRoot $Run), (Join-Path $debugRoot "Artifacts/$Run"))) {
        if ($candidate -and (Test-Path -LiteralPath $candidate)) { return (Resolve-Path -LiteralPath $candidate).Path }
    }
    Fail "no run directory '$Run' (path, Build/captures/<label> or Build/msvc-debug/Artifacts/<name>)"
}

function Invoke-Events {
    if ($Arguments.Count -ne 1) { Fail 'usage: hs events <run>' }
    $directory = Resolve-RunDirectory $Arguments[0]
    $file = @(Get-ChildItem -LiteralPath $directory -Filter 'events.ndjson' -Recurse -Depth 2 | Sort-Object { $_.FullName.Length })
    if (!$file) { Fail "no events.ndjson under $directory (runs write it with --capture-diagnostics, playtest or hs_experiment)" }
    $kinds = @{ '0' = 'vfx'; '1' = 'audio'; '2' = 'ui' }
    $groups = @{}; $count = 0; $firstTick = $null; $lastTick = $null
    $minimum = @([double]::MaxValue) * 3; $maximum = @([double]::MinValue) * 3
    foreach ($line in [IO.File]::ReadLines($file[0].FullName)) {
        if (!$line) { continue }
        ++$count
        if ($line -match '"(?:target_)?tick":(\d+)') {
            $value = [long]$matches[1]
            if ($null -eq $firstTick -or $value -lt $firstTick) { $firstTick = $value }
            if ($null -eq $lastTick -or $value -gt $lastTick) { $lastTick = $value }
        }
        $key = if ($line -match '"command":"([^"]*)"') { "command $($matches[1])" }
            elseif ($line -match '"kind":(\d+)') { $name = $kinds[$matches[1]]; if ($name) { "kind $name" } else { "kind $($matches[1])" } }
            else { 'other' }
        $groups[$key] = 1 + [int]$groups[$key]
        if ($line -match '"position":\[([^\]]+)\]') {
            $position = $matches[1].Split(',') | ForEach-Object { [double]$_ }
            for ($axis = 0; $axis -lt 3; ++$axis) {
                $minimum[$axis] = [Math]::Min($minimum[$axis], $position[$axis])
                $maximum[$axis] = [Math]::Max($maximum[$axis], $position[$axis])
            }
        }
    }
    Write-Output "$($file[0].FullName)"
    Write-Output "events $count, ticks $firstTick..$lastTick"
    $groups.GetEnumerator() | Sort-Object Value -Descending | ForEach-Object { Write-Output ("  {0,-28} {1}" -f $_.Key, $_.Value) }
    if ($minimum[0] -le $maximum[0]) {
        Write-Output ("position bounds x {0:F1}..{1:F1}  y {2:F1}..{3:F1}  z {4:F1}..{5:F1}" -f
            $minimum[0], $maximum[0], $minimum[1], $maximum[1], $minimum[2], $maximum[2])
    }
}

function Invoke-GpuState {
    $label = Resolve-CaptureLabel ($Arguments | Select-Object -First 1)
    $directory = Join-Path $captureRoot "gpu-$label"
    New-Item -ItemType Directory -Force -Path $directory | Out-Null
    $camera = Get-CameraArgument (Get-CapturePlan)
    $exit = Start-Game (@('--smoke', '--smoke-render-lockstep', '--capture-diagnostics', '--seed=1',
        "--graphics-preset=$Preset", "--resolution=$Resolution", "--artifacts=$directory") + $camera) (Join-Path $directory 'stderr.log')
    $surfaces = Join-Path $directory 'surfaces/surfaces.json'
    if ($exit -ne 0 -or !(Test-Path -LiteralPath $surfaces)) { Fail "readback failed (exit $exit); see $directory" }
    $size = (Get-ChildItem -LiteralPath (Split-Path $surfaces) | Measure-Object Length -Sum).Sum / 1MB
    Write-Output $surfaces
    Write-Output ("{0:F0} MB; sections: {1}" -f $size, ((Get-Content -LiteralPath $surfaces -Raw | ConvertFrom-Json).PSObject.Properties.Name -join ', '))
}

function Invoke-Inspect {
    if ($Arguments.Count -ne 2 -or $Arguments[0] -ne 'mesh') { Fail 'usage: hs inspect mesh <name>' }
    $path = Join-Path $repoRoot "ContentSource/Models/Environment/Meshes/$($Arguments[1]).hsmesh"
    if (!(Test-Path -LiteralPath $path)) { Fail "no mesh source $path (cooked meshbin has no standalone decoder)" }
    $bytes = [IO.File]::ReadAllBytes($path)
    $magic = [Text.Encoding]::ASCII.GetString($bytes, 0, 4)
    $version = [BitConverter]::ToUInt32($bytes, 4)
    $lods = [BitConverter]::ToUInt32($bytes, 8)
    $counts = @(for ($lod = 0; $lod -lt $lods -and 20 + 8 * $lod -le $bytes.Length; ++$lod) {
        ,@([BitConverter]::ToUInt32($bytes, 12 + 8 * $lod), [BitConverter]::ToUInt32($bytes, 16 + 8 * $lod)) })
    $expected = 12 + 8 * [long]$lods
    foreach ($count in $counts) { $expected += 52 * [long]$count[0] + 4 * [long]$count[1] }
    if ($magic -ne 'HSMS' -or $version -ne 2 -or $counts.Count -ne $lods -or $bytes.Length -ne $expected) {
        Fail "invalid .hsmesh: magic $magic version $version, $($bytes.Length) bytes (expected $expected)"
    }
    Write-Output "$path"
    Write-Output "HSMS v$version  LODs $lods  bytes $($bytes.Length)"
    $offset = 12 + 8 * $lods
    for ($lod = 0; $lod -lt $lods; ++$lod) {
        $vertices, $indices = $counts[$lod]
        $minimum = @([single]::MaxValue) * 3; $maximum = @([single]::MinValue) * 3
        $materials = @{}
        for ($vertex = 0; $vertex -lt $vertices; ++$vertex) {
            $record = $offset + 52 * $vertex
            for ($axis = 0; $axis -lt 3; ++$axis) {
                $value = [BitConverter]::ToSingle($bytes, $record + 4 * $axis)
                if ($value -lt $minimum[$axis]) { $minimum[$axis] = $value }
                if ($value -gt $maximum[$axis]) { $maximum[$axis] = $value }
            }
            $materials[[BitConverter]::ToSingle($bytes, $record + 48)] = $true
        }
        $offset += 52 * $vertices + 4 * $indices
        Write-Output "LOD$lod  vertices $vertices  indices $indices  triangles $($indices / 3)"
        Write-Output ("  bounds min ({0:F3}, {1:F3}, {2:F3})  max ({3:F3}, {4:F3}, {5:F3})" -f
            $minimum[0], $minimum[1], $minimum[2], $maximum[0], $maximum[1], $maximum[2])
        Write-Output "  materials $((($materials.Keys | Sort-Object) -join ', '))"
    }
}

function Invoke-Perf {
    if (!$Spec) { Fail 'usage: hs perf -Spec <json> [label]. Only for performance-improvement work.' }
    $label = Resolve-CaptureLabel ($Arguments | Select-Object -First 1)
    $directory = Join-Path $captureRoot "perf-$label"
    $load = (Get-CimInstance Win32_Processor | Measure-Object LoadPercentage -Average).Average
    $gpu = if (Get-Command nvidia-smi.exe -ErrorAction SilentlyContinue) {
        (& nvidia-smi.exe --query-gpu=utilization.gpu --format=csv,noheader) -join ' '
    } else { 'n/a' }
    Write-Host "hs: external load before run: CPU $load%, GPU $gpu. Hold comparisons under heavy external load."
    $experiment = Join-Path $debugRoot 'bin/hs_experiment_optimized.exe'
    if (!(Test-Path -LiteralPath $experiment)) { Fail "missing $experiment; run hs build hs_experiment_optimized" }
    & $experiment "--spec=$((Resolve-Path -LiteralPath $Spec).Path)" "--artifacts=$directory"
    Write-Output $directory
    exit $LASTEXITCODE
}

function Invoke-Clean {
    $cutoff = (Get-Date).AddDays(-$Captures)
    $targets = @()
    if (Test-Path -LiteralPath $captureRoot) {
        $targets += Get-ChildItem -LiteralPath $captureRoot -Directory | Where-Object LastWriteTime -lt $cutoff
    }
    if ($Intermediates) {
        foreach ($tree in Get-ChildItem -LiteralPath $buildRoot -Directory) {
            $artifacts = Join-Path $tree.FullName 'Artifacts'
            if (Test-Path -LiteralPath $artifacts) {
                $targets += Get-ChildItem -LiteralPath $artifacts -Directory | Where-Object LastWriteTime -lt $cutoff
            }
        }
        if (Test-Path -LiteralPath $captureRoot) {
            $targets += Get-ChildItem -LiteralPath $captureRoot -Directory -Recurse -Filter 'surfaces'
        }
    }
    $freed = 0
    foreach ($target in $targets | Sort-Object FullName -Unique) {
        if (!(Test-Path -LiteralPath $target.FullName)) { continue }
        $size = (Get-ChildItem -LiteralPath $target.FullName -Recurse -File | Measure-Object Length -Sum).Sum
        if ($PSCmdlet.ShouldProcess($target.FullName, 'Remove')) {
            Remove-Item -LiteralPath $target.FullName -Recurse -Force
            $freed += $size
        }
    }
    Write-Output ("hs: freed {0:F1} MB" -f ($freed / 1MB))
}

switch ($Command) {
    'build' {
        $tree = if ($Release) { 'msvc-release' } else { 'msvc-debug' }
        $root = Join-Path $buildRoot $tree
        $lock = Enter-BuildLock
        try {
            if (!(Test-Path -LiteralPath (Join-Path $root 'CMakeCache.txt'))) {
                . (Join-Path $PSScriptRoot 'msvc_environment.ps1')
                [void](Initialize-HsMsvcEnvironment -BuildRoot $root)
                & (Join-Path $PSScriptRoot 'cmake.ps1') --preset $tree
                if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
            }
            $targets = if ($Arguments) { @('--target') + $Arguments } else { @() }
            & (Join-Path $PSScriptRoot 'cmake.ps1') --build $root @targets
            exit $LASTEXITCODE
        } finally { $lock.Dispose() }
    }
    'verify' {
        $verify = @{ Workflow = if ($Core) { 'verify-core' } else { 'verify' } }
        if ($Test) { $verify.Test = $Test }
        $lock = Enter-BuildLock
        try {
            & (Join-Path $PSScriptRoot 'verify.ps1') @verify
            exit $LASTEXITCODE
        } finally { $lock.Dispose() }
    }
    'run' { exit (Start-Game $Arguments $null) }
    'capture' { Invoke-Capture }
    'vfx' { Invoke-Vfx }
    'compare' { Invoke-Compare }
    'events' { Invoke-Events }
    'gpu-state' { Invoke-GpuState }
    'inspect' { Invoke-Inspect }
    'perf' { Invoke-Perf }
    'clean' { Invoke-Clean }
    default { Write-Output $help }
}
