param([switch]$clean, [switch]$help, [ValidateSet('1.40.8','1.45.3')][string]$gameVersion='1.40.8')
$ErrorActionPreference = 'Stop'
if ($help) { Write-Output 'Build: test and compile. -clean recreates only the selected project build; -gameVersion selects the SDK.'; exit 0 }
$arguments = @((Join-Path $PSScriptRoot 'build_fast.py'), '--game-version', $gameVersion, '--build-only')
if ($clean) { $arguments += '--clean' }
& python @arguments
exit $LASTEXITCODE
