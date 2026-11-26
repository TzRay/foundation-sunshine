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
    [IO.File]::WriteAllText($testState,$body)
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
public static class LocalMatReviewPublisher {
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
        $thread=[LocalMatReviewPublisher]::Publish($request,$ack,$testState,$body.Replace('ms":1','ms":2'))
        $state=Wait-MatManager $applied ready $testState
        if ($state.updated_ms -ne 2 -or !$thread.Join(3000)) { throw 'Published manager state or request acknowledgement was stale' }
    } finally { $request.Dispose(); $ack.Dispose() }
}
Write-Host 'PASS retained DLL, occupied executable rollback, pending recovery, Inno marker, mixed-case inventory, relative paths and configuration'
