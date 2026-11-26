param(
    [Parameter(Mandatory)][string]$Transaction,
    [string]$InstallRoot = (Join-Path ([Environment]::GetFolderPath('ProgramFiles')) 'Sunshine')
)
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot/deployment.ps1"
. "$PSScriptRoot/release-files.ps1"
. "$PSScriptRoot/mat-service.ps1"
. "$PSScriptRoot/release-install.ps1"
$install = (Resolve-Path -LiteralPath $InstallRoot).ProviderPath
Assert-MatMaintenanceLocation $install $PSScriptRoot
$out = (Resolve-Path -LiteralPath $Transaction).ProviderPath
Assert-MatProtectedPath $out
$history = Join-Path $install '.mat-releases'
$lockFile = Join-Path $history 'installation.lock'
Assert-MatProtectedPath $lockFile
$lock = [IO.File]::Open($lockFile,'Open','Write','None')
try {
    $pending = Join-Path $history 'pending.txt'
    if (Test-Path -LiteralPath $pending) {
        Assert-MatProtectedPath $pending
        if ([IO.File]::ReadAllText($pending) -ne $out) { throw 'Another installation needs recovery first' }
    } else {
        $journal = Get-Content -LiteralPath (Join-Path $out 'journal.json') -Raw | ConvertFrom-Json
        $fullHost = [bool]$journal.fullHost
        $approved = Read-MatRelease (Join-Path $out 'approved.json') -Baseline
        Assert-MatRelease $install $approved -FullHost:$fullHost
        $previous = Read-MatRelease (Join-Path $out 'previous.json') -Baseline
        Assert-MatRestoreSource $install (Join-Path $out 'previous') $previous -FullHost:$fullHost
        $marker = Join-Path $out 'rollback.tmp'
        [IO.File]::WriteAllText($marker,$out)
        [IO.File]::Move($marker,$pending)
    }
    Undo-MatInstallation $install $out
    [IO.File]::Delete($pending)
    [pscustomobject]@{result='restored'; transaction=$out}
} finally { $lock.Dispose() }
