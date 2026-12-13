param([string]$Preset = 'ninja-msvc')
$root = "C:\SoftwareDev\DiamondDogs\build\$Preset"
$logDir = "C:\SoftwareDev\DiamondDogs\docs\agent-scripts\logs\rhi-$Preset"
New-Item -ItemType Directory -Force $logDir | Out-Null
$tests = @(
    @{ Exe = "tests\unit_tests\resource_context\Debug\resource_context_tests.exe"; Args = @() },
    @{ Exe = "tests\integration_tests\ComputeManifestTest\Debug\ComputeManifestTest.exe"; Args = @() },
    @{ Exe = "tests\integration_tests\GpuPyramidTest\Debug\GpuPyramidTest.exe"; Args = @() },
    @{ Exe = "tests\integration_tests\OceanFftTest\Debug\OceanFftTest.exe"; Args = @() },
    @{ Exe = "tests\integration_tests\ColorMathTest\Debug\ColorMathTest.exe"; Args = @() },
    @{ Exe = "tests\integration_tests\ColorPipeTest\Debug\ColorPipeTest.exe"; Args = @() },
    @{ Exe = "tests\integration_tests\TriangleTest\Debug\TriangleTest.exe"; Args = @('--frames=120', '--resize') },
    @{ Exe = "tests\integration_tests\ImGuiTest\Debug\ImGuiTest.exe"; Args = @('--frames=120', '--resize') }
)
foreach ($test in $tests)
{
    $exe = Join-Path $root $test.Exe
    $name = [System.IO.Path]::GetFileNameWithoutExtension($exe)
    $out = Join-Path $logDir "$name.out.txt"
    $err = Join-Path $logDir "$name.err.txt"
    $argList = if ($test.Args.Count -gt 0) { $test.Args } else { $null }
    $startArgs = @{ FilePath = $exe; WorkingDirectory = (Split-Path $exe); RedirectStandardOutput = $out; RedirectStandardError = $err; PassThru = $true; NoNewWindow = $true }
    if ($argList) { $startArgs.ArgumentList = $argList }
    $proc = Start-Process @startArgs
    # read the handle now: without it, .NET drops the exit code and ExitCode is empty after the process ends
    $null = $proc.Handle
    if (-not $proc.WaitForExit(600000))
    {
        $proc.Kill()
        "$name TIMEOUT"
        continue
    }
    $text = (Get-Content $out -Raw) + (Get-Content $err -Raw)
    $validation = ([regex]::Matches($text, 'Validation Error|VUID')).Count
    $summary = ($text -split "`n" | Where-Object { $_ -match '\[  PASSED  \]|\[  FAILED  \]|tests ran|\d+ failures?\b' } | Select-Object -First 3) -join ' | '
    "$name exit=$($proc.ExitCode) validation=$validation $summary"
}
