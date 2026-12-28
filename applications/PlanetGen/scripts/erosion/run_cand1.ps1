# Runs the cand1 test patch through the 3-level cascade with the defaults of the program.
#   .\run_cand1.ps1 <name> '<extra flags>'
# Output: build\planetgen_captures\runs\<name>\level_{0,1,2} and <name>.log. Prints the exit code and the count of
# validation messages (a pass is exit 0 and 0 messages). See scripts/erosion/README.md, "Running and looking at runs".
param([string]$name, [string]$extra)
$root = Resolve-Path "$PSScriptRoot\..\..\..\.."
$exe = "$root\build\ninja-clang-cl\applications\PlanetGen\Release\PlanetErosionPatch.exe"
$p = "$root\build\planetgen_captures\2026-12-20\neon\handoff_cleanup_r2\patch_raw"
$o = "$root\build\planetgen_captures\runs\$name"
$env:DISABLE_VULKAN_OBS_CAPTURE = 1
New-Item -ItemType Directory -Force $o | Out-Null
$a = @("--patch-dir=$p", "--out=$o", "--cascade-levels=3") + ($extra -split ' ' | Where-Object { $_ })
& $exe @a *> "$o.log"
"$name exit=$LASTEXITCODE msgs=" + (Select-String -Path "$o.log" -Pattern 'Validation Error|VUID|LM5' | Measure-Object).Count
