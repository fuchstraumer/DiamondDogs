param([string]$Preset = 'ninja-msvc')
# Runs the CPU and device unit suites that rhi-run-tests.ps1 does not, each from its own folder, and prints the exit
# code, the validation message count and the gtest summary per suite. Logs go to logs/rhi-unit-<preset>/.
$root = "C:\SoftwareDev\DiamondDogs\build\$Preset"
$logDir = "C:\SoftwareDev\DiamondDogs\docs\agent-scripts\logs\rhi-unit-$Preset"
New-Item -ItemType Directory -Force $logDir | Out-Null
$suites = @(
    'foundation_tests', 'rhi_system_tests', 'platform_system_tests', 'loom_tests', 'color_pipe_tests',
    'frame_capture_tests', 'input_system_tests', 'ocean_camera_tests', 'sea_state_tests', 'content_compiler_tests',
    'agent_tools_tests', 'bootstrap_tests', 'bootstrap_vulkan_tests'
)
foreach ($suite in $suites)
{
    $exe = Get-ChildItem -Recurse -File -Path $root -Filter "$suite.exe" | Where-Object { $_.FullName -match '\\Debug\\' } | Select-Object -First 1

    if (-not $exe)
    {
        "$suite NOT FOUND"
        continue
    }

    $out = Join-Path $logDir "$suite.out.txt"
    $err = Join-Path $logDir "$suite.err.txt"
    $proc = Start-Process -FilePath $exe.FullName -WorkingDirectory $exe.DirectoryName -RedirectStandardOutput $out -RedirectStandardError $err -PassThru -NoNewWindow
    # read the handle now: without it, .NET drops the exit code and ExitCode is empty after the process ends
    $null = $proc.Handle

    if (-not $proc.WaitForExit(600000))
    {
        $proc.Kill()
        "$suite TIMEOUT"
        continue
    }

    $text = (Get-Content $out -Raw) + (Get-Content $err -Raw)
    $validation = ([regex]::Matches($text, 'Validation Error|VUID_NAME')).Count
    $summary = ($text -split "`n" | Where-Object { $_ -match '\[  PASSED  \]|\[  FAILED  \]' } | Select-Object -First 2) -join ' | '
    "$suite exit=$($proc.ExitCode) validation=$validation $summary"
}
