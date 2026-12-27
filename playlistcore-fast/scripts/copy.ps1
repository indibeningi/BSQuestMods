param([ValidateSet('1.40.8','1.45.3')][string]$gameVersion='1.40.8', [string]$Serial, [switch]$clean)
$ErrorActionPreference = 'Stop'
$workspace = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
$installer = Join-Path $workspace 'scripts/install_all.py'
if (-not (Test-Path -LiteralPath $installer)) { throw 'Use the generated QMOD in a mod manager, or run this helper from the BSQuestMods workspace.' }
$buildArgs = @((Join-Path $PSScriptRoot 'build_fast.py'), '--game-version', $gameVersion)
if ($clean) { $buildArgs += '--clean' }
& python @buildArgs
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
$installArgs = @($installer, '--project', 'playlistcore-fast', '--skip-helpers')
if ($Serial) { $installArgs += @('--serial', $Serial) }
& python @installArgs
exit $LASTEXITCODE
