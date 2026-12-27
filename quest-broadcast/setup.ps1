# Sets up Quest Broadcast from a PC, for streaming with a stream key. Open it with Setup.cmd.
# It recognises what you copy (the stream key or your channel) and saves it on the headset.
# It does not show the key, does not keep it on the PC and empties the clipboard.
#   Setup.cmd                          the usual case
#   Setup.cmd -Server rtmps://...      another server instead of YouTube
# Signing in with your YouTube account needs no PC: press "Sign in" in the headset.
param(
    [string]$Server,
    [string]$Serial,
    [string]$Adb
)
# Works with Windows PowerShell 5.1, which comes with Windows, and with PowerShell 7.
$ErrorActionPreference = 'Stop'
$OutputEncoding = New-Object Text.UTF8Encoding $false
try { [Console]::OutputEncoding = $OutputEncoding } catch { }
Add-Type -AssemblyName System.Net.Http

$game = 'com.beatgames.beatsaber'
$data = "/sdcard/ModData/$game"
$import = "$data/Configs/quest-broadcast-import.json" # The mod picks it up and deletes it.
$youtube = 'https://www.youtube.com'
$browser = 'Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/130.0 Safari/537.36'

# --- Console ---

# Returns whatever was typed. If someone pastes here, the lines must not end up as PowerShell commands.
function Read-Keys([int]$quiet) {
    if ([Console]::IsInputRedirected) { return '' }
    $all = ''
    do {
        $any = $false
        while ([Console]::KeyAvailable) { $all += [Console]::ReadKey($true).KeyChar; $any = $true }
        if ($any) { Start-Sleep -Milliseconds $quiet }
    } while ($any)
    $all
}
function Write-Color([string]$text, [string]$color) { Write-Host $text -ForegroundColor $color }
trap { Read-Keys 300 | Out-Null; Write-Color $_.Exception.Message Red; exit 1 }

# --- Headset ---

function Find-Adb {
    $places = "$env:LOCALAPPDATA\Android\Sdk\platform-tools\adb.exe", "$PSScriptRoot\platform-tools\adb.exe"
    foreach ($place in $places) { if (Test-Path -LiteralPath $place) { return $place } }
    $command = Get-Command adb.exe -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($command) { return $command.Source }
    throw "ADB is missing: it is Google's program for talking to the headset.`nDownload it from https://developer.android.com/tools/releases/platform-tools and unzip the platform-tools folder here:`n$PSScriptRoot"
}

function Find-Headset {
    $notice = ''
    while ($true) {
        $lines = @(@(& $Adb devices -l) -match '\s(device|unauthorized|offline)\b')
        # A phone may be connected too: only a headset will do.
        $ready = @($lines -match '\sdevice\b.*\bmodel:Quest')
        if ($ready) { return ($ready[0] -split '\s+')[0] }
        $new = if ($lines -match '\sunauthorized\b') { 'Put the headset on and accept "Allow USB debugging".' }
        else { "Turn the headset on and connect it to the PC with a USB data cable.`nIf it already is, enable developer mode in the Meta Horizon phone app." }
        if ($new -ne $notice) { Write-Color $new Yellow; $notice = $new }
        Start-Sleep -Seconds 2
    }
}

# No double quotes inside the command: Windows PowerShell 5.1 breaks them.
function Invoke-Headset([string]$command) { & $Adb -s $script:Serial shell $command }
function Save-Headset([string]$text, [string]$command) {
    # Through standard input: neither on the command line nor in a file on the PC.
    $text | & $Adb -s $script:Serial shell $command
    if ($LASTEXITCODE) { throw 'It could not be saved on the headset. Check that it is still on and connected, and copy it again.' }
}

