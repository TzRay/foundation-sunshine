param(
    [Parameter(Mandatory)][string]$Package,
    [Parameter(Mandatory)][string]$Version,
    [Parameter(Mandatory)][string]$Output
)
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot/release-files.ps1"
if (Test-Path -LiteralPath $Output) { throw 'Choose a fresh manifest path' }
$root = (Resolve-Path -LiteralPath $Package).ProviderPath
$files = @(Get-MatReleaseFiles $root | Sort-Object path)
@{schema='sunshine-mat-release-v1'; version=$Version; files=$files} |
    ConvertTo-Json -Depth 4 | Set-Content -LiteralPath $Output -Encoding utf8
