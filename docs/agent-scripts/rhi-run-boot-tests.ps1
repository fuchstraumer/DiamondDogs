# Runs the boot and RHI start suites from their own folders, and writes one log per suite.
# A suite passes only with exit 0 and no "Validation Error" or "VUID" in its output.
param(
    [Parameter(Mandatory = $true)][string]$Preset,
    [Parameter(Mandatory = $true)][string]$Config
)

$root = "C:\SoftwareDev\DiamondDogs"
$logDir = "$root\docs\agent-scripts\logs\bootstrap-vulkan\$Preset-$Config"
New-Item -ItemType Directory -Force $logDir | Out-Null

$suites = @(
    @{ Name = "bootstrap_tests"; Dir = "tests\unit_tests\bootstrap" },
    @{ Name = "bootstrap_vulkan_tests"; Dir = "tests\unit_tests\bootstrap_vulkan" },
    @{ Name = "rhi_system_tests"; Dir = "tests\unit_tests\rhi_system" },
    @{ Name = "platform_system_tests"; Dir = "tests\unit_tests\platform_system" }
)

foreach ($suite in $suites)
{
    $dir = "$root\build\$Preset\$($suite.Dir)\$Config"
    Push-Location $dir
    $output = & ".\$($suite.Name).exe" 2>&1 | Out-String
    $code = $LASTEXITCODE
    Pop-Location

    $output | Set-Content "$logDir\$($suite.Name).txt"

    $validation = ([regex]::Matches($output, "Validation Error|VUID")).Count
    $summary = ($output -split "`n" | Select-String -Pattern "^\[  PASSED  \]|^\[  FAILED  \]|^\[  SKIPPED \]" | ForEach-Object { $_.Line.Trim() }) -join "; "

    "{0}: exit {1}, validation {2}, {3}" -f $suite.Name, $code, $validation, $summary
}
