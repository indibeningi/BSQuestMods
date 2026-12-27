# Writes the .env file from the client JSON that Google Cloud downloads. It never shows the secret.
#   pwsh ./make-env.ps1 -Client path\to\client_secret_....json
param(
    [Parameter(Mandatory)][string]$Client,
    [string]$Output = (Join-Path $PSScriptRoot '.env')
)
$ErrorActionPreference = 'Stop'
$json = Get-Content -LiteralPath $Client -Raw | ConvertFrom-Json
$values = if ($json.installed) { $json.installed } else { $json.web }
if (-not $values.client_id -or -not $values.client_secret) { throw 'That file is not a Google OAuth client.' }
$text = "GOOGLE_CLIENT_ID=$($values.client_id)`nGOOGLE_CLIENT_SECRET=$($values.client_secret)`nCLIENT_IP_HEADER=CF-Connecting-IP`n"
[IO.File]::WriteAllText($ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Output), $text)
Write-Host "Written: $Output"
