<#
.SYNOPSIS
  Installs fh2wheels.dll as an Extra Options plugin: mods\Forza Horizon 2\FH2 Wheels beside azimuth.exe (or takes it
  out with -Uninstall).
.DESCRIPTION
  Needs Azimuth 1.0 with Extra Options 0.6 or later (winmm.dll), which loads mods\Forza Horizon 2\*\plugins\*.dll.
  The settings (fh2wheels.ini, fh2wheels-steering.ini) and fh2wheels.log are beside the DLL. An update keeps the
  settings; the first install takes them from -SettingsFrom (another Azimuth folder), or from this one's data\bin,
  where fh2wheels up to 1.2.0 kept them. Those versions' DLLs, which Azimuth 1.0 doesn't load, are left alone.
  -Uninstall removes the plugin but keeps the settings for a later install.
  -Dll: the DLL to install (default: out\fh2wheels.dll, the build's).
#>
param([Parameter(Mandatory)][string]$Azimuth, [switch]$Uninstall, [string]$Dll, [string]$SettingsFrom)
$ErrorActionPreference = 'Stop'
$Azimuth = $Azimuth.TrimEnd('\')
if (Get-Process -ErrorAction SilentlyContinue | Where-Object { $_.Path -and $_.Path.StartsWith($Azimuth + '\', [StringComparison]::OrdinalIgnoreCase) }) { throw 'Close the game first.' }
$mod = Join-Path $Azimuth 'mods\Forza Horizon 2\FH2 Wheels'
$plugins = Join-Path $mod 'plugins'
$to = Join-Path $plugins 'fh2wheels.dll'
$json = Join-Path $mod 'mod.json'
if ($Uninstall) {
  if (-not (Test-Path -LiteralPath $to)) { throw "Not installed (no $to)." }
  Remove-Item -LiteralPath $to
  if (Test-Path -LiteralPath $json) { Remove-Item -LiteralPath $json }
  # nothing but the log left: the folder goes too; with settings in it, it stays
  if (-not (Get-ChildItem -LiteralPath $mod -Recurse -File | Where-Object Name -ne 'fh2wheels.log')) { Remove-Item -LiteralPath $mod -Recurse }
  Write-Host 'fh2wheels plugin removed.'
  return
}
$ours = if ($Dll) { $Dll } else { Join-Path $PSScriptRoot 'out\fh2wheels.dll' }
if (-not (Test-Path -LiteralPath $ours)) { throw "Build first: $ours" }
$eo = Join-Path $Azimuth 'winmm.dll'
if (-not (Test-Path -LiteralPath $eo) -or -not [IO.File]::ReadAllText($eo, [Text.Encoding]::ASCII).Contains('FH2PluginInitialize')) {
  throw "Needs Extra Options 0.6 or later in $Azimuth (winmm.dll beside azimuth.exe), on Azimuth 1.0. For Azimuth 0.9.10, use fh2wheels 1.2.0."
}
New-Item -ItemType Directory $plugins -Force | Out-Null
Copy-Item -LiteralPath $ours -Destination $to -Force
$version = Join-Path (Split-Path $ours) 'VERSION.txt'
$version = if ((Test-Path -LiteralPath $version) -and (Get-Content -LiteralPath $version -TotalCount 1) -match '(\d+\.\d+\.\d+)') { $Matches[1] } else { '0.0.0' }
$info = [ordered]@{ format_version = 1; id = 'fh2wheels'; name = 'FH2 Wheels'; author = 'fh2-mods'; version = $version
  description = 'Wheel offsets, tire profiles, rear rims and steering angle. Needs its game database part (Install-Fh2wheels.cmd).'; dependencies = @() }
[IO.File]::WriteAllText($json, ($info | ConvertTo-Json), (New-Object Text.UTF8Encoding $false))
foreach ($f in 'fh2wheels.ini', 'fh2wheels-steering.ini') {
  $dst = Join-Path $plugins $f
  if (Test-Path -LiteralPath $dst) { continue }
  $src = @($SettingsFrom, $Azimuth | Where-Object { $_ } | ForEach-Object { (Join-Path $_ "mods\Forza Horizon 2\FH2 Wheels\plugins\$f"), (Join-Path $_ "data\bin\$f") } |
    Where-Object { Test-Path -LiteralPath $_ }) | Select-Object -First 1
  if ($src) { Copy-Item -LiteralPath $src -Destination $dst; Write-Host "Took $f from $(Split-Path $src)." }
}
$ini = Join-Path $plugins 'fh2wheels.ini'
if (-not (Test-Path -LiteralPath $ini)) {
  Set-Content -LiteralPath $ini -Encoding ASCII -Value @(
    '; fh2wheels: per-axle wheel offsets, read again on every car build (edit, then re-enter the garage).',
    '; <Data_Car Id>=<front mm>,<rear mm>: how far each wheel moves out per side (negative: in).',
    '; fh2wheels.log lists every car the game builds, with its Id and stock track widths.',
    '[offsets]')
}
Write-Host "fh2wheels installed: $to`nSettings and log are beside it."
