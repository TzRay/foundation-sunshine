param([Parameter(Mandatory)][string]$Registration)
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot/deployment.ps1"
. "$PSScriptRoot/release-files.ps1"
$Registration = Resolve-MatPath $Registration
Assert-MatProtectedPath $Registration
$release = Get-Content -LiteralPath $Registration -Raw -Encoding utf8 | ConvertFrom-Json
& "$PSScriptRoot/install-bed.ps1" -Build $release.Build -InstallRoot $release.InstallRoot -HostPackage $release.HostPackage -Source applied -ApprovedManifest $release.ApprovedManifest -PreviousManifest $release.PreviousManifest
