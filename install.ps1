param([Parameter(Mandatory=$true)][string]$GamePath)
$ErrorActionPreference='Stop'
$GamePath=[IO.Path]::GetFullPath($GamePath)
if(Get-Process ROTTR,RiseTombRaiderVRHost -ErrorAction SilentlyContinue){throw 'Close Rise of the Tomb Raider before installing.'}
$expected='4DAAD0E31A0B64BF5CC079881BA254C5F5392CE506444A7F8B38C28076437C7F'
if((Get-FileHash -LiteralPath (Join-Path $GamePath 'ROTTR.exe') -Algorithm SHA256).Hash -ne $expected){throw 'Unsupported ROTTR.exe; installation cancelled.'}
$files=@('d3d11.dll','atidxx64.dll','atiadlxx.dll','RiseTombRaiderVR\RiseTombRaiderVRHost.exe')
if(!(Test-Path -LiteralPath (Join-Path $GamePath 'RiseTombRaiderVR.ini'))){$files+='RiseTombRaiderVR.ini'}
$payload=Join-Path $PSScriptRoot 'dist'
if(!(Test-Path -LiteralPath $payload -PathType Container)){$payload=$PSScriptRoot}
foreach($file in $files){if(!(Test-Path -LiteralPath (Join-Path $payload $file))){throw "Missing payload: $file"}}
$backup=Join-Path $GamePath ('RiseTombRaiderVR\backups\'+(Get-Date -Format 'yyyyMMdd-HHmmss-fff'))
New-Item -ItemType Directory -Path $backup -Force | Out-Null
$manifest=@()
foreach($file in $files){
    $destination=Join-Path $GamePath $file
    $existed=Test-Path -LiteralPath $destination
    if($existed){$saved=Join-Path $backup $file;New-Item -ItemType Directory -Path (Split-Path $saved) -Force | Out-Null;Copy-Item -LiteralPath $destination -Destination $saved}
    $manifest+=@{path=$file;existed=$existed;installedHash=(Get-FileHash -LiteralPath (Join-Path $payload $file)).Hash}
}
$manifest | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $backup 'manifest.json')
foreach($file in $files){$destination=Join-Path $GamePath $file;New-Item -ItemType Directory -Path (Split-Path $destination) -Force | Out-Null;Copy-Item -LiteralPath (Join-Path $payload $file) -Destination $destination -Force}
Set-Content -LiteralPath (Join-Path $GamePath 'RiseTombRaiderVR\last-install.txt') -Value $backup
Write-Output "Installed RiseTombRaiderVR prototype. Rollback manifest: $backup\manifest.json"
