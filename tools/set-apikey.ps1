<#
.SYNOPSIS
  Sets the reader's Audiobookshelf API key over its USB console.

.DESCRIPTION
  Asks for the server address and the API key (hidden as you type), finds the reader's
  serial port, and sends "apikey <server> <key>" to its console. The key goes to the
  reader only: it is not written to a file, not echoed, and masked in what this script
  prints. The reader keeps it in its flash and restarts.

  A reader that is already signed in has its console switched off; run this on one that
  is not signed in yet (new, wrong server, revoked key), or put "console": true in
  config.json on its card first.

.EXAMPLE
  powershell -ExecutionPolicy Bypass -File tools\set-apikey.ps1
  powershell -ExecutionPolicy Bypass -File tools\set-apikey.ps1 -Port COM105
#>
param(
    [string]$Port,
    [string]$Server,
    [int]$WaitSeconds = 6
)

$ErrorActionPreference = 'Stop'

function Find-ReaderPort {
    # The T5's ESP32-S3 shows up as a "USB Serial Device" (Espressif VID 303A).
    $dev = Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue |
        Where-Object { $_.InstanceId -match 'VID_303A' -and $_.FriendlyName -match '\((COM\d+)\)' }
    $ports = @($dev | ForEach-Object { [regex]::Match($_.FriendlyName, '\((COM\d+)\)').Groups[1].Value } |
        Select-Object -Unique)
    if ($ports.Count -eq 1) { return $ports[0] }
    if ($ports.Count -gt 1) { throw "More than one reader port found ($($ports -join ', ')). Pass one with -Port." }
    throw "No reader found on USB. Plug it in (without holding BOOT), or pass -Port COMn."
}

function Read-Available($sp, [int]$seconds) {
    $end = (Get-Date).AddSeconds($seconds)
    $text = ''
    while ((Get-Date) -lt $end) {
        if ($sp.BytesToRead -gt 0) { $text += $sp.ReadExisting() } else { Start-Sleep -Milliseconds 100 }
    }
    return $text
}

if (-not $Port) { $Port = Find-ReaderPort }
if (-not $Server) { $Server = Read-Host 'Audiobookshelf address (like https://abs.example.com)' }
$Server = $Server.Trim()
if ($Server -notmatch '^https?://[^\s/]+') { throw "That doesn't look like a web address: $Server" }

$secure = Read-Host 'API key (hidden)' -AsSecureString
$bstr = [Runtime.InteropServices.Marshal]::SecureStringToBSTR($secure)
try { $key = [Runtime.InteropServices.Marshal]::PtrToStringBSTR($bstr) }
finally { [Runtime.InteropServices.Marshal]::ZeroFreeBSTR($bstr) }
$key = $key.Trim()
if ($key.Length -lt 16 -or $key -match '\s') { throw 'That does not look like an API key (one long token, no spaces).' }

$sp = New-Object System.IO.Ports.SerialPort $Port, 115200, 'None', 8, 'One'
$sp.NewLine = "`r`n"
$sp.DtrEnable = $false   # opening the port must not reset the reader
$sp.RtsEnable = $false
try {
    Write-Host "Opening $Port ..."
    $sp.Open()
    Start-Sleep -Milliseconds 300
    $null = $sp.ReadExisting()
    $sp.Write("`r`n")
    $prompt = Read-Available $sp 2
    if ($prompt -notmatch 'abs>') {
        throw "The reader's console didn't answer on $Port. It only has one when it isn't signed in: " +
              "press BOOT once if the screen is dark, or set `"console`": true in config.json on its card."
    }
    $sp.Write("apikey $Server $key`r`n")
    $reply = Read-Available $sp $WaitSeconds
    $reply = $reply.Replace($key, '<key>')
    $lines = $reply -split "`r?`n" | Where-Object { $_ -match 'key saved|usage|no server|look like|network job|abs>' }
    $lines | ForEach-Object { Write-Host $_ }
    if ($reply -match 'key saved for') {
        Write-Host 'Done. The reader restarts and checks the key as soon as it has Wi-Fi.'
        Write-Host 'If its screen freezes after the restart, press BOOT once or unplug and replug it.'
    } else {
        Write-Warning 'The reader did not confirm that it saved the key.'
        exit 1
    }
}
finally {
    $key = $null
    if ($sp.IsOpen) { $sp.Close() }
}
