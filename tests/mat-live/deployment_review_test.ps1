# Invoked by deployment_test.ps1 with its isolated packages and stubbed SCM.
$install = Make-Install 'locked-runtime'
$testConfig = Join-Path $install 'config/sunshine.conf'
$marker = Join-Path $install 'assets/web/.install-complete'
[IO.File]::WriteAllText($marker,'complete')
$argsHere = @{InstallRoot=$install; Build="$root/B/tools/mat-capture"; HostPackage="$root/B"; ApprovedManifest="$root/B.json"; PreviousManifest="$root/A.json"; Source='objects'}
$dll = @(Get-ChildItem "$install/tools/mat-capture/sunshine-plugin-object-tap-*.dll")[0]
$fixture.running=$false
$held = [IO.File]::Open($dll.FullName,'Open','Read','Read')
try {
    $installed = & "$kit/install-bed.ps1" @argsHere
    if (!(Test-Path -LiteralPath $dll.FullName) -or (Test-Path -LiteralPath (Join-Path $installed.backup 'staged')) -or
        [IO.File]::ReadAllText($marker) -ne 'complete') { throw 'Lost occupied DLL or Inno completion marker' }
    Assert-MatRelease $install $b -FullHost
    # Recover through the normal install entry with a durable pending marker.
    [IO.File]::WriteAllText((Join-Path $install '.mat-releases/pending.txt'),$installed.backup)
    $reinstalled = & "$kit/install-bed.ps1" @argsHere
    Assert-MatRelease $install $b -FullHost
    [void](& "$kit/restore-mat-release.ps1" -InstallRoot $install -Transaction $reinstalled.backup)
    Assert-MatRelease $install $a -FullHost
} finally { $held.Dispose() }

# A locked stable-name executable prevents replacement. The old files and a
# previously running service must be restored before returning the error.
$testConfig = Join-Path $install 'config/sunshine.conf'
Start-MatHost
$held = [IO.File]::Open((Join-Path $install 'tools/mat-capture/sunshine-audio-route.exe'),'Open','Read','Read')
try {
    Require-Failure { & "$kit/install-bed.ps1" @argsHere } 'occupied ordinary runtime file'
    if (!$fixture.running -or (Test-Path -LiteralPath (Join-Path $install '.mat-releases/pending.txt'))) { throw 'Failed switch left service stopped or recovery pending' }
    Assert-MatRelease $install $a -FullHost
} finally { $held.Dispose(); $fixture.running = $false }