function Get-Pending {
    $text = Invoke-Headset "cat $import 2>/dev/null; true" | Out-String
    $all = @{}
    try { foreach ($one in ($text | ConvertFrom-Json).PSObject.Properties) { $all[$one.Name] = $one.Value } } catch { }
    $all
}
# Added to whatever the mod has not picked up yet.
function Save-Pending([hashtable]$new) {
    $all = Get-Pending
    foreach ($name in $new.Keys) { $all[$name] = $new[$name] }
    Save-Headset ($all | ConvertTo-Json -Compress) "mkdir -p $data/Configs && cat > $import"
}

function Get-State {
    $text = Invoke-Headset ("run-as $game true 2>/dev/null && echo =access; ls $data/Modloader/*mods/libquest-broadcast.so >/dev/null 2>&1 && echo =mod; " +
        "run-as $game grep -q 'key.:.[a-zA-Z0-9]' files/quest-broadcast.json 2>/dev/null && echo =key; cat $data/Configs/quest-broadcast.json 2>/dev/null; true") | Out-String
    if ($text -notmatch '(?m)^=access') { throw 'Beat Saber is not on the headset or is not ready for mods. Do that first at https://mbf.bsquest.xyz' }
    if ($text -notmatch '(?m)^=mod') { throw 'The Quest Broadcast mod is not installed on the headset. Install it and open this program again.' }
    $pending = Get-Pending
    $channel = if ($pending.channel) { $pending.channel } elseif ($text -match '"chatChannel"\s*:\s*"([^"]+)"') { $Matches[1] }
    @{ key = [bool]($pending.key -or $text -match '(?m)^=key'); channel = "$channel"; pending = $pending.Count -gt 0 }
}

# --- YouTube ---

function Invoke-YouTube([string]$url, $body) {
    $handler = New-Object Net.Http.HttpClientHandler
    $handler.UseCookies = $false
    $handler.AllowAutoRedirect = $false
    $client = New-Object Net.Http.HttpClient $handler
    try {
        $client.Timeout = [TimeSpan]::FromSeconds(20)
        $request = New-Object Net.Http.HttpRequestMessage ([Net.Http.HttpMethod]::Post), $url
        $request.Headers.TryAddWithoutValidation('User-Agent', $browser) | Out-Null
        $request.Content = New-Object Net.Http.StringContent ($body | ConvertTo-Json -Depth 8 -Compress), ([Text.Encoding]::UTF8), 'application/json'
        $response = $client.SendAsync($request).GetAwaiter().GetResult()
        @{ code = [int]$response.StatusCode; text = $response.Content.ReadAsStringAsync().GetAwaiter().GetResult() }
    } catch { throw 'No connection to YouTube. Check your Internet and copy it again.' }
    finally { $client.Dispose() }
}

function Resolve-Channel([string]$channel) {
    if ($channel -match '(UC[\w-]{22})') { return $Matches[1] }
    $name = ($channel -replace '^.*youtube\.com/', '').TrimStart('@') -replace '[/?#].*$', ''
    $response = Invoke-YouTube "$youtube/youtubei/v1/navigation/resolve_url?prettyPrint=false" @{
        context = @{ client = @{ clientName = 'WEB'; clientVersion = '2.20261201.00.00' } }; url = "https://www.youtube.com/@$name" }
    $id = if ($response.code -eq 200) { ($response.text | ConvertFrom-Json).endpoint.browseEndpoint.browseId }
    if (-not $id) { throw "I cannot find the channel $channel on YouTube." }
    $id
}

# --- Assistant ---

function Show-State {
    Write-Host ''
    $mark = { param($done, $text, $missing) if ($done) { Write-Color "  [x] $text" Green } else { Write-Color "  [ ] $missing" Gray } }
    & $mark $true 'Headset connected'
    & $mark $state.key 'Stream key' 'Stream key'
    & $mark $state.channel "Channel: $($state.channel)" 'Your channel, to see the chat'
    Write-Host ''
}
function Show-Step {
    if (-not $state.key) {
        Write-Color 'Now, the stream key:' Cyan
        '  1. Press Enter and YouTube Studio opens in your browser.'
        '  2. Under "Stream key", press Copy.'
    } elseif (-not $state.channel) {
        Write-Color 'Now, your channel:' Cyan
        '  Copy your @name or the address of your channel page. Enter opens YouTube Studio, and that address works too.'
    } else {
        Write-Color 'All set. Press Enter to finish.' Cyan
        '  To change something, copy the new key or channel now.'
    }
    if (-not $told) { Write-Color '  You only have to copy: the program recognises it, there is no need to paste it here.' Gray; $script:told = $true }
}

