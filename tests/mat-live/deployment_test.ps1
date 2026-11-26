param([Parameter(Mandatory)][string]$Output)
$ErrorActionPreference = 'Stop'
$root = (New-Item -ItemType Directory -Path $Output).FullName
$fixtureRoot = $root
$src = (Resolve-Path "$PSScriptRoot/../../tools/sonic-mat-live").Path
$kit = (New-Item -ItemType Directory -Path (Join-Path $root 'kit')).FullName
foreach ($name in 'deployment','release-files','release-install','mat-service','install-bed','restore-mat-release','new-release-manifest') {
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
'@
Add-Content -LiteralPath "$kit/mat-service.ps1" -Value @'
function Get-MatServiceRunning { return $fixture.running }
function Get-MatHostIdentity([string]$InstallRoot) {
    if ($fixture.running) { return [pscustomobject]@{Id=98765; Created=$fixture.epoch} }
}
function Start-MatHost {
    $fixture.starts++; $fixture.epoch++; $fixture.running=$true
    $settings = Get-MatDiskSettings $testConfig
    $text = '{0} "{1}" "{2}"' -f [int]$settings.Enabled,$settings.Source,$settings.Sink.Replace('\','\\').Replace('"','\"')
    [IO.File]::WriteAllText("$testConfig.mat-98765-$($fixture.epoch)",$text+[char]10)
}
function Stop-MatHost([string]$InstallRoot) { $fixture.running=$false; $fixture.stops++ }
function Wait-MatManager($Applied,[string]$State,[string]$StateFile) {
    if (!$fixture.running -or $Applied.Created -ne $fixture.epoch) { throw 'Stale test host' }
    return @{state=$State}
}
'@
Add-Content -LiteralPath "$kit/release-install.ps1" -Value @'
function Get-MatPcmTask { return $null }
function Install-MatPcmTask { $fixture.registered++ }
function Suspend-MatPcmTask {}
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
function Make-Package([string]$Version,[string]$WebVersion) {
    $p = Join-Path $root $Version
    $runtime = [IO.Directory]::CreateDirectory("$p/tools/mat-capture").FullName
    [void][IO.Directory]::CreateDirectory("$p/assets/web/assets")
    [IO.File]::WriteAllText("$p/sunshine.exe","host $WebVersion")
    [IO.File]::WriteAllText("$p/assets/web/index.html","homepage $WebVersion")
    foreach ($ext in 'css','js') { [IO.File]::WriteAllText("$p/assets/web/assets/app-$WebVersion.$ext",'asset') }
    foreach ($name in Get-MatRuntimeNames) {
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
            $offline=!($running -or $verify)
            if ($fixture.running -ne $running -or $r.components.offline -ne $offline -or
                (!$offline -and $r.host.Created -le $epoch) -or ($offline -and $fixture.epoch -ne $epoch) -or
                $r.components.source -ne 'bed') { throw 'Incorrect verification or post-install service state' }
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
foreach ($relative in 'tools/mat-capture/sunshine-audio-route.exe','assets/web/assets/app-B.css') {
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
# Leave two units switched, as if the third rename failed, then restore the exact baseline.
Stage-MatRelease "$root/partial" $install $argsHere.Build $argsHere.HostPackage $b
foreach ($unit in 'sunshine.exe','tools/mat-capture') {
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
$compiler = Join-Path ([Environment]::GetFolderPath('Windows')) 'Microsoft.NET/Framework64/v4.0.30319/csc.exe'
& $compiler /nologo /target:exe "/out:$exe" $code
if ($LASTEXITCODE) { throw 'Inert process fixture compilation failed' }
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

# The live verifier must restore config bytes and service state even if a
# freshly applied generation never becomes ready.
Copy-Item -LiteralPath "$src/verify-managed-bed.ps1" -Destination $kit
Add-Content -LiteralPath "$kit/mat-service.ps1" -Value @'
function Wait-MatManager { throw 'simulated capture failure' }
'@
foreach ($running in $false,$true) {
    $fixture.running=$false
    if ($running) { Start-MatHost }
    $epoch = $fixture.epoch
    Require-Failure { & "$kit/verify-managed-bed.ps1" -Config $testConfig -Build $root -Python 'unused' -Output "$root/verify-failure-$running" } 'managed capture error'
    if ($fixture.running -ne $running -or $fixture.epoch -lt $epoch+1+[int]$running -or
        [Convert]::ToBase64String([IO.File]::ReadAllBytes($testConfig)) -ne [Convert]::ToBase64String($before)) {
        throw 'Managed verification failed to restore config or host state'
    }
}
Write-Host 'PASS live objects identity without a manager task, managed verification restoration'
