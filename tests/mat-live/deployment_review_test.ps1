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

& {
    # Use the current PowerShell process as the benign, resolvable manager image.
    . "$src/mat-service.ps1"
    $here = [Diagnostics.Process]::GetCurrentProcess()
    $applied = @{Id=51;Created=52;Source='bed'}
    $path = Join-Path $root 'identity-read.json'
    $record = @{applied_host_pid=51;applied_host_created=52;source='bed';manager_pid=$PID;manager_created=$here.StartTime.ToFileTimeUtc()}
    [IO.File]::WriteAllText($path,($record | ConvertTo-Json))
    $held = [IO.File]::Open($path,'Open','Read','None')
    try {
        # Release the actual exclusive handle only after observing one failed production read.
        $read = ${function:Read-MatManager}
        function Read-MatManager($Path,$Applied) {
            $current = & $read $Path $Applied
            if (!$current -and $held.CanRead) { $held.Dispose() }
            return $current
        }
        if ((Wait-MatManagerImage $path $applied $here.MainModule.FileName) -ne $here.MainModule.FileName -or $held.CanRead) {
            throw 'The online identity recheck did not recover from a sharing violation'
        }
    } finally { $held.Dispose() }
    foreach ($case in 'missing','wrong-created','wrong-pid') {
        if ($case -eq 'missing') { [IO.File]::Delete($path) }
        else {
            if ($case -eq 'wrong-created') { $record.manager_created++ }
            else { $record.manager_created=$here.StartTime.ToFileTimeUtc(); $record.manager_pid=[uint32]::MaxValue }
            [IO.File]::WriteAllText($path,($record | ConvertTo-Json))
        }
        $timer = [Diagnostics.Stopwatch]::StartNew()
        Require-Failure { Wait-MatManagerImage $path $applied $here.MainModule.FileName } $case
        if ($timer.Elapsed.TotalSeconds -lt 5 -or $timer.Elapsed.TotalSeconds -gt 7) { throw "Unbounded or premature identity timeout: $case" }
    }
}
Write-Host 'PASS manager image after NTFS sharing violation, permanent absence, wrong PID and wrong process lifetime'