# What was copied. Anything not recognised is left alone.
function Get-Copied([string]$text) {
    $text = $text.Trim()
    if ($text -cmatch '^[a-z0-9]{4}(-[a-z0-9]{4}){3,5}$') { return @{ what = 'key'; value = $text } }
    if ($text -match '^(https?://)?([a-z]+\.)?youtube\.com/channel/(UC[\w-]{22})([/?#]\S*)?$') { return @{ what = 'channel'; value = $Matches[3] } }
    if ($text -match '^((https?://)?([a-z]+\.)?youtube\.com/)?(@[\w.\-]{3,30})([/?#]\S*)?$') { return @{ what = 'channel'; value = $Matches[4] } }
}

function Use-Copied($copied) {
    switch ($copied.what) {
        'key' {
            Set-Clipboard -Value ' '
            Save-Pending @{ url = 'rtmps://a.rtmps.youtube.com:443/live2'; key = $copied.value }
            Write-Color 'Key saved.' Green
        }
        'channel' {
            if ($copied.value -eq $state.channel) { return }
            Resolve-Channel $copied.value | Out-Null
            if ($state.channel) {
                Write-Color "You copied $($copied.value). Use it instead of $($state.channel)? Press Y or N." Yellow
                do { Start-Sleep -Milliseconds 200; $answer = Read-Keys 50 } until ($answer -match '^[yn\r]$')
                if ($answer -ne 'y') { Write-Host 'Left as it was.'; return }
            }
            Save-Pending @{ channel = $copied.value }
            Write-Color 'Channel saved.' Green
        }
    }
    $script:state = Get-State
    Show-State
    Show-Step
}

Write-Color 'Quest Broadcast: set up the headset' Cyan
if (-not $Adb) { $Adb = Find-Adb }
if (-not $Serial) { $Serial = Find-Headset }

$state = Get-State
if ($Server) {
    if ($Server -notmatch '^rtmps?://\S+$') { throw 'The server must start with rtmp:// or rtmps://' }
    if ($Server -match '^rtmp:') { Write-Color 'With rtmp:// the key travels unencrypted.' Yellow }
    $hidden = Read-Host 'Key of that server (not shown while typing)' -AsSecureString
    $key = (New-Object Net.NetworkCredential '', $hidden).Password.Trim()
    if (-not $key) { throw 'No key was typed.' }
    Save-Pending @{ url = $Server; key = $key }
    $state = Get-State
}
Show-State
Show-Step
$previous = $null
while ($true) {
    Start-Sleep -Milliseconds 400
    # A lone Enter; the ones in pasted text do not count.
    if ((Read-Keys 100) -eq "`r") {
        if ($state.key -and $state.channel) { break }
        Start-Process "$youtube/livestreaming"
    }
    $text = try { Get-Clipboard -Raw } catch { $null } # Another program may be holding it.
    if (-not $text -or $text -ceq $previous) { continue }
    $previous = $text
    $copied = Get-Copied $text
    if (-not $copied) { continue }
    if ($copied.what -ne 'channel') { $sensitive = $true }
    try { Use-Copied $copied } catch { Write-Color $_.Exception.Message Red }
}
Read-Keys 300 | Out-Null
if ($state.pending) { 'For the mod to pick it up, open Beat Saber and go into Quest Broadcast.' }
if ($sensitive -and (Get-ItemProperty 'HKCU:\Software\Microsoft\Clipboard' -ErrorAction SilentlyContinue).EnableClipboardHistory) {
    'Windows keeps a history of what you copy: press Win + V and delete the key from there.'
}
