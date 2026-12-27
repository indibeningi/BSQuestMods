param([string]$qmodName='', [switch]$help, [ValidateSet('1.40.8','1.45.3')][string]$gameVersion='1.40.8')
$ErrorActionPreference = 'Stop'
if ($help) { Write-Output 'CreateQMod: test, compile and verify a package in binarios/<game>/<project>/<version>. Optional -qmodName and -gameVersion.'; exit 0 }
$arguments = @((Join-Path $PSScriptRoot 'build_fast.py'), '--game-version', $gameVersion)
if ($qmodName) { $arguments += @('--output-name', $qmodName) }
& python @arguments
exit $LASTEXITCODE