Push-Location $root
try {
    if ((Resolve-MatPath '.\locked-runtime\') -ne $install -or (Read-MatRelease '.\A.json').Version -ne 'A') { throw 'Relative path does not use caller location' }
    Require-Failure { Resolve-MatPath 'Env:Path' } 'non-filesystem provider'
    Require-Failure { Assert-MatMaintenanceLocation '.\locked-runtime' (Join-Path $install 'tools/mat-capture') } 'relative install root contains fixed entry'
    Require-Failure { Assert-MatMaintenanceLocation $install '.\locked-runtime\assets\web' } 'relative maintenance entry is replaced'
    & {
        function New-Object { throw 'Fixture unexpectedly reached the task scheduler' }
        $count = @(Get-ChildItem -LiteralPath $kit -Directory).Count
        $fixture.otherService = $true
        try {
            & "$kit/register-mat-maintenance.ps1" -InstallRoot '.\locked-runtime' -Build $argsHere.Build -ApprovedManifest '.\B.json' -ApprovedSha256 ('b'*64) -PreviousManifest '.\A.json' -PreviousSha256 ('a'*64)
            throw 'Registration accepted a different service installation'
        } catch {
            if ($_.Exception.Message -ne 'Fixture service belongs to another installation') { throw }
        } finally { $fixture.otherService = $false }
        if (@(Get-ChildItem -LiteralPath $kit -Directory).Count -ne $count) { throw 'Registration wrote a profile before checking SCM ownership' }
    }
} finally { Pop-Location }
$bad = Join-Path $root 'invalid-entry.json'
foreach ($name in 'assets/web/../index.html','assets/web/CON.txt','ASSETS/WEB/INDEX.HTML') {
    $doc = Get-Content -LiteralPath "$root/A.json" -Raw | ConvertFrom-Json
    $doc.files += [pscustomobject]@{path=$name;sha256=('a'*64)}
    $doc | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath $bad -Encoding utf8
    Require-Failure { Read-MatRelease $bad } 'invalid or duplicate inventory entry'
}
$doc = Get-Content -LiteralPath "$root/A.json" -Raw | ConvertFrom-Json
foreach ($entry in $doc.files) { $entry.path=$entry.path.ToUpperInvariant() }
$doc | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath $bad -Encoding utf8
Assert-MatRestoreSource $install (Join-Path $root 'absent-backup') (Read-MatRelease $bad)

$cfg = Join-Path $root 'first-bom.conf'
[IO.File]::WriteAllText($cfg,"mat_source = bed# comment`nstream_audio = false`n",[Text.UTF8Encoding]::new($true))
$settings = Get-MatDiskSettings $cfg
if ($settings.Source -ne 'bed' -or $settings.Audio) { throw 'Initial BOM or trimmed/commented value differs' }
Require-Failure { Set-MatSetting $cfg audio_sink 'unrepresentable#sink' } 'literal comment in sink name'

& {
    # Task XML paths are native Windows paths. The only protected paths in
    # this fixture are virtual lookups, with independently computed hashes.
    $captureHash = $a.Files['tools/mat-capture/sunshine-plugin-mat-capture.exe']
    $workerPath = @($a.Files.Keys | Where-Object { $_ -like 'tools/mat-capture/sunshine-sonic-mat-worker-*.dll' })[0]
    $workerHash = $a.Files[$workerPath]
    $dir = [IO.Path]::Combine([Environment]::GetFolderPath('ProgramFiles'),'SunshineSonicMatLive',$captureHash)
    $registered = [IO.Path]::Combine($dir,'sunshine-plugin-mat-capture.exe')
    $worker = [IO.Path]::Combine($dir,('sunshine-sonic-mat-worker-'+$workerHash+'-'+$captureHash.Substring(0,16)+'.dll'))
    $state = [IO.Path]::Combine([Environment]::GetFolderPath('CommonApplicationData'),'Sunshine','MAT')
    $argsLine = '--supervise-bed "{0}" "{1}" "{2}"' -f $testConfig,$state,$worker
    $task = [pscustomobject]@{TaskName='Sunshine MAT PCM';State='Ready'; Actions=@(@{Execute=$registered;Arguments=$argsLine})}
    function Assert-MatProtectedPath($Path) { if ($Path -notin $registered,$worker) { throw 'Unexpected virtual protected path' } }
    function Get-FileHash($LiteralPath) {
        if ($LiteralPath -eq $registered) { return @{Hash=$captureHash} }
        if ($LiteralPath -eq $worker) { return @{Hash=$workerHash} }
        if (!$LiteralPath.StartsWith($fixtureRoot+'\',[StringComparison]::OrdinalIgnoreCase)) { throw 'Non-fixture hash requested' }
        Microsoft.PowerShell.Utility\Get-FileHash -LiteralPath $LiteralPath
    }
    function Get-ScheduledTask { return $task }
    Assert-MatSavedTask $task $install $a
    foreach ($kind in 'bed','native') {
        $result = & "$src/verify-install.ps1" -InstallRoot $install -Source $kind -ExpectedFiles $a.Files -Offline
        if (!$result.installationMatchesTask -or $result.components.Count -ne 4) { throw 'Offline task component identity' }
    }
    function Get-CimInstance { [pscustomobject]@{ExecutablePath=$registered; CommandLine=$argsLine; SessionId=([Diagnostics.Process]::GetCurrentProcess().SessionId+1)} }
    $task.State='Running'
    Require-Failure { Assert-MatTaskSession $task } 'cross-session drain before any state change'
}

& {
    $tx = [IO.Directory]::CreateDirectory((Join-Path $root 'quiescence-failure')).FullName
    [IO.File]::Copy("$root/A.json",(Join-Path $tx 'previous.json'))
    @{installRoot=$install;hasSwitchMarker=$true;running=$true;taskExisted=$true;taskEnabled=$true;taskRunning=$true} |
        ConvertTo-Json | Set-Content (Join-Path $tx 'journal.json') -Encoding utf8
    $task = @{State='Disabled'}
    $fixture.running = $false
    function Get-MatPcmTask { $task }
    function Enable-ScheduledTask { $task.State='Ready' }
    function Start-ScheduledTask { $task.State='Running' }
    function Suspend-MatPcmTask { throw 'Drain must not be repeated after the pre-switch failure' }
    Undo-MatInstallation $install $tx
    if (!$fixture.running -or $task.State -ne 'Running') { throw 'Quiescence rollback did not restore original operating state' }
    $fixture.running=$false
}

& {
    . "$src/mat-service.ps1"
    $testState = Join-Path $root 'manager-rotation.json'
    $applied=@{Id=42;Created=1924;Source='bed'}
    $body='{"applied_host_pid":42,"applied_host_created":1924,"source":"bed","updated_ms":1,"state":"ready"}'
    $eventBase='Local\SunshineTestManager-'+[guid]::NewGuid().ToString('N')
    $request=[Threading.EventWaitHandle]::new($false,'AutoReset',($eventBase+'-req'))
    $ack=[Threading.EventWaitHandle]::new($false,'AutoReset',($eventBase+'-ack'))
    function Get-ScheduledTask { @{State='Running'} }
    $open = ${function:Open-MatControlEvent}
    function Open-MatControlEvent($Name,$Rights) {
        $suffix = if ($Name.EndsWith('Request')) { '-req' } else { '-ack' }
        & $open ($eventBase+$suffix) $Rights
    }
    Add-Type -TypeDefinition @'
using System.IO;
using System.Threading;
using System.ComponentModel;
using System.Runtime.InteropServices;
using Microsoft.Win32.SafeHandles;
public static class LocalMatReviewPublisher {
    [DllImport("kernel32.dll", SetLastError=true)]
    private static extern bool SetFileInformationByHandle(SafeFileHandle handle, int infoClass, ref byte deleteFile, int size);
    public static void MarkDeletePending(FileStream record) {
        const int FileDispositionInfo = 4;
        byte deleteFile = 1;
        if (!SetFileInformationByHandle(record.SafeFileHandle, FileDispositionInfo, ref deleteFile, 1)) {
            throw new Win32Exception(Marshal.GetLastWin32Error());
        }
    }
    public static Thread Publish(EventWaitHandle request, EventWaitHandle ack, string path, string text) {
        var worker = new Thread(() => {
            if (request.WaitOne(3000)) {
                File.WriteAllText(path + ".new", text);
                File.Replace(path + ".new", path, path + ".old");
                ack.Set();
            }
        });
        worker.Start();
        return worker;
    }
}
'@
    try {
        $held=[IO.FileStream]::new($testState,[IO.FileMode]::CreateNew,[IO.FileAccess]::ReadWrite,[IO.FileShare]'ReadWrite,Delete',4096,[IO.FileOptions]::DeleteOnClose)
        try {
            [LocalMatReviewPublisher]::MarkDeletePending($held)
            try {
                [IO.File]::Open($testState,'Open','Read','ReadWrite,Delete').Dispose()
                throw 'Private delete-pending file unexpectedly opened'
            } catch [UnauthorizedAccessException] {}
            if (Read-MatManager $testState $applied) { throw 'A delete-pending publication returned a state' }
        } finally { $held.Dispose() }
        [IO.File]::WriteAllText($testState,'{invalid')
        Require-Failure { Read-MatManager $testState $applied } 'invalid JSON from opened publication'
        [IO.File]::WriteAllText($testState,$body)
        $thread=[LocalMatReviewPublisher]::Publish($request,$ack,$testState,$body.Replace('ms":1','ms":2'))
        $state=Wait-MatManager $applied ready $testState
        if ($state.updated_ms -ne 2 -or !$thread.Join(3000)) { throw 'Published manager state or request acknowledgement was stale' }
    } finally { $request.Dispose(); $ack.Dispose() }
}
Write-Host 'PASS retained DLL, occupied executable rollback, pending recovery, Inno marker, mixed-case inventory, relative paths and configuration'

& {
    . "$src/release-install.ps1"
    $task = [pscustomobject]@{State='Running';Actions=@(@{Execute=$inertCapture})}
    function Get-MatPcmTask { return $task }
    function Disable-ScheduledTask { throw 'Verification disabled the task' }
    function Get-CimInstance {
        if ($stop.WaitOne(0)) { $task.State='Ready' }
        if ($task.State -eq 'Running') { return @{ExecutablePath=$inertCapture;CommandLine='fixture --supervise-bed fixture'} }
    }
    $privateStopName = 'Local\SunshineTestStop-'+[guid]::NewGuid().ToString('N')
    $stop = [Threading.EventWaitHandle]::new($false,'AutoReset',$privateStopName)
    $open = ${function:Open-MatControlEvent}
    function Open-MatControlEvent($Name,$Rights) {
        if ($Name -ne 'Local\SunshineMatLiveManagerStop' -or $Rights -ne 'Modify') { throw 'Unexpected manager stop event' }
        & $open $privateStopName $Rights
    }
    try {
        Suspend-MatPcmTask -KeepEnabled
        if ($task.State -ne 'Ready') { throw 'The previously running manager is still active' }
        Suspend-MatPcmTask -KeepEnabled
        if ($stop.WaitOne(0)) { throw 'An idle manager received a stop request' }
    } finally { $stop.Dispose() }
}

& {
    # Native verification and the optional bed pipe check use the same temporary
    # host lifetime. The stub checks the active manager without opening audio.
    [IO.File]::WriteAllText((Join-Path $kit 'bed_pipe_verify.py'),'# private fixture')
    [IO.File]::WriteAllText((Join-Path $kit 'verify-managed-bed.ps1'),@'
param($Config,$Build,$Python,$Output,$Seconds,[switch]$SourceTones)
if (!$fixture.running -or !$fixture.managerRunning) { throw 'Pipe check ran outside the temporary host/manager lifetime' }
$fixture.ranPipeCheck=$true
'@)
    foreach ($source in 'native','bed','objects') {
        $install=Make-Install "offline-verification-$source"
        $testConfig=Join-Path $install 'config/sunshine.conf'
        $argsHere=@{InstallRoot=$install; Build="$root/C/tools/mat-capture"; ApprovedManifest="$root/C.json"; PreviousManifest="$root/A.json"; Source=$source}
        $fixture.running=$false; $fixture.managerRunning=$false; $fixture.taskEnabled=$false
        if ($source -eq 'bed') { $argsHere.Python=$inertCapture } else { $argsHere.VerifyRunning=$true }
        $result=& "$kit/install-bed.ps1" @argsHere
        if ($result.result -ne 'verified-running' -or $fixture.running -or $fixture.managerRunning -or
            $fixture.taskEnabled -ne ($source -ne 'objects')) { throw "Temporary $source verification left incorrect service/task state" }
    }
    if (!$fixture.ranPipeCheck) { throw 'Bed pipe verification was skipped' }
}

& {
    $install=Make-Install 'retry-capture-drain'
    $testConfig=Join-Path $install 'config/sunshine.conf'
    $argsHere=@{InstallRoot=$install; Build="$root/C/tools/mat-capture"; ApprovedManifest="$root/C.json"; PreviousManifest="$root/A.json"; Source='objects'}
    $fixture.running=$false
    $pending=Join-Path $install '.mat-releases/pending.txt'
    $fail=$env:SUNSHINE_TEST_CAPTURE_DRAIN_LOG+'.fail'
    [IO.File]::WriteAllText($fail,'fixture')
    try {
        Require-Failure { & "$kit/install-bed.ps1" @argsHere } 'installed capture did not drain'
        Assert-MatRelease $install $a
        if (Test-Path -LiteralPath $pending) { throw 'Failed pre-switch drain left a pending update' }
    } finally { [IO.File]::Delete($fail) }
    $updated=& "$kit/install-bed.ps1" @argsHere
    [IO.File]::WriteAllText($fail,'fixture')
    try {
        Require-Failure { & "$kit/restore-mat-release.ps1" -InstallRoot $install -Transaction $updated.backup } 'capture did not drain before rollback'
        Assert-MatRelease $install (Read-MatRelease "$root/C.json")
        if ([IO.File]::ReadAllText($pending) -ne $updated.backup) { throw 'Interrupted rollback lost the pending transaction' }
    } finally { [IO.File]::Delete($fail) }
    [void](& "$kit/restore-mat-release.ps1" -InstallRoot $install -Transaction $updated.backup)
    Assert-MatRelease $install $a
    if (Test-Path -LiteralPath $pending) { throw 'Successful recovery left a pending transaction' }
}
Write-Host 'PASS registration preflight, enabled idle manager, denied publication retry, stopped component update and durable rollback drain'
