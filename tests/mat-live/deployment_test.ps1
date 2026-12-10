param([Parameter(Mandatory)][string]$Output)
$ErrorActionPreference = 'Stop'
$root = (New-Item -ItemType Directory -Path $Output).FullName
$fixtureRoot = $root
$src = (Resolve-Path "$PSScriptRoot/../../tools/sonic-mat-live").Path
$kit = (New-Item -ItemType Directory -Path (Join-Path $root 'kit')).FullName
foreach ($name in 'deployment','release-files','release-install','mat-service','install-bed','restore-mat-release','new-release-manifest','register-mat-maintenance','deploy-approved-release') {
    Copy-Item -LiteralPath "$src/$name.ps1" -Destination $kit
}
# Shadow OS integration only in the disposable kit. Verify paths remain below
# this fixture before authorizing any filesystem operation in place of NTFS ACLs.
Add-Content -LiteralPath "$kit/deployment.ps1" -Value @'
function Assert-MatDeploymentEntry([string]$Path) {
    $full = [IO.Path]::GetFullPath($Path)
    if ((!$full.StartsWith($fixtureRoot+'\',[StringComparison]::OrdinalIgnoreCase) -and $full -ne $fixtureRoot) -or
        !(Test-Path -LiteralPath $full) -or (Get-Item -LiteralPath $full -Force).Attributes -band [IO.FileAttributes]::ReparsePoint) {
        throw "Escaped fixture: $full"
    }
}
'@
Add-Content -LiteralPath "$kit/release-files.ps1" -Value @'
function Assert-MatProtectedPath([string]$Path) { Assert-MatDeploymentEntry $Path }
$moveUnitBody = ${function:Move-MatUnit}
function Move-MatUnit([string]$From,[string]$To) {
    if ($fixture.failAfterWrapper -and $From.EndsWith('staged\assets\web')) {
        $fixture.failAfterWrapper=$false
        $fixture.sawNewWrapper = [IO.File]::ReadAllText((Join-Path $install $MatWrapper)) -eq 'service B'
        throw 'simulated switch failure after wrapper replacement'
    }
    & $moveUnitBody $From $To
}
'@
Add-Content -LiteralPath "$kit/mat-service.ps1" -Value @'
$fixtureReadVolume = ${function:Get-MatVolumeMapping}
function Get-MatVolumeMapping([string]$Root) {
    if ($fixture.volumeMapping) { return $fixture.volumeMapping }
    & $fixtureReadVolume $Root
}
function Get-Acl($LiteralPath) {
    # Model NTFS descriptors, keeping the real ACL policy and parent traversal.
    $dacl = if ($LiteralPath -eq $fixture.untrustedParent) { 'D:(A;;FA;;;BU)' }
            elseif ($LiteralPath -eq $fixture.customAclPath) { $fixture.customDacl }
            else { 'D:(A;;FA;;;BA)(A;;GRGX;;;BU)' }
    $acl = [Security.AccessControl.FileSecurity]::new()
    $acl.SetSecurityDescriptorSddlForm('O:BA'+$dacl)
    return $acl
}
function Get-MatServiceTarget([string]$InstallRoot) {
    Assert-MatDeploymentEntry $InstallRoot
    if ($fixture.otherService) { throw 'Fixture service belongs to another installation' }
    return @{ProcessId=1234}
}
function Get-MatServiceRunning { return $fixture.running }
function Get-MatWrapperProcesses([string]$InstallRoot) {
    if ($fixture.wrapperDrain -gt 0) { $fixture.wrapperDrain--; return @{Id=1234} }
    if ($fixture.running) { return [pscustomobject]@{Id=1234;StartTime=[DateTime]::FromFileTimeUtc($fixture.epoch-1)} }
}
function Get-MatHostIdentity([string]$InstallRoot) {
    if ($fixture.workerDrain -gt 0) { $fixture.workerDrain--; return @{Id=98765;Created=$fixture.epoch} }
    if ($fixture.running) { return [pscustomobject]@{Id=98765; Created=$fixture.epoch} }
}
function Start-MatHost {
    $fixture.starts++; $fixture.epoch++; $fixture.running=$true
    $settings = Get-MatDiskSettings $testConfig
    $text = '{0} "{1}" "{2}"' -f [int]$settings.Enabled,$settings.Source,$settings.Sink.Replace('\','\\').Replace('"','\"')
    [IO.File]::WriteAllText("$testConfig.mat-98765-$($fixture.epoch)",$text+[char]10)
}
function Stop-Service([string]$Name) {
    if ($Name -ne 'SunshineService' -or !$fixture.running) { throw 'Unexpected fixture stop' }
    $fixture.running=$false
}
function Get-Service([string]$Name) {
    if ($Name -ne 'SunshineService') { throw 'Unexpected fixture service name' }
    $service = [pscustomobject]@{}
    $service | Add-Member ScriptMethod WaitForStatus { param($Status,$Timeout)
        if ($Status -ne 'Stopped' -or $fixture.running) { throw 'Fixture service did not stop' }
    }
    return $service
}
function Wait-MatManager($Applied,[string]$State,[string]$StateFile) {
    if (!$fixture.running -or $Applied.Created -ne $fixture.epoch) { throw 'Stale test host' }
    $fixture.managerRunning=$true
    return @{state=$State}
}
'@
Add-Content -LiteralPath "$kit/release-install.ps1" -Value @'
function Get-MatPcmTask { return $null }
function Install-MatPcmTask([string]$Install,[string]$Config,[string]$Output,[bool]$Start) {
    $fixture.registered++
    $fixture.registrationStarted = $Start
    $fixture.managerRunning = $Start
    $fixture.taskEnabled = $true
}
function Suspend-MatPcmTask([switch]$KeepEnabled) {
    if ($KeepEnabled -and !$fixture.managerRunning) { throw 'Unexpected cleanup of an idle fixture manager' }
    $fixture.managerRunning = $false
    if (!$KeepEnabled) { $fixture.taskEnabled = $false }
}
'@
function Stop-Service { throw 'Fixture attempted a real service operation' }
function Start-Service { throw 'Fixture attempted a real service operation' }
function Get-ScheduledTask { throw 'Fixture attempted to query a real task' }
function Start-ScheduledTask { throw 'Fixture attempted a real task operation' }
function Unregister-ScheduledTask { throw 'Fixture attempted a real task operation' }
function Register-ScheduledTask { throw 'Fixture attempted a real task operation' }
. "$kit/deployment.ps1"
. "$kit/release-files.ps1"
. "$kit/release-install.ps1"
. "$kit/mat-service.ps1"
# Run the production Stop-MatHost against a private executable that accepts
# only the expected drain command. Its log is outside the approved runtime.
$compiler = Join-Path ([Environment]::GetFolderPath('Windows')) 'Microsoft.NET/Framework64/v4.0.30319/csc.exe'
$drainCommand = Join-Path $root 'Drain.cs'
$inertCapture = Join-Path $root 'Drain.exe'
$env:SUNSHINE_TEST_CAPTURE_DRAIN_LOG = Join-Path $root 'capture-drains.log'
[IO.File]::WriteAllText($drainCommand,@'
using System;
using System.IO;
class Drain {
    static int Main(string[] args) {
        if (args.Length != 1 || args[0] != "--wait-for-stop") return 2;
        var log = Environment.GetEnvironmentVariable("SUNSHINE_TEST_CAPTURE_DRAIN_LOG");
        File.AppendAllText(log, AppDomain.CurrentDomain.BaseDirectory + Environment.NewLine);
        if (File.Exists(log + ".fail")) return 3;
        return 0;
    }
}
'@)
& $compiler /nologo /target:exe "/out:$inertCapture" $drainCommand
if ($LASTEXITCODE) { throw 'Private drain fixture compilation failed' }
function Make-Package([string]$Version,[string]$WebVersion) {
    $p = Join-Path $root $Version
    $runtime = [IO.Directory]::CreateDirectory("$p/tools/mat-capture").FullName
    [void][IO.Directory]::CreateDirectory("$p/assets/web/assets")
    [IO.File]::WriteAllText("$p/sunshine.exe","host $WebVersion")
    [IO.File]::WriteAllText("$p/tools/sunshinesvc.exe","service $WebVersion")
    [IO.File]::WriteAllText("$p/assets/web/index.html","homepage $WebVersion")
    foreach ($ext in 'css','js') { [IO.File]::WriteAllText("$p/assets/web/assets/app-$WebVersion.$ext",'asset') }
    foreach ($name in Get-MatRuntimeNames) {
        if ($name -eq 'sunshine-plugin-mat-capture.exe') {
            [IO.File]::Copy($inertCapture,"$runtime/$name")
            # Keep the inert drain executable runnable but distinguish releases.
            [IO.File]::AppendAllText("$runtime/$name",$Version)
            continue
        }
        [IO.File]::WriteAllText("$runtime/$name","inert $Version $name")
        if ($name.EndsWith('.dll')) {
            $suffix = (Get-FileHash -LiteralPath "$runtime/$name").Hash.ToLowerInvariant().Substring(0,16)
            [IO.File]::Move("$runtime/$name","$runtime/$([IO.Path]::GetFileNameWithoutExtension($name))-$suffix.dll")
        }
    }
    [IO.File]::WriteAllText("$runtime/LICENSE.MinHook.txt",'notice')
    [IO.File]::WriteAllText("$runtime/mat-service.ps1",'# fixture')
    [IO.File]::WriteAllText("$runtime/verify-install.ps1",@'
param($InstallRoot,$Source,[switch]$Offline)
if ($fixture.failCheck) { $fixture.failCheck=$false; throw 'simulated runtime check failure' }
[pscustomobject]@{source=$Source; offline=[bool]$Offline}
'@)
    & "$kit/new-release-manifest.ps1" -Package $p -Version $Version -Output "$p.json"
}
Make-Package A A
Make-Package B B
Make-Package C A # runtime-only update of the host/web in A
$a = Read-MatRelease "$root/A.json"
$b = Read-MatRelease "$root/B.json"
function Require-Failure([scriptblock]$Action,[string]$Message) {
    try { & $Action | Out-Null } catch { return }
    throw "Unexpected success: $Message"
}
$fixture = @{running=$false; epoch=[long]133000000000000010; starts=0; stops=0; registered=0}
function Make-Install([string]$Name) {
    $path = Join-Path $root $Name
    Copy-Item -LiteralPath "$root/A" -Destination $path -Recurse
    [void][IO.Directory]::CreateDirectory("$path/config")
    [IO.File]::WriteAllText("$path/config/sunshine.conf","# original Ω"+[char]10,[Text.UTF8Encoding]::new($true))
    return $path
}
foreach ($hostPackage in $false,$true) {
    $version = if ($hostPackage) { 'B' } else { 'C' }
    foreach ($running in $false,$true) {
        foreach ($verify in $false,$true) {
            $install = Make-Install "matrix-$hostPackage-$running-$verify"
            $testConfig = Join-Path $install 'config/sunshine.conf'
            $original = [Convert]::ToBase64String([IO.File]::ReadAllBytes($testConfig))
            $fixture.running=$false
            if ($running) { Start-MatHost }
            $argsHere = @{InstallRoot=$install; Build="$root/$version/tools/mat-capture"; ApprovedManifest="$root/$version.json"
                PreviousManifest="$root/A.json"; Source='bed'; AudioSink='fixture $1'; VerifyRunning=$verify}
            if ($hostPackage) { $argsHere.HostPackage="$root/$version" }
            $epoch=$fixture.epoch
            $r = & "$kit/install-bed.ps1" @argsHere
            if ($fixture.registrationStarted -ne $running) { throw 'Offline registration unexpectedly started a manager' }
            $offline=!($running -or $verify)
            if ($fixture.running -ne $running -or $r.components.offline -ne $offline -or
                (!$offline -and $r.host.Created -le $epoch) -or ($offline -and $fixture.epoch -ne $epoch) -or
                $fixture.managerRunning -ne $running -or !$fixture.taskEnabled -or $r.components.source -ne 'bed') {
                throw 'Incorrect verification or post-install service/task state'
            }
            if ($hostPackage -and !$offline -and
                ($r.serviceWrapper.Id -ne 1234 -or $r.host.Id -ne 98765 -or $r.serviceWrapper.Created -eq $r.host.Created)) {
                throw 'Wrapper and worker lifetimes were not verified independently'
            }
            $target = Read-MatRelease "$root/$version.json"
            Assert-MatRelease $install $target
            if ($hostPackage -and (Test-Path -LiteralPath "$install/assets/web/assets/app-A.js")) { throw 'Stale Web resource after upgrade' }
            $again = & "$kit/install-bed.ps1" @argsHere
            if (!$again.result -or (Test-Path -LiteralPath "$($again.backup)/previous/sunshine.exe")) { throw 'Repeat installation replaced verified files' }
            & "$kit/restore-mat-release.ps1" -InstallRoot $install -Transaction $r.backup | Out-Null
            Assert-MatRelease $install $a
            if ($fixture.running -ne $running -or [Convert]::ToBase64String([IO.File]::ReadAllBytes($testConfig)) -ne $original) {
                throw 'Rollback did not restore original configuration bytes/service state'
            }
        }
    }
}
$install = Make-Install 'rejections'
$testConfig = Join-Path $install 'config/sunshine.conf'
$fixture.running=$false
$argsHere=@{InstallRoot=$install; Build="$root/B/tools/mat-capture"; HostPackage="$root/B"; ApprovedManifest="$root/B.json"; PreviousManifest="$root/A.json"; Source='objects'}
foreach ($relative in 'tools/sunshinesvc.exe','tools/mat-capture/sunshine-audio-route.exe','assets/web/assets/app-B.css') {
    $path = Join-Path "$root/B" $relative
    $saved = [IO.File]::ReadAllBytes($path)
    [IO.File]::Delete($path)
    Require-Failure { & "$kit/install-bed.ps1" @argsHere } "missing $relative"
    [IO.File]::WriteAllText($path,'different')
    Require-Failure { & "$kit/install-bed.ps1" @argsHere } "altered $relative"
    [IO.File]::WriteAllBytes($path,$saved)
    Assert-MatRelease $install $a
}
$before = [IO.File]::ReadAllBytes($testConfig)
$count = $fixture.registered
$fixture.failCheck=$true
Require-Failure { & "$kit/install-bed.ps1" @argsHere -VerifyRunning } 'post-switch verification failure'
Assert-MatRelease $install $a
if ($fixture.running -or $fixture.registered -ne $count -or
    [Convert]::ToBase64String([IO.File]::ReadAllBytes($testConfig)) -ne [Convert]::ToBase64String($before)) { throw 'Failed transaction damaged original state' }
# SCM can report stopped before the wrapper exits. Failure after installing
# the new wrapper must restore both separate executables and the old tree.
$fixture.wrapperDrain=2
$fixture.failAfterWrapper=$true
Require-Failure { & "$kit/install-bed.ps1" @argsHere } 'failure after wrapper swap'
if (!$fixture.sawNewWrapper -or $fixture.wrapperDrain -ne 0) { throw 'Wrapper was not drained and replaced' }
Assert-MatRelease $install $a -FullHost

# Historical component-only approvals and journals do not own the service
# executable. They must neither require it in a runtime package nor withdraw it.
foreach ($v in 'A','B','C') {
    $doc = Get-Content "$root/$v.json" -Raw -Encoding utf8 | ConvertFrom-Json
    $doc.files = @($doc.files | Where-Object path -ne $MatWrapper)
    $doc | ConvertTo-Json -Depth 4 | Set-Content "$root/$v-legacy.json" -Encoding utf8
}
Require-Failure { Read-MatRelease "$root/B-legacy.json" -FullHost } 'full host manifest omits wrapper'
$legacy=$argsHere.Clone()
$legacy.PreviousManifest="$root/A-legacy.json"
Require-Failure { & "$kit/install-bed.ps1" @legacy } 'installed service binary lacks baseline approval'
$legacy.Remove('HostPackage')
$legacy.ApprovedManifest="$root/C-legacy.json"
$legacy.Build="$root/C/tools/mat-capture"
function Assert-ComponentDrain([int]$Before) {
    $entries = [IO.File]::ReadAllLines($env:SUNSHINE_TEST_CAPTURE_DRAIN_LOG)
    if ($entries.Length -ne $Before+1 -or $entries[-1].TrimEnd('\') -ne (Join-Path $install 'tools/mat-capture') -or
        $fixture.wrapperDrain -or $fixture.workerDrain) { throw 'Stopped component transaction did not drain wrapper, worker and installed capture' }
}
$fixture.wrapperDrain=1; $fixture.workerDrain=1
$beforeDrain=[IO.File]::ReadAllLines($env:SUNSHINE_TEST_CAPTURE_DRAIN_LOG).Length
$componentResult = & "$kit/install-bed.ps1" @legacy
Assert-ComponentDrain $beforeDrain
if ([IO.File]::ReadAllText((Join-Path $install $MatWrapper)) -ne 'service A' -or
    (Test-Path (Join-Path $componentResult.backup "previous/$MatWrapper"))) { throw 'Component package replaced wrapper' }
$journalFile=Join-Path $componentResult.backup 'journal.json'
$oldJournal=Get-Content $journalFile -Raw -Encoding utf8 | ConvertFrom-Json
$oldJournal.PSObject.Properties.Remove('fullHost')
$oldJournal | ConvertTo-Json | Set-Content $journalFile -Encoding utf8
$fixture.wrapperDrain=1; $fixture.workerDrain=1
$beforeDrain=[IO.File]::ReadAllLines($env:SUNSHINE_TEST_CAPTURE_DRAIN_LOG).Length
& "$kit/restore-mat-release.ps1" -Transaction $componentResult.backup -InstallRoot $install | Out-Null
Assert-ComponentDrain $beforeDrain
Assert-MatRelease $install $a -FullHost
# A baseline that genuinely lacked a wrapper can be restored to that exact state.
$path=Join-Path $install $MatWrapper
[IO.File]::Delete($path)
$oldArgs=$argsHere.Clone(); $oldArgs.PreviousManifest="$root/A-legacy.json"
$fromOld = & "$kit/install-bed.ps1" @oldArgs
& "$kit/restore-mat-release.ps1" -Transaction $fromOld.backup -InstallRoot $install | Out-Null
if (Test-Path $path) { throw 'Rollback left the newly introduced wrapper installed' }
[IO.File]::Copy((Join-Path "$root/A" $MatWrapper),$path)
Require-Failure { Assert-MatMaintenanceLocation $install "$install/tools/mat-capture" } 'self-replacing task entry'
Assert-MatMaintenanceLocation $install $kit

# Leave all executables switched, as if the Web rename failed, then restore the exact baseline.
Stage-MatRelease "$root/partial" $install $argsHere.Build $argsHere.HostPackage $b
foreach ($unit in 'sunshine.exe',$MatWrapper,'tools/mat-capture') {
    Move-MatUnit (Join-Path $install $unit) (Join-Path "$root/partial-old" $unit)
    Move-MatUnit (Join-Path "$root/partial" $unit) (Join-Path $install $unit)
}
Assert-MatRestoreSource $install "$root/partial-old" $a
Restore-MatRelease $install "$root/partial-old" "$root/partial-withdrawn" $a
$applied=@{Id=15; Created=[long]133000000000000017; Source='bed'}
$stateFile = "$root/manager.json"
if (Read-MatManager $stateFile $applied) { throw 'Missing startup state accepted' }
foreach ($state in 'ready','error') {
    foreach ($change in @{Id=14},@{Created=([long]$applied.Created-1)},@{Source='native'},@{}) {
        $id=$applied.Clone()
        foreach ($k in $change.Keys) { $id[$k]=$change[$k] }
        @{applied_host_pid=$id.Id; applied_host_created=$id.Created; source=$id.Source; state=$state} |
            ConvertTo-Json | Set-Content -LiteralPath $stateFile
        $value=Read-MatManager $stateFile $applied
        if ([bool]$value -ne ($change.Count -eq 0)) { throw "Incorrect manager identity acceptance ($state)" }
    }
}
Write-Host 'PASS isolated deployment matrix, upgrade/repeat/rollback, partial switch, config bytes and host generation'
& "$PSScriptRoot/deployment_review_test.ps1"

# Exercise the SCM-to-image binding, including a different installation and a
# same-name helper that is not the service PID. All process/SCM reads are fake.
& {
    . "$src/mat-service.ps1"
    $wrapper = Join-Path $install 'tools/sunshinesvc.exe'
    $mockPath = '"'+$wrapper+'"'
    function Get-CimInstance { return @{PathName=$mockPath;ProcessId=91} }
    function Get-Process {
        param($Name)
        foreach ($id in 90,91) { [pscustomobject]@{Id=$id;Path=$wrapper;StartTime=[DateTime]::UtcNow} }
    }
    if ((Get-MatRunningWrapperIdentity $install).Id -ne 91) { throw 'A same-name process was mistaken for the service' }
    $mockPath = Join-Path $root 'another-install/tools/sunshinesvc.exe'
    Require-Failure { Get-MatServiceTarget $install } 'service points to another installation'
}

# The production objects checker inspects a benign standalone child with an
# owner PID/FILETIME. The task getter above throws if this path queries SCM.
$objectRoot = Join-Path $root 'objects'
$component = [IO.Directory]::CreateDirectory("$objectRoot/tools/mat-capture").FullName
[void][IO.Directory]::CreateDirectory("$objectRoot/config")
Copy-Item -LiteralPath "$src/verify-install.ps1","$src/mat-service.ps1" -Destination $component
Add-Content -LiteralPath "$component/mat-service.ps1" -Value @'
function Get-MatHostIdentity { return $testOwner }
'@
$testOwner = @{Id=$PID; Created=(Get-Process -Id $PID).StartTime.ToFileTimeUtc()}
$pub = "$objectRoot/config/sunshine.conf.mat-$PID-$($testOwner.Created)"
[IO.File]::WriteAllText($pub,('1 "objects" ""'+[char]10))
$code = Join-Path $root 'inert.cs'
[IO.File]::WriteAllText($code,'class Inert { static void Main() { System.Threading.Thread.Sleep(30000); } }')
$exe = Join-Path $component 'sunshine-plugin-mat-capture.exe'
& $compiler /nologo /target:exe "/out:$exe" $code
if ($LASTEXITCODE) { throw 'Inert process fixture compilation failed' }
$reader = Start-Process -FilePath $exe -WindowStyle Hidden -PassThru
$readerId = $reader.Id
Require-Failure { Wait-MatPipeVerifier $reader 0 { throw 'fixture stop failed' } fixture } 'pipe verifier source stop failure'
if (Get-Process -Id $readerId -ErrorAction SilentlyContinue) { throw 'Owned pipe verifier process was left running' }
foreach ($name in 'sunshine-plugin-object-tap','sunshine-sonic-mat-worker') {
    $sample = Join-Path $component ($name+'.tmp')
    [IO.File]::WriteAllText($sample,$name)
    $prefix = (Get-FileHash -LiteralPath $sample).Hash.Substring(0,16)
    [IO.File]::Move($sample,(Join-Path $component ($name+'-'+$prefix+'.dll')))
}
[IO.File]::WriteAllText((Join-Path $component 'sunshine-audio-route.exe'),'inert route')
$child = Start-Process -FilePath $exe -ArgumentList "--automatic $PID $($testOwner.Created) fixture" -WindowStyle Hidden -PassThru
try {
    $result = & "$component/verify-install.ps1" -InstallRoot $objectRoot -Source objects
    if ($result.publisherPid -ne $child.Id -or $result.publisherCreated -ne $child.StartTime.ToFileTimeUtc()) {
        throw 'Objects verification did not identify the inert child'
    }
} finally {
    if (!$child.HasExited) { $child.Kill(); [void]$child.WaitForExit(5000) }
    $child.Dispose()
}

& {
    function Get-CimInstance { return $null }
    function Get-Process([string]$Name) {
        if ($Name -ne 'audiodg') { throw "Unexpected idle-verifier process lookup: $Name" }
    }
    $idle = & "$component/verify-install.ps1" -InstallRoot $objectRoot -Source objects
    if ($idle.publisherState -ne 'pending-audio-engine' -or $idle.publisherPid -or $idle.components.Count -ne 4) {
        throw 'Idle objects verification must report deferred publisher identification'
    }
}

# The live verifier must restore config bytes and service state even if a
# freshly applied generation never becomes ready.
Copy-Item -LiteralPath "$src/verify-managed-bed.ps1" -Destination $kit
Add-Content -LiteralPath "$kit/mat-service.ps1" -Value @'
function Wait-MatManager {
    param($Applied,$State,$StateFile)
    if (!$fixture.successResult) {
        $fixture.managerRunning = !$fixture.simulateExit
        throw 'simulated capture failure'
    }
    $fixture.managerRunning=$true
    return @{state=$State;publisher_created=$fixture.epoch;publisher_pid=0;log=(Join-Path $root 'synthetic-capture.log')}
}
function Assert-MatTaskCaller { }
function Start-MatTaskInCurrentSession { $fixture.managerRunning=$true }
function Start-Process($FilePath,$ArgumentList,$WindowStyle,[switch]$PassThru,$RedirectStandardOutput,$RedirectStandardError) {
    if ($ArgumentList -notmatch '--output "([^"]+)"') { throw 'Missing private pipe result path' }
    $result=$Matches[1]
    if (!$result.StartsWith($root+'\',[StringComparison]::OrdinalIgnoreCase)) { throw 'Private pipe result escaped the fixture' }
    $hash='a'*64
    @{result='PASS';cycles=2400;sha256=$hash} | ConvertTo-Json | Set-Content -LiteralPath $result -Encoding utf8
    [IO.File]::WriteAllText((Join-Path $root 'synthetic-capture.log'),"LEASE_END_ACK cycles=2400 sha256=$hash BED_STOP verified=1")
    return @{owned=$true}
}
function Wait-MatPipeVerifier($Reader,$Seconds,$StopSource,$Name) { if (!$Reader.owned) { throw 'Foreign reader' }; & $StopSource }
'@
Add-Content -LiteralPath "$kit/release-install.ps1" -Value @'
function Get-MatPcmTask {
    if (!$fixture.taskExists) { return }
    $state = if (!$fixture.taskEnabled) { 'Disabled' } elseif ($fixture.managerRunning) { 'Running' } else { 'Ready' }
    return @{State=$state}
}
function Assert-MatTaskSession { }
function Start-ScheduledTask { $fixture.managerRunning=$true }
'@
$fixture.taskExists=$true
$fixture.taskEnabled=$true
foreach ($running in $false,$true) {
    foreach ($manager in $false,$true) {
      foreach ($success in $false,$true) {
        $fixture.running=$false
        $fixture.managerRunning=$manager
        $fixture.simulateExit=$manager
        $fixture.successResult=$success
        if ($running) { Start-MatHost }
        $epoch = $fixture.epoch
        $out="$root/verify-$running-$manager-$success"
        $run={ & "$kit/verify-managed-bed.ps1" -Config $testConfig -Build $root -Python 'unused' -Output $out -Seconds 5 }
        if ($success) {
            & $run
            if ((Get-Content "$out/result.json" -Raw | ConvertFrom-Json).result -ne 'PASS') { throw 'Managed success result missing' }
        } else { Require-Failure $run 'managed capture error' }
        if ($fixture.running -ne $running -or $fixture.epoch -lt $epoch+1+[int]$running -or
            $fixture.managerRunning -ne $manager -or !$fixture.taskEnabled -or
            [Convert]::ToBase64String([IO.File]::ReadAllBytes($testConfig)) -ne [Convert]::ToBase64String($before)) {
            throw 'Managed verification failed to restore config, host or task state'
        }
      }
    }
}
$epoch=$fixture.epoch
foreach ($exists in $false,$true) {
    $fixture.taskExists=$exists
    $fixture.taskEnabled=$false
    Require-Failure { & "$kit/verify-managed-bed.ps1" -Config $testConfig -Build $root -Python 'unused' -Output "$root/verify-inactive-$exists" } 'disabled or missing task'
    if ($fixture.epoch -ne $epoch -or $fixture.taskEnabled) { throw 'Verification changed a disabled or missing task' }
}
Write-Host 'PASS live objects identity, all four host/task states on both success and failure, disabled and missing task preflight'
