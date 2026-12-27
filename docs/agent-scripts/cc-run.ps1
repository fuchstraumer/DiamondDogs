# Runs the content compiler's test programs at once, each from its own folder, and counts validation messages.
# A pass is exit 0 and validation 0. Output files go to the temp folder. Use: powershell -ExecutionPolicy Bypass -File cc-run.ps1
$root = (Resolve-Path "$PSScriptRoot\..\..").Path
$tests = "$root\build\ninja-clang-cl\tests"
$logs = Join-Path $env:TEMP 'cc-run'
New-Item -ItemType Directory -Force $logs | Out-Null
$env:DISABLE_VULKAN_OBS_CAPTURE = 1

$programs = [ordered]@{
    foundation_tests       = 'unit_tests\foundation'
    content_compiler_tests = 'unit_tests\content_compiler'
    planet_patch_tests     = 'unit_tests\planet_patch'
    ContentGpuTest         = 'integration_tests\ContentGpuTest'
}

$running = foreach ($name in $programs.Keys) {
    $folder = "$tests\$($programs[$name])\Debug"
    $process = Start-Process "$folder\$name.exe" -WorkingDirectory $folder -PassThru -NoNewWindow -RedirectStandardOutput "$logs\$name.out" -RedirectStandardError "$logs\$name.err"
    # without this read, ExitCode is empty later
    $null = $process.Handle
    @{ Name = $name; Process = $process }
}

foreach ($entry in $running) {
    $ended = $entry.Process.WaitForExit(90000)
    if (-not $ended) { $entry.Process.Kill() }
    $lines = @(Get-Content "$logs\$($entry.Name).out") + @(Get-Content "$logs\$($entry.Name).err")
    $messages = @($lines | Select-String -CaseSensitive 'Validation Error|VUID|SYNC-HAZARD').Count
    $result = if ($ended) { "exit $($entry.Process.ExitCode)" } else { 'TIMEOUT, stopped' }
    $last = $lines | Select-String 'PASSED|FAILED  \] \d|field kinds match|failure\(s\)' | Select-Object -Last 1
    "$($entry.Name): $result, validation $messages, $last"
}
