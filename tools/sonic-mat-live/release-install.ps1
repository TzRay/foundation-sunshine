function Get-MatPcmTask {
    Get-ScheduledTask -TaskPath '\' | Where-Object TaskName -eq 'Sunshine MAT PCM'
}
function Install-MatPcmTask([string]$Install,[string]$Config,[string]$Output) {
    $capture = Join-Path $Install 'tools/mat-capture/sunshine-plugin-mat-capture.exe'
    & $capture --install-bed $Config --log (Join-Path $Output 'capture-install.log') | Out-Host
    if ($LASTEXITCODE) { throw "MAT manager installation failed ($LASTEXITCODE)" }
}
function Assert-MatSavedTask($Task,[string]$Install,$Release) {
    $actions = @($Task.Actions)
    $exe = 'sunshine-plugin-mat-capture.exe'
    $sha = $Release.Files['tools/mat-capture/'+$exe]
    if (!$sha -or $actions.Count -ne 1) { throw 'Previous MAT task has no independently approved capture executable' }
    $dir = Join-Path ([Environment]::GetFolderPath('ProgramFiles')) "SunshineSonicMatLive/$sha"
    $image = Join-Path $dir $exe
    Assert-MatProtectedPath $image
    if ($actions[0].Execute.Trim('"') -ne $image -or (Get-FileHash -LiteralPath $image).Hash -ne $sha) {
        throw 'Previous MAT task does not match the approved baseline'
    }
    $config = Join-Path $Install 'config/sunshine.conf'
    $stateDir = Join-Path ([Environment]::GetFolderPath('CommonApplicationData')) 'Sunshine/MAT'
    foreach ($path in $Release.Files.Keys | Where-Object { $_ -like 'tools/mat-capture/sunshine-sonic-mat-worker-*.dll' }) {
        $workerHash = $Release.Files[$path]
        $worker = Join-Path $dir ("sunshine-sonic-mat-worker-{0}-{1}.dll" -f $workerHash,$sha.Substring(0,16))
        if ($actions[0].Arguments -eq ('--supervise-bed "{0}" "{1}" "{2}"' -f $config,$stateDir,$worker)) {
            Assert-MatProtectedPath $worker
            if ((Get-FileHash -LiteralPath $worker).Hash -eq $workerHash) { return }
        }
    }
    throw 'Previous MAT task does not select an approved worker and configuration'
}
function Suspend-MatPcmTask {
    $task = Get-MatPcmTask
    if (!$task) { return }
    # Disable logon/restart triggers while files are changing. The manager drains
    # the capture child through its normal stop event.
    Disable-ScheduledTask -InputObject $task | Out-Null
    $deadline = [DateTime]::UtcNow.AddSeconds(25)
    $image = @($task.Actions)[0].Execute.Trim('"')
    do {
        $manager = Get-CimInstance Win32_Process -Filter "Name='sunshine-plugin-mat-capture.exe'" |
            Where-Object { $_.ExecutablePath -eq $image -and $_.CommandLine -match '(?:^|\s)--supervise-bed\s' }
        if (!$manager -and (Get-MatPcmTask).State -ne 'Running') { break }
        try {
            $event = [Threading.EventWaitHandle]::OpenExisting('Local\SunshineMatLiveManagerStop')
            try { [void]$event.Set() } finally { $event.Dispose() }
        } catch [Threading.WaitHandleCannotBeOpenedException] {}
        if ([DateTime]::UtcNow -ge $deadline) { throw 'Could not drain the MAT manager in this Windows session' }
        Start-Sleep -Milliseconds 200
    } while ($true)
}
function Get-MatInstallSettings([string]$Config,[string]$Install,[bool]$Running,[string]$Source,[string]$AudioSink) {
    $disk = Get-MatDiskSettings $Config
    $active = if ($Running) { Wait-MatPublication $Config $Install } else { $disk }
    $changes = @{}
    if ($Source -eq 'applied') {
        $mode = $active.Source
        $enabled = $active.Enabled
        if ($disk.Source -ne $mode) { $changes.mat_source = $mode }
        if ($disk.Enabled -ne $enabled) { $changes.mat_live = if ($enabled) { 'enabled' } else { 'disabled' } }
    } else {
        $mode = $Source
        $enabled = $true
        $changes.mat_live = 'enabled'
        $changes.mat_source = $mode
    }
    $sink = if ($AudioSink) { $AudioSink } else { $active.Sink }
    if ($disk.Sink -cne $sink) { $changes.audio_sink = $sink }
    if ($enabled -and !$disk.Audio) { throw 'stream_audio is disabled in the saved host configuration' }
    return [pscustomobject]@{ Source=$mode; Enabled=$enabled; Sink=$sink; Changes=$changes }
}
function Confirm-MatInstallation([string]$Install,$Settings,[bool]$WasRunning,[bool]$VerifyRunning,[switch]$FullHost) {
    $config = Join-Path $Install 'config/sunshine.conf'
    $verify = Join-Path $Install 'tools/mat-capture/verify-install.ps1'
    $disk = Get-MatDiskSettings $config
    if ($disk.Source -ne $Settings.Source -or $disk.Enabled -ne $Settings.Enabled -or $disk.Sink -cne $Settings.Sink) {
        throw 'Installed MAT configuration differs from the requested settings'
    }
    if (!$WasRunning -and !$VerifyRunning) {
        $identity = & $verify -InstallRoot $Install -Source $Settings.Source -Offline
        return [pscustomobject]@{result='installed-pending-first-start'; components=$identity}
    }
    Start-MatHost
    $applied = Wait-MatPublication $config $Install
    if ($applied.Source -ne $Settings.Source -or $applied.Enabled -ne $Settings.Enabled -or $applied.Sink -cne $Settings.Sink) {
        throw "Host $($applied.Id)/$($applied.Created) did not apply the intended MAT settings"
    }
    if ($applied.Source -ne 'objects') {
        $stateFile = Join-Path ([Environment]::GetFolderPath('CommonApplicationData')) 'Sunshine/MAT/manager.json'
        $state = if ($applied.Enabled) { 'ready' } else { 'disabled' }
        [void](Wait-MatManager $applied $state $stateFile)
    }
    $identity = & $verify -InstallRoot $Install -Source $applied.Source
    $result = [pscustomobject]@{result='verified-running'; host=$applied; components=$identity}
    if ($FullHost) { $result | Add-Member -NotePropertyName serviceWrapper -NotePropertyValue (Get-MatRunningWrapperIdentity $Install) }
    return $result
}
function Undo-MatInstallation([string]$Install,[string]$Transaction) {
    Assert-MatProtectedPath $Transaction
    $previous = Read-MatRelease (Join-Path $Transaction 'previous.json') -Baseline
    $journal = Get-Content -LiteralPath (Join-Path $Transaction 'journal.json') -Raw | ConvertFrom-Json
    if ($journal.installRoot -ne $Install) { throw 'Rollback record belongs to another Sunshine installation' }
    $fullHost = [bool]$journal.fullHost
    if ($fullHost) { [void](Get-MatServiceTarget $Install) }
    Assert-MatRestoreSource $Install (Join-Path $Transaction 'previous') $previous -FullHost:$fullHost
    if (Get-MatServiceRunning) { Stop-MatHost $Install }
    elseif ($fullHost) { Wait-MatHostExit $Install }
    if ($journal.manageTask) { Suspend-MatPcmTask }
    Restore-MatRelease $Install (Join-Path $Transaction 'previous') (Join-Path $Transaction 'withdrawn') $previous -FullHost:$fullHost
    $config = Join-Path $Install 'config/sunshine.conf'
    [IO.File]::WriteAllBytes($config,[IO.File]::ReadAllBytes((Join-Path $Transaction 'sunshine.conf.before')))
    if ($journal.manageTask) {
        if ($journal.taskExisted) {
            Register-ScheduledTask -TaskName 'Sunshine MAT PCM' -TaskPath '\' -Xml ([IO.File]::ReadAllText((Join-Path $Transaction 'task.xml'))) -Force | Out-Null
            if ($journal.taskRunning) { Start-ScheduledTask -TaskName 'Sunshine MAT PCM' -TaskPath '\' }
        } elseif (Get-MatPcmTask) { Unregister-ScheduledTask -TaskName 'Sunshine MAT PCM' -TaskPath '\' -Confirm:$false }
    }
    if ($journal.running) {
        Start-MatHost
        $restored = Wait-MatPublication $config $Install
        if ($fullHost) { [void](Get-MatRunningWrapperIdentity $Install) }
        $disk = Get-MatDiskSettings $config
        if ($restored.Source -ne $disk.Source -or $restored.Enabled -ne $disk.Enabled -or $restored.Sink -cne $disk.Sink) {
            throw 'Restored host did not apply the original MAT configuration'
        }
    }
}