& {
    . "$src/mat-service.ps1"
    $callerSid = [Security.Principal.WindowsIdentity]::GetCurrent().User.Value
    $callerSession = [Diagnostics.Process]::GetCurrentProcess().SessionId
    Require-Failure { Assert-MatTaskCaller @{Principal=@{UserId='S-1-0-0'}} } 'another interactive account'
    $call = @{}
    $registered = [pscustomobject]@{}
    $registered | Add-Member ScriptMethod RunEx { param($ArgsValue,$Flags,$Session,$User) $call.flags=$Flags; $call.session=$Session; $call.user=$User }
    $folder = [pscustomobject]@{}
    $folder | Add-Member ScriptMethod GetTask { param($Name) if ($Name -ne 'Sunshine MAT PCM') { throw 'Unknown fake task' }; return $registered }
    $scheduler = [pscustomobject]@{}
    $scheduler | Add-Member ScriptMethod Connect { }
    $scheduler | Add-Member ScriptMethod GetFolder { param($Name) if ($Name -ne '\') { throw 'Unknown fake task folder' }; return $folder }
    function New-Object($ComObject) { if ($ComObject -ne 'Schedule.Service') { throw 'Unknown COM stub' }; return $scheduler }
    $sameUser = @{Principal=@{UserId=$callerSid}}
    if ($callerSession -eq 0) { Require-Failure { Assert-MatTaskCaller $sameUser } 'noninteractive session' }
    else { Assert-MatTaskCaller $sameUser }
    Start-MatTaskInCurrentSession
    if ($call.flags -ne 12 -or $call.session -ne $callerSession -or $call.user -ne $callerSid) { throw 'Task did not request the specific account and terminal session' }
}
Write-Host 'PASS task launch bound to caller SID and session, wrong task principal rejected'

& {
    $install = Make-Install 'inno-overwrite'
    $exe = Join-Path $install 'tools/mat-capture/sunshine-plugin-mat-capture.exe'
    Copy-Item -LiteralPath "$src/save-inno-mat-inventory.ps1" -Destination $kit
    function Write-PinnedImage($Release) {
        $strings = foreach ($key in $Release.Files.Keys | Where-Object { $_ -like '*.dll' }) {
            [IO.Path]::GetFileName($key); $Release.Files[$key]
        }
        [IO.File]::WriteAllText($exe,([char]0+($strings -join ([string][char]0))+[char]0),[Text.Encoding]::Unicode)
    }
    Copy-Item -LiteralPath "$src/verify-install.ps1" -Destination $kit -Force
    function Check-Standalone { & "$kit/verify-install.ps1" -InstallRoot $install -Offline -Source objects }
    function Inventory($Action,$PackageHashes,$Approval,[switch]$CommittedNoMat) {
        & "$kit/save-inno-mat-inventory.ps1" -InstallRoot $install -Action $Action -PackageHashes $PackageHashes -PreviousManifestSha256 $Approval -CommittedNoMat:$CommittedNoMat
    }
    function Get-ScheduledTask { return $separateTask }
    $history = Join-Path $install '.mat-releases'
    $catalog = Join-Path $history 'inno'
    Write-PinnedImage $a
    Inventory Trust
    if (Test-Path $history) { throw 'Preparation wrote a persistent MAT inventory' }
    Inventory Retain
    Inventory Restore
    if (@(Get-ChildItem $catalog -File).Count) { throw 'Aborted update left a receipt' }
    Inventory Retain
    Inventory Finish
    Inventory Retain
    if ((Check-Standalone).components.Count -ne 4) { throw 'Same-version native Inno identity' }
    $c = Read-MatRelease "$root/C.json"
    Copy-Item "$root/C/*" -Destination $install -Force -Recurse
    Write-PinnedImage $c
    $c.Files['tools/mat-capture/sunshine-plugin-mat-capture.exe'] = (Get-FileHash $exe).Hash.ToLowerInvariant()
    if ((Check-Standalone).components.Count -ne 4) { throw 'Inno upgrade with both versions resident' }
    Assert-MatRelease $install $c
    $fixture.untrustedParent = $install
    try {
        Require-Failure { Check-Standalone } 'untrusted parent of the historical receipt'
        Require-Failure { Inventory Trust } 'old installation ACLs before any hardening'
    } finally { $fixture.untrustedParent = $null }
    $fixture.customAclPath = Split-Path $install
    try {
        $fixture.customDacl = 'D:(A;;FA;;;BA)(A;;0x6;;;BU)'
        Inventory Trust # Existing protected child; only new siblings can be created.
        foreach ($right in '0x40','0x10000','0x40000','0x80000','0x100') {
            $fixture.customDacl = 'D:(A;;FA;;;BA)(A;;'+$right+';;;BU)'
            Require-Failure { Inventory Trust } "custom ancestor permits replacement or metadata changes: $right"
        }
        $fixture.customDacl = 'D:(A;;FA;;;BA)(A;;0x6;;;BU)'
        foreach ($protected in $install,$history,$catalog) {
            $fixture.customAclPath = $protected
            Require-Failure { Inventory Trust } 'untrusted content creation inside installation or authority'
        }
    } finally { $fixture.customAclPath = $null }
    $volumeRoot = [IO.Path]::GetPathRoot($install)
    $modify = 'D:(A;;FA;;;BA)(A;;0x1301bf;;;AU)'
    try {
        $fixture.customDacl = $modify
        $fixture.customAclPath = $volumeRoot
        $fixture.volumeMapping = @{Drive='\Device\HarddiskVolume12';Volume='\Device\HarddiskVolume12';Mounted=$true;FixedNtfs=$true}
        Inventory Trust
        Require-Failure { Assert-MatInventoryPath $volumeRoot $volumeRoot } 'installation itself allows user writes'
        $fixture.customAclPath = Split-Path $install
        Require-Failure { Inventory Trust } 'non-root ancestor has identical Modify grant'
        $fixture.customAclPath = $volumeRoot
        foreach ($right in '0x40','0x40000','0x80000','GA') {
            $fixture.customDacl = 'D:(A;;FA;;;BA)(A;;'+$right+';;;AU)'
            Require-Failure { Inventory Trust } "unsafe volume root grant $right"
        }
        $fixture.customDacl = $modify
        $fixture.volumeMapping.FixedNtfs = $false
        Require-Failure { Inventory Trust } 'special root policy on a different file system'
        $fixture.volumeMapping.FixedNtfs = $true
        $fixture.volumeMapping.Mounted = $false
        Require-Failure { Inventory Trust } 'unregistered drive letter for a real volume'
        $fixture.volumeMapping.Mounted = $true
        foreach ($target in '\??\C:\folder','\Device\Mup\server\share','\Device\HarddiskVolume12\folder','\Device\HarddiskVolume11','') {
            $fixture.volumeMapping.Drive = $target
            Require-Failure { Inventory Trust } 'aliased, network or unknown drive target'
        }
    } finally { $fixture.customAclPath = $null; $fixture.volumeMapping = $null }
    Write-Host 'PASS NTFS volume-root Modify, same ACL below root, child delete, ACL ownership, non-NTFS, SUBST, network and unregistered letter models'
    $extra = 'unregistered library'
    $tmp = Join-Path $root 'inno-unknown.inert'
    [IO.File]::WriteAllText($tmp,$extra)
    $foreign = 'sunshine-sonic-mat-worker-'+(Get-FileHash $tmp).Hash.Substring(0,16)+'.dll'
    $unknown = Join-Path (Split-Path $exe) $foreign
    [IO.File]::Copy($tmp,$unknown)
    Require-Failure { Inventory Retain } 'unrecognized old library must not gain a receipt'
    Require-Failure { Check-Standalone } 'unregistered library with a correct content-based filename'
    Require-Failure { Assert-MatRelease $install $c } 'unknown library in full installed inventory'
    if ([IO.File]::ReadAllText($unknown) -ne $extra) { throw 'The Inno inventory changed an unrelated library' }
    [IO.File]::Delete($unknown)
    Inventory Retain
    Inventory Finish
    $prefix='tools/mat-capture/'
    $catalogNames=@('sunshine-plugin-mat-capture.exe','sunshine-audio-route.exe','verify-install.ps1','mat-service.ps1','LICENSE.MinHook.txt')
    $packageDigests=@(foreach($name in $catalogNames){$c.Files[$prefix+$name]})
    foreach($role in 'sunshine-plugin-object-tap','sunshine-sonic-mat-worker'){
        $key=@($c.Files.Keys | Where-Object { $_ -like "$prefix$role-*.dll" })[0]
        $packageDigests+=$c.Files[$key]
    }
    $hashes=$packageDigests -join ','
    Require-Failure { Inventory Park } 'no prior full inventory for removal'
    $separateTask = @{TaskName='Sunshine MAT PCM';State='Ready';Actions=@(@{Arguments=('--supervise-bed "'+(Join-Path $install 'config/sunshine.conf')+'" "state" "worker"')})}
    Require-Failure { Inventory Park $hashes } 'enabled manager still registered for this host'
    if (!(Test-Path $exe)) { throw 'Refused no-MAT installation lost the active runtime' }
    $separateTask.State = 'Disabled'
    Inventory Image $hashes
    Require-Failure { Inventory Image (('0'*64)+$hashes.Substring(64)) } 'old image differs before the drain command'
    [IO.File]::Copy($tmp,$unknown)
    Require-Failure { Inventory Park $hashes } 'cannot move an unknown file into the previous release'
    [IO.File]::Delete($unknown)
    $held=[IO.File]::Open($exe,'Open','Read','Read')
    try { Require-Failure { Inventory Park $hashes } 'occupied verified runtime must remain in place' }
    finally { $held.Dispose() }
    if (!(Test-Path $exe)) { throw 'Failed removal lost the original capture' }
    Inventory Park $hashes
    if (Test-Path (Split-Path $exe)) { throw 'No-MAT upgrade left active helpers' }
    Inventory Restore
    Assert-MatRelease $install $c
    $legacy=Get-Content "$root/C.json" -Raw | ConvertFrom-Json
    ($legacy.files | Where-Object path -eq ($prefix+'sunshine-plugin-mat-capture.exe')).sha256=$c.Files[$prefix+'sunshine-plugin-mat-capture.exe']
    $manifest=Join-Path $history 'inno-previous.json'
    @{schema='sunshine-mat-release-v1';files=@($legacy.files[0])} | ConvertTo-Json -Depth 5 | Set-Content $manifest -Encoding utf8
    Require-Failure { Inventory Image '' ((Get-FileHash $manifest).Hash) } 'independently digested but incomplete approval'
    $legacy | ConvertTo-Json -Depth 5 | Set-Content $manifest -Encoding utf8
    $approval=(Get-FileHash $manifest).Hash
    Require-Failure { Inventory Park '' ('0'*64) } 'incorrect external previous-manifest digest'
    Inventory Park '' $approval
    Inventory Recover '' $approval
    Assert-MatRelease $install $c
    Inventory Park '' $approval
    [IO.File]::Delete((Join-Path $kit 'inno-mat-change.txt')) # fresh Setup process after abrupt exit
    Require-Failure { Inventory Recover -CommittedNoMat } 'registered ordinary package lacks approval for parked files'
    if ((Test-Path (Split-Path $exe)) -or !(Test-Path (Join-Path $history 'inno-disabled.pending'))) { throw 'Unverified parked runtime changed after committed ordinary update' }
    Inventory Recover '' $approval -CommittedNoMat
    $backup=@(Get-ChildItem $history -Directory -Filter 'inno-disabled-*')
    if ($backup.Count -ne 1 -or (Test-Path (Split-Path $exe))) { throw 'Verified no-MAT archive not committed' }
    [IO.Directory]::Move($backup[0].FullName,(Split-Path $exe))
    Write-PinnedImage $a
    if ((Check-Standalone).components.Count -ne 4) { throw 'Inno downgrade with both versions resident' }
    $oldKey = @($a.Files.Keys | Where-Object { $_ -like '*object-tap-*.dll' })[0]
    $oldDll = Join-Path $install $oldKey
    [IO.File]::WriteAllText($oldDll,'different bytes under the original pinned name')
    Require-Failure { Inventory Retain } 'altered pinned library during Inno upgrade'
    if ([IO.File]::ReadAllText($oldDll) -ne 'different bytes under the original pinned name') { throw 'The inventory modified the rejected library' }
    [IO.File]::WriteAllBytes($exe,[byte[]]@(120,121,122))
    Require-Failure { Inventory Retain } 'undecodable legacy pin set cannot authorize files'
}
Write-Host 'PASS protected full and legacy Inno inventories, MAT-to-MAT, no-MAT park/rollback/interruption/commit, foreign file, busy file, tainted DLL and untrusted parent'

& {
    $install = Make-Install 'inno-after-maintenance'
    $prefix='tools/mat-capture/'
    function RegistryHashes($Release) {
        $digests = foreach ($key in 'sunshine-plugin-mat-capture.exe','sunshine-audio-route.exe','verify-install.ps1','mat-service.ps1','LICENSE.MinHook.txt','sunshine-plugin-object-tap-*.dll','sunshine-sonic-mat-worker-*.dll') {
            $path = @($Release.Files.Keys | Where-Object { $_ -like ($prefix+$key) })[0]
            $Release.Files[$path]
        }
        return $digests -join ','
    }
    function Native($Action,$Registry,$Approval) {
        & "$kit/save-inno-mat-inventory.ps1" -InstallRoot $install -Action $Action -PackageHashes $Registry -PreviousManifestSha256 $Approval
    }
    function Get-ScheduledTask { return }
    $fixture.running=$false
    $old = RegistryHashes $a
    $maint = & "$kit/install-bed.ps1" -InstallRoot $install -Build "$root/B/tools/mat-capture" -HostPackage "$root/B" -ApprovedManifest "$root/B.json" -PreviousManifest "$root/A.json" -Source objects
    $mirror = Join-Path $install '.mat-releases/maintenance-current.json'
    if ((Get-FileHash $mirror).Hash -ne (Get-FileHash "$root/B.json").Hash) { throw 'Maintenance did not publish its approved input' }
    Native Trust $old
    Native Image $old
    Native Retain $old
    Native Finish $old
    Native Park $old
    Native Recover $old
    $runtime = Join-Path $install 'tools/mat-capture'
    $route = Join-Path $runtime 'sunshine-audio-route.exe'
    $bytes = [IO.File]::ReadAllBytes($route)
    try {
        [IO.File]::WriteAllText($route,'neither approved release')
        Require-Failure { Native Image $old } 'partial maintenance set cannot authorize a newer capture'
        Require-Failure { Native Park $old } 'mixed or damaged release cannot be removed'
    } finally { [IO.File]::WriteAllBytes($route,$bytes) }
    Require-Failure { Native Image $old ('0'*64) } 'explicitly wrong external approval is final'
    & "$kit/restore-mat-release.ps1" -InstallRoot $install -Transaction $maint.backup | Out-Null
    if ((Get-FileHash $mirror).Hash -ne (Get-FileHash "$root/A.json").Hash) { throw 'Rollback did not republish the approved previous input' }
    Native Image (RegistryHashes $b)
    # A later native package can supersede a leftover maintenance receipt.
    $later = Read-MatRelease "$root/C.json"
    Copy-Item -Path "$root/C/tools/mat-capture/*" -Destination $runtime -Force
    Native Image (RegistryHashes $later)
}
Write-Host 'PASS custom ancestor create-only vs replace permission, maintenance -> native on/off and recovery, whole-set refusal, approved rollback and newer native authority'
