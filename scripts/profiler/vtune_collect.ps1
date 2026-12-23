# Profiles a program with VTune's hardware counters on the Intel machine, over SSH, and copies the event reports back.
#   vtune_collect.ps1 -Remote user@host -Folder <local folder with the exe, its PDB and inputs> -Label <name>
#                     -Exe planet_erosion_tests.exe -Arguments '--gtest_filter=*Recorded*' -Environment 'DD_LAKE_DUMP=%CD%\lake_dump'
# The reports land in build/profiler_captures/vtune/<label>. vtune_hw.py imports them. The README has the rules.
param(
    [Parameter(Mandatory)][string]$Remote,
    [Parameter(Mandatory)][string]$Folder,
    [Parameter(Mandatory)][string]$Label,
    [Parameter(Mandatory)][string]$Exe,
    [string]$Arguments,
    [string]$Environment,
    [string]$RemoteRoot = 'D:\vtune-work',
    [string]$Interval = '0.2'
)

$ErrorActionPreference = 'Stop'
$ssh = 'C:\Program Files\OpenSSH\ssh.exe'
$scp = 'C:\Program Files\OpenSSH\scp.exe'
$name = Split-Path $Folder -Leaf
$forward = $RemoteRoot.Replace('\', '/')
$setLine = if ($Environment) { "set `"$Environment`"" } else { 'rem' }

$remoteScript = @"
`$ProgressPreference = 'SilentlyContinue'
`$vtune = "`$env:VTUNE_PROFILER_2026_DIR\bin64\vtune.exe"
`$out = '$RemoteRoot\reports\$Label'
`$result = '$RemoteRoot\results\$Label'
if (Test-Path `$result) { 'the label $Label is in use'; exit 1 }
New-Item -ItemType Directory -Force `$out | Out-Null
@('@echo off', 'cd /d $RemoteRoot\$name', '$setLine', 'start "" /b /wait /high /affinity 5554 $Exe $Arguments', 'exit /b %ERRORLEVEL%') | Set-Content -Encoding ascii "`$out\launch.cmd"
& `$vtune -collect uarch-exploration -knob sampling-interval=$Interval -r `$result -- "`$out\launch.cmd" 2>&1 | Set-Content "`$out\collect.log"
if (`$LASTEXITCODE -ne 0) { Get-Content "`$out\collect.log" -Tail 20; exit 1 }
Copy-Item -Recurse `$result "`$result.line"
`$common = "-format=csv -filter module=$Exe"
`$jobs = @(
    (Start-Process `$vtune "-report hw-events -inline-mode=off -group-by=function -r `$result `$common -report-output=`$out\ev_fn.csv" -NoNewWindow -PassThru -RedirectStandardError "`$out\fn.err" -RedirectStandardOutput "`$out\fn.log"),
    (Start-Process `$vtune "-report hw-events -group-by=source-line -r `$result.line `$common -report-output=`$out\ev_line.csv" -NoNewWindow -PassThru -RedirectStandardError "`$out\line.err" -RedirectStandardOutput "`$out\line.log"))
`$jobs | Wait-Process
Remove-Item -Recurse -Force "`$result.line"
Select-String -Path "`$out\collect.log" 'Elapsed Time|Frequency:' | ForEach-Object { `$_.Line.Trim() }
"@

& $ssh -o BatchMode=yes $Remote "if not exist $RemoteRoot mkdir $RemoteRoot"
& $scp -q -r -o BatchMode=yes $Folder "${Remote}:$forward/"
if ($LASTEXITCODE -ne 0) { throw 'the copy to the Intel machine failed' }

$encoded = [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($remoteScript))
& $ssh -o BatchMode=yes $Remote "powershell -NoProfile -EncodedCommand $encoded"
if ($LASTEXITCODE -ne 0) { throw 'the collection failed' }

$local = Join-Path $PSScriptRoot "..\..\build\profiler_captures\vtune\$Label"
New-Item -ItemType Directory -Force $local | Out-Null
& $scp -q -o BatchMode=yes "${Remote}:$forward/reports/$Label/*" $local
Get-ChildItem $local | Format-Table Name, Length
