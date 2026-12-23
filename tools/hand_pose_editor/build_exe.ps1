# Packs the hand pose editor into one standalone exe: build-editor\dist\BMVR-HandPoseEditor.exe
# (needs Python 3.10+ on the build machine only; players need nothing). PyInstaller goes into a private
# venv under build-editor\, three.js 0.160.0 is downloaded once and bundled, so the exe runs offline.
#
#   powershell -ExecutionPolicy Bypass -File tools\hand_pose_editor\build_exe.ps1 [-Dist <folder>]
# (-Dist: another output folder, e.g. while the old exe is still open)
param([string]$Dist = "")
$ErrorActionPreference = "Stop"
$repo = Resolve-Path (Join-Path $PSScriptRoot "..\..")
$out = Join-Path $repo "build-editor"
$venv = Join-Path $out "venv"
$vendor = Join-Path $out "vendor"
if (-not $Dist) { $Dist = Join-Path $out "dist" }
New-Item -ItemType Directory -Force $out, (Join-Path $vendor "jsm\controls") | Out-Null

if (-not (Test-Path (Join-Path $venv "Scripts\python.exe"))) {
    python -m venv $venv
    if (-not $?) { throw "python -m venv failed" }
}
$py = Join-Path $venv "Scripts\python.exe"
& $py -m pip install --disable-pip-version-check -q "pyinstaller==6.11.1"
if (-not $?) { throw "pip install pyinstaller failed" }

$cdn = "https://cdn.jsdelivr.net/npm/three@0.160.0"
foreach ($f in @(@("build/three.module.js", "three.module.js"),
                 @("examples/jsm/controls/OrbitControls.js", "jsm/controls/OrbitControls.js"))) {
    $dst = Join-Path $vendor $f[1]
    if (-not (Test-Path $dst)) { Invoke-WebRequest -UseBasicParsing "$cdn/$($f[0])" -OutFile $dst }
}

$here = $PSScriptRoot
$src = Join-Path $repo "src"
& $py -m PyInstaller --noconfirm --clean --onefile --console --name BMVR-HandPoseEditor `
    --paths (Join-Path $repo "tools") `
    --add-data "$(Join-Path $here 'index.html');." `
    --add-data "$(Join-Path $here 'prop_math.js');." `
    --add-data "$(Join-Path $src 'vr_valves.cpp');src" `
    --add-data "$(Join-Path $src 'vr_button_models.h');src" `
    --add-data "$(Join-Path $src 'bmvr_flags.cpp');src" `
    --add-data "$(Join-Path $src 'vr_tram.h');src" `
    --add-data "$(Join-Path $src 'vr_tram.cpp');src" `
    --add-data "$(Join-Path $src 'vr_mounted_gun.cpp');src" `
    --add-data "$vendor;vendor" `
    --add-data "$(Join-Path $src 'vr_clip_hand_poses.h');src" `
    --add-data "$(Join-Path $src 'vr_clip_hand_poses_bshift.h');src" `
    --distpath $Dist --workpath (Join-Path $out "work") --specpath $out `
    (Join-Path $here "hand_pose_editor.py")
if (-not $?) { throw "PyInstaller failed" }
Write-Host "Built $(Join-Path $Dist 'BMVR-HandPoseEditor.exe')"
