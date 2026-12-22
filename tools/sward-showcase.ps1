#!/usr/bin/env pwsh
<#
.SYNOPSIS
  Cook and optionally capture small grass stands for morphology and LOD review.
#>
[CmdletBinding()]
param(
  [Parameter(Mandatory)][string]$Out,
  [string]$Preset = 'msvc-debug',
  [ValidateSet('dense','dense-low','mown','grazed','trodden','clumps','tall')]
  [string[]]$Styles = @('dense','dense-low','mown','grazed','trodden','clumps','tall'),
  # G240: the recipes of content/test-scenes/grass-kinds in place of the meadow's styles, each its
  # own stand, and row.scene.json with a 20 m stand of every one side by side.
  [switch]$Kinds,
  # G240: the leaf floor every recipe of the run is cooked at, 2.5 to 16 mm, so that one stand can be
  # looked at under two floors; 0 leaves each recipe as it is written.
  [double]$LeafFloorMm = 0,
  [switch]$Capture
)
$ErrorActionPreference = 'Stop'
if ($LeafFloorMm -ne 0 -and ($LeafFloorMm -lt 2.5 -or $LeafFloorMm -gt 16)) {
  throw '-LeafFloorMm is 0, or 2.5 to 16.'
}
$swardRoot = Split-Path $PSScriptRoot
$swardOut = [IO.Path]::GetFullPath($Out)
# Reject every checkout, including a sibling worktree, rather than just this script's root.
$ancestor = $swardOut
while ($ancestor) {
  if (Test-Path -LiteralPath (Join-Path $ancestor 'AGENTS.md')) {
    throw 'Generated grass showcases must be outside a checkout.'
  }
  $ancestor = Split-Path $ancestor -Parent
}
$content = Join-Path $swardRoot "build/$Preset/bin/engine-content.exe"
$view = Join-Path $swardRoot "build/$Preset/bin/engine-view.exe"
New-Item -ItemType Directory -Path $swardOut -Force | Out-Null
$rows = @()
$recipes = Join-Path $swardRoot 'content/test-scenes/meadow'
$names = @($Styles)
if ($Kinds) {
  if ($PSBoundParameters.ContainsKey('Styles')) { throw 'Name -Styles or -Kinds, not both.' }
  $recipes = Join-Path $swardRoot 'content/test-scenes/grass-kinds'
  $names = @(Get-ChildItem -LiteralPath $recipes -Filter '*.flora.json' | Sort-Object Name |
    ForEach-Object { $_.Name -replace '\.flora\.json$', '' })
  if ($names.Count -eq 0) { throw "No recipe in $recipes" }
}
foreach ($style in $names) {
  $folder = Join-Path $swardOut $style
  New-Item -ItemType Directory -Path $folder -Force | Out-Null
  $recipe = Join-Path $recipes "$style.flora.json"
  if ($LeafFloorMm -ne 0) {
    $patch = Get-Content -LiteralPath $recipe -Raw | ConvertFrom-Json -AsHashtable
    $patch.sward.leaf_floor_mm = $LeafFloorMm
    $patch | ConvertTo-Json -Depth 15 | Set-Content (Join-Path $folder 'patch.flora.json')
  } else {
    Copy-Item -LiteralPath $recipe -Destination (Join-Path $folder 'patch.flora.json')
  }
  & $content flora "$folder/patch.flora.json" "$folder/patch.clusters" --no-materials `
    --sward-assets $folder *> "$folder/build.json"
  if ($LASTEXITCODE -ne 0) { throw "Grass cook failed: $style" }
  $instances = @()
  for ($z=-4; $z -lt 4; ++$z) {
    for ($x=-4; $x -lt 4; ++$x) {
      $instances += @{mesh=0;translation=@(($x+0.5),0,($z+0.5))}
    }
  }
  # Near geometry and its authored cards are shown separately with identical cameras. This
  # fixture deliberately has no terrain, atmosphere or postprocessing dependency to hide gaps.
  foreach ($form in @('near','cards')) {
    $mesh = if ($form -eq 'near') {'patch.clusters'} else {'distance.clusters'}
    $scene = @{format='engine.scene.v1';name="sward-$style-$form";
      meshes=@(@{path=$mesh});instances=$instances;
      sky=@{latitude_deg=46.5;day_of_year=200;turbidity=2.5}}
    $scene | ConvertTo-Json -Depth 15 | Set-Content "$folder/$form.scene.json"
    $keys=@(
      @{time=0;position=@(0,0.65,3.7);target=@(0,0.2,0)},
      @{time=1;position=@(0,1.7,3.7);target=@(0,0.15,0)},
      @{time=2;position=@(0,3,10);target=@(0,0.15,0)}
    )
    @{format='engine.camera-path.v1';name='grass morphology';fps=30;znear=0.02;keys=$keys;
      markers=@(@{frame=0;name='close'},@{frame=30;name='walk'},@{frame=59;name='overview'})} |
      ConvertTo-Json -Depth 10 | Set-Content "$folder/camera.json"
    if ($Capture) {
      $command="& `"$view`" --scene `"$folder/$form.scene.json`" --camera-path `"$folder/camera.json`" --ddc `"$swardOut/ddc`" --offscreen --width 1600 --height 900 --frames 60 --marker-captures `"$folder/$form-captures`" --shadows off --time-rate 0 --time-of-day 12 --tunable renderer.flora.wind_strength=0"
      & (Join-Path $PSScriptRoot 'gpu-lock.ps1') run -Purpose "G90 $style $form morphology" `
        -Exec $command *> "$folder/$form-capture.log"
      if ($LASTEXITCODE -ne 0) { throw "Grass capture failed: $style $form" }
    }
  }
  $p = Get-Content "$folder/provenance.json" -Raw | ConvertFrom-Json
  # G240: what the patch costs a scene that loads it, from the container itself: the geometry the
  # renderer keeps, and its card textures' whole chains (`engine-content info`, `cost`).
  $info = & $content info "$folder/patch.clusters" | Select-Object -Last 1 | ConvertFrom-Json
  if ($LASTEXITCODE -ne 0) { throw "Grass info failed: $style" }
  $rows += @{style=$style;clusters=$p.full_clusters;form_clusters=$p.form_clusters;
    coverage=$p.projected_coverage_near_coarse_cards;triangles=$p.triangles_all_rungs;
    geometry_bytes=$info.cost.geometry_bytes;texture_bytes=$info.cost.texture_bytes}
}
if ($Kinds) {
  # A stand is 20 by 20 of the kind's one patch, each turned by a quarter turn of its own so the
  # repeat shows less, 4 m of nothing between two stands. A mesh is stored once whatever its count.
  $meshes = @()
  $instances = [Collections.Generic.List[object]]::new()
  $keys = @()
  $markers = @()
  for ($k = 0; $k -lt $names.Count; ++$k) {
    $meshes += @{path="$($names[$k])/patch.clusters"}
    $x0 = 24.0 * $k
    for ($z = 0; $z -lt 20; ++$z) {
      for ($x = 0; $x -lt 20; ++$x) {
        $instances.Add(@{mesh=$k;translation=@(($x0 + $x + 0.5),0,(-$z - 0.5));
          yaw_deg=(90 * ((7 * $x + 3 * $z + $x * $z) % 4))})
      }
    }
    # One second a stand, from 3 m before its edge at a standing eye's height.
    $keys += @{time=$k;position=@(($x0 + 10),1.7,3);target=@(($x0 + 10),0.2,-3)}
    $markers += @{frame=(30 * $k);name=$names[$k]}
  }
  @{format='engine.scene.v1';name='grass-kinds';meshes=$meshes;instances=$instances;
    sky=@{latitude_deg=46.5;day_of_year=200;turbidity=2.5}} |
    ConvertTo-Json -Depth 15 | Set-Content "$swardOut/row.scene.json"
  @{format='engine.camera-path.v1';name='grass kinds';fps=30;znear=0.02;keys=$keys;
    markers=$markers} | ConvertTo-Json -Depth 10 | Set-Content "$swardOut/row.camera.json"
}
@{generator='tools/sward-showcase.ps1';preset=$Preset;capture=[bool]$Capture;
  leaf_floor_mm=$LeafFloorMm;wind=0;shadows='off';note='Isolated 8x8 m stands; visual candidates, not frame-budget measurements';
  rows=$rows} | ConvertTo-Json -Depth 10 | Set-Content "$swardOut/showcase.json"
Write-Output $swardOut
