param(
    [Parameter(Mandatory)][string]$Build,
    [Parameter(Mandatory)][string]$ApprovedManifest,
    [Parameter(Mandatory)][string]$PreviousManifest,
    [string]$HostPackage,
    [string]$InstallRoot = (Join-Path ([Environment]::GetFolderPath('ProgramFiles')) 'Sunshine'),
    [string]$AudioSink,
    [ValidateSet('bed','native','objects','applied')][string]$Source='bed',
    [switch]$VerifyRunning,
    [string]$Python,
    [ValidateRange(5,1800)][int]$VerifySeconds=60,
    [switch]$SourceTones,
    [string]$Output
)
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot/deployment.ps1"
. "$PSScriptRoot/release-files.ps1"
. "$PSScriptRoot/mat-service.ps1"
. "$PSScriptRoot/release-install.ps1"
$install = Resolve-MatPath $InstallRoot
$ApprovedManifest = Resolve-MatPath $ApprovedManifest
$PreviousManifest = Resolve-MatPath $PreviousManifest
if ($HostPackage) { $HostPackage = Resolve-MatPath $HostPackage }
Assert-MatMaintenanceLocation $install $PSScriptRoot
$fullHost = [bool]$HostPackage

$config = Join-Path $install 'config/sunshine.conf'
Assert-MatProtectedPath $config
foreach ($parent in 'tools','assets') { Assert-MatProtectedPath (Join-Path $install $parent) }
$history = Join-Path $install '.mat-releases'
Initialize-MatDeploymentDirectory $history
$lockFile = Join-Path $history 'installation.lock'
if (Test-Path -LiteralPath $lockFile) { Assert-MatProtectedPath $lockFile }
$lock = [IO.File]::Open($lockFile,'OpenOrCreate','Write','None')
try {
    $pending = Join-Path $history 'pending.txt'
    if (Test-Path -LiteralPath $pending) {
        Assert-MatProtectedPath $pending
        $unfinished = Get-Content -LiteralPath $pending -Raw -Encoding utf8
        Undo-MatInstallation $install $unfinished
        [IO.File]::Delete($pending)
    }
    $approved = Read-MatRelease $ApprovedManifest -FullHost:$fullHost
    $previous = Read-MatRelease $PreviousManifest -Baseline
    $same = $false
    try { Assert-MatRelease $install $approved -FullHost:$fullHost; $same=$true }
    catch { Assert-MatRelease $install $previous -FullHost:$fullHost }
    if (!$HostPackage -and !$same) {
        $beforeHost = @($previous.Files.Keys | Where-Object { $_ -notlike 'tools/mat-capture/*' })
        $afterHost = @($approved.Files.Keys | Where-Object { $_ -notlike 'tools/mat-capture/*' })
        if ($beforeHost.Count -ne $afterHost.Count) { throw 'Changed Web resources require -HostPackage' }
        foreach ($path in $beforeHost) {
            if ($previous.Files[$path] -ne $approved.Files[$path]) { throw "Changed $path requires -HostPackage" }
        }
    }

    if (!$Output) { $Output = Join-Path $history ([guid]::NewGuid().ToString('N')) }
    $out = Resolve-MatPath $Output
    Assert-MatProtectedPath ([IO.Path]::GetDirectoryName($out))
    if ($out.StartsWith($install+'\',[StringComparison]::OrdinalIgnoreCase) -and
        !$out.StartsWith($history+'\',[StringComparison]::OrdinalIgnoreCase)) { throw 'Keep evidence outside the changing installation units' }
    if ([IO.Path]::GetPathRoot($out) -ne [IO.Path]::GetPathRoot($install)) { throw 'Same-volume evidence directory required' }
    if (Test-Path -LiteralPath $out) { throw 'Fresh installation evidence directory required' }
    [void][IO.Directory]::CreateDirectory($out)
    Assert-MatProtectedPath $out
    $stage = Join-Path $out 'staged'
    # Also verify the supplied candidates on a repeat installation.
    Stage-MatRelease $stage $install (Resolve-Path -LiteralPath $Build).ProviderPath $HostPackage $approved
    $webMarker = Join-Path $install 'assets/web/.install-complete'
    if ((Test-Path -LiteralPath $webMarker) -and !$approved.Files.ContainsKey('assets/web/.install-complete')) {
        $file = [pscustomobject]@{path='assets/web/.install-complete'; sha256=(Get-FileHash -LiteralPath $webMarker).Hash}
        if (!(Test-MatGeneratedEntry $install $file)) { throw 'Unrecognized Inno Web completion marker' }
        [IO.File]::Copy($webMarker,(Join-Path $stage $file.path))
    }

    $running = Get-MatServiceRunning $install
    $before = [IO.File]::ReadAllBytes($config)
    $settings = Get-MatInstallSettings $config $install $running $Source $AudioSink
    if ($Python) {
        if ($settings.Source -ne 'bed') { throw 'Pipe verification needs a bed source' }
        $Python = Resolve-MatPath $Python
        Assert-MatProtectedPath $Python
        foreach ($name in 'verify-managed-bed.ps1','bed_pipe_verify.py') { Assert-MatProtectedPath (Join-Path $PSScriptRoot $name) }
        if ($SourceTones) { Assert-MatProtectedPath (Join-Path $PSScriptRoot 'bed-source-probe.exe') }
    }
    $task = Get-MatPcmTask
    if ($task) {
        $originalRelease = if ($same) { $approved } else { $previous }
        Assert-MatSavedTask $task $install $originalRelease
        Assert-MatTaskSession $task
    }
    $journal = [ordered]@{installRoot=$install; fullHost=$fullHost; running=$running; taskExisted=[bool]$task; taskRunning=$task.State -eq 'Running'
        manageTask=($settings.Source -ne 'objects' -or [bool]$task)}
    $journal.hasSwitchMarker = $true
    $journal.runtimeFiles = !$same
    $journal.taskEnabled = $task -and $task.State -ne 'Disabled'
    if ($task) { Export-ScheduledTask -TaskName $task.TaskName -TaskPath '\' | Set-Content -LiteralPath (Join-Path $out 'task.xml') -Encoding unicode }
    $baseline = if ($same) { $ApprovedManifest } else { $PreviousManifest }
    if (!$same) { Save-MatRuntime $install (Join-Path $out 'previous') $previous }
    [IO.File]::Copy($baseline,(Join-Path $out 'previous.json'))
    [IO.File]::Copy($ApprovedManifest,(Join-Path $out 'approved.json'))
    [IO.File]::WriteAllBytes((Join-Path $out 'sunshine.conf.before'),$before)
    $journal | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $out 'journal.json') -Encoding utf8
    $marker = Join-Path $out 'pending.tmp'
    [IO.File]::WriteAllText($marker,$out)
    [IO.File]::Move($marker,$pending)
    try {
        Stop-MatHost $install
        if ($task) { Suspend-MatPcmTask }
        [IO.File]::WriteAllText((Join-Path $out 'switch.ready'),'ready')
        if (!$same) { Switch-MatRelease $install $stage (Join-Path $out 'previous') $approved $previous -RuntimeOnly:(!$HostPackage) }
        Assert-MatRelease $install $approved

        foreach ($key in $settings.Changes.Keys) { Set-MatSetting $config $key $settings.Changes[$key] }
        if ($settings.Source -ne 'objects') {
            Install-MatPcmTask $install $config $out $running
        } elseif ($task) { Unregister-ScheduledTask -TaskName 'Sunshine MAT PCM' -TaskPath '\' -Confirm:$false }
        $liveCheck = $VerifyRunning -or $Python
        $result = Confirm-MatInstallation $install $settings $running $liveCheck -FullHost:$fullHost -Release $approved
        if ($Python) {
            & "$PSScriptRoot/verify-managed-bed.ps1" -Config $config -Build $PSScriptRoot -Python $Python -Output (Join-Path $out 'verification') -Seconds $VerifySeconds -SourceTones:$SourceTones
        }
        if (!$running -and ($liveCheck -or (Get-MatServiceRunning $install))) {
            Stop-MatHost $install
            if ($liveCheck -and $settings.Source -ne 'objects') { Suspend-MatPcmTask -KeepEnabled }
        }
        $result | Add-Member -NotePropertyName approvedVersion -NotePropertyValue $approved.Version
        $result | Add-Member -NotePropertyName backup -NotePropertyValue $out
        $result | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $out 'result.json') -Encoding utf8
        Publish-MatMaintenanceInventory $install (Join-Path $out 'approved.json')
        [IO.File]::Delete($pending)
    } catch {
        $failure = $_
        Undo-MatInstallation $install $out
        [IO.File]::Delete($pending)
        throw $failure
    }
    $stagePath = Resolve-MatPath $stage
    if ($stagePath -ne (Join-Path (Resolve-MatPath $out) 'staged')) { throw 'Unexpected staging directory' }
    if (Test-Path -LiteralPath $stagePath) {
        Assert-MatProtectedPath $stagePath
        try { Remove-Item -LiteralPath $stagePath -Recurse -Force }
        catch { $result | Add-Member -NotePropertyName stagedCleanupPending -NotePropertyValue $stagePath }
    }
    $result
} finally { $lock.Dispose() }
