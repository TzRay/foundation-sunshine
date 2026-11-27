param(
    [Parameter(Mandatory)][string]$InstallRoot,
    [Parameter(Mandatory)][ValidateSet('Trust','Image','Retain','Park','Restore','Finish','Recover')][string]$Action,
    [string]$PackageHashes,
    [string]$PreviousManifestSha256,
    [switch]$CommittedNoMat,
    [switch]$Inno
)
$ErrorActionPreference = 'Stop'
# Setup starts a private inbox Windows PowerShell process. Resolve its storage,
# security and scheduler cmdlets from that installation's signed modules.
if ($Inno) { $env:PSModulePath = "$PSHOME\Modules" }
. "$PSScriptRoot/mat-service.ps1"
$ChangeFile = Join-Path $PSScriptRoot 'inno-mat-change.txt'

$install = Resolve-MatPath $InstallRoot
$tools = Join-Path $install 'tools'
$runtime = Join-Path $tools 'mat-capture'
$history = Join-Path $install '.mat-releases'
$maintained = Join-Path $history 'maintenance-current.json'
$catalog = Join-Path $history 'inno'
$parked = Join-Path $history 'inno-disabled.pending'
$stable = @('sunshine-plugin-mat-capture.exe','sunshine-audio-route.exe','verify-install.ps1','mat-service.ps1','LICENSE.MinHook.txt')
$roles = @('sunshine-plugin-object-tap','sunshine-sonic-mat-worker')

function Confirm-Directory([string]$Path) {
    if (![IO.Directory]::Exists($Path)) { [void][IO.Directory]::CreateDirectory($Path) }
    Assert-MatInventoryPath $Path $install
}
function Read-ApprovedMatHashes([string]$Manifest) {
    Assert-MatInventoryPath $manifest $install
    $expected = @{}
    $release = [IO.File]::ReadAllText($manifest) | ConvertFrom-Json
    if ($release.schema -cne 'sunshine-mat-release-v1') { throw 'Invalid previous MAT release manifest' }
    foreach ($file in $release.files) {
        if ($file.path -notlike 'tools/mat-capture/*') { continue }
        $name = $file.path.Substring('tools/mat-capture/'.Length)
        if (($name -notin $stable -and $name -notmatch '^(sunshine-plugin-object-tap|sunshine-sonic-mat-worker)-[a-f0-9]{16}\.dll\z') -or
            $file.sha256 -notmatch '^[a-f0-9]{64}\z' -or $expected.ContainsKey($name)) { throw "Invalid previous MAT release entry: $name" }
        $expected[$name] = $file.sha256
    }
    return $expected
}
function Test-CompleteMatHashes($Approved) {
    if ($Approved.Count -ne 7) { return $false }
    foreach ($name in $stable) { if (!$Approved.ContainsKey($name)) { return $false } }
    foreach ($role in $roles) {
        $names = @($Approved.Keys | Where-Object { $_ -like "$role-*.dll" })
        if ($names.Count -ne 1 -or $names[0] -ne ($role+'-'+$Approved[$names[0]].Substring(0,16)+'.dll')) { return $false }
    }
    return $true
}
function Get-PreviousHashes([string]$Directory) {
    if ($PreviousManifestSha256) {
        $manifest = Join-Path $history 'inno-previous.json'
        Assert-MatInventoryPath $manifest $install
        if ($PreviousManifestSha256 -notmatch '^[a-f0-9]{64}\z' -or (Get-FileHash -LiteralPath $manifest).Hash -ne $PreviousManifestSha256) {
            throw 'Previous MAT release manifest differs from its independently approved SHA-256'
        }
        $approved = Read-ApprovedMatHashes $manifest
        if (!(Test-CompleteMatHashes $approved)) { throw 'The independent MAT manifest must approve all seven files' }
        return $approved
    }
    if ([IO.File]::Exists($maintained)) {
        $approved = Read-ApprovedMatHashes $maintained
        # The registry may be older than the last maintenance transaction,
        # and a native update may in turn be newer than that transaction.
        # Select one entire authority; never combine digests across releases.
        if (Test-CompleteMatHashes $approved) {
            $complete = $true
            foreach ($name in $approved.Keys) {
                $file = Join-Path $Directory $name
                if (![IO.File]::Exists($file)) { $complete=$false; break }
                Assert-MatInventoryPath $file $install
                if ((Get-FileHash -LiteralPath $file).Hash -ne $approved[$name]) { $complete=$false; break }
            }
            if ($complete) { return $approved }
        }
        if (!$PackageHashes) { throw 'Installed MAT differs from the maintenance approval; provide the independent previous release with /MATPREVIOUSSHA256' }
    }
    if ($CommittedNoMat) { throw 'The registered ordinary package owns no MAT runtime; supply its former independent release with /MATPREVIOUSSHA256' }
    $expected = @{}
    if ($PackageHashes) {
        if ($PackageHashes -notmatch '^[a-f0-9]{64}(,[a-f0-9]{64}){6}\z') { throw 'Invalid previous Inno package inventory' }
        $hashes = $PackageHashes.ToLowerInvariant().Split(',')
        for ($i=0; $i -lt $stable.Count; $i++) { $expected[$stable[$i]] = $hashes[$i] }
        for ($i=0; $i -lt $roles.Count; $i++) {
            $digest = $hashes[$stable.Count+$i]
            $expected[$roles[$i]+'-'+$digest.Substring(0,16)+'.dll'] = $digest
        }
    }
    return $expected
}
function Confirm-OldRuntime([string]$Directory,[bool]$Full) {
    $expected = Get-PreviousHashes $Directory
    if ($Full -and !$expected.Count) { throw 'Removing the previous MAT runtime requires its Inno package inventory or /MATPREVIOUSSHA256 from the independent release manifest' }
    $image = Join-Path $Directory $stable[0]
    Assert-MatInventoryPath $image $install
    $pins = @{}
    foreach ($role in $roles) {
        $keys = @($expected.Keys | Where-Object { $_ -like "$role-*.dll" })
        if ($keys.Count -eq 1 -and $keys[0] -eq ($role+'-'+$expected[$keys[0]].Substring(0,16)+'.dll')) {
            $pins[$keys[0]] = $expected[$keys[0]]
        }
    }
    if ($pins.Count -ne 2) { $pins = Get-MatCapturePins $image }
    if ($pins.Count -ne 2) { throw 'Previous MAT capture image does not identify both libraries' }
    $seen = @{}
    foreach ($entry in Get-ChildItem -LiteralPath $Directory -Force) {
        Assert-MatInventoryPath $entry.FullName $install
        $name = $entry.Name
        if ($entry.PSIsContainer) { throw "Unexpected MAT runtime directory: $name" }
        $digest = (Get-FileHash -LiteralPath $entry.FullName).Hash.ToLowerInvariant()
        $relative = 'tools/mat-capture/'+$name
        if ($expected.ContainsKey($name) -and $expected[$name] -ne $digest) { throw "Previous MAT release differs: $name" }
        if ($pins.ContainsKey($name)) {
            if ($pins[$name] -ne $digest -or ($Full -and !$expected.ContainsKey($name))) { throw "Unapproved pinned library: $name" }
        } elseif ($name -in $stable) {
            if ($Full -and !$expected.ContainsKey($name)) { throw "Unapproved MAT file: $name" }
        } elseif (!($expected.ContainsKey($name) -and (Get-MatRetainedRecord $install @{path=$relative;sha256=$digest})) -and
                  !(Test-MatRetainedLibrary $install @{path=$relative;sha256=$digest})) { throw "Unrecognized MAT file: $name" }
        $seen[$name] = $true
    }
    foreach ($name in @($pins.Keys)+@($expected.Keys)) { if (!$seen.ContainsKey($name)) { throw "Previous MAT file missing: $name" } }
    return $pins
}

Assert-MatInventoryPath $install $install
Assert-MatInventoryPath $tools $install
if ($Action -eq 'Trust') {
    # Before HardenInstallDir is allowed to change ACLs, validate every source
    # of authority that the subsequent, quiesced check can use.
    if (Test-Path -LiteralPath $history) { Assert-MatInventoryPath $history $install }
    foreach ($dir in $runtime,$parked,$catalog,(Join-Path $history 'retained')) {
        if (!(Test-Path -LiteralPath $dir)) { continue }
        Assert-MatInventoryPath $dir $install
        foreach ($entry in Get-ChildItem -LiteralPath $dir -Force) {
            Assert-MatInventoryPath $entry.FullName $install
            if ($entry.PSIsContainer) { throw "Unexpected MAT inventory directory: $($entry.Name)" }
        }
    }
    if ([IO.File]::Exists($maintained)) { Assert-MatInventoryPath $maintained $install }
    if ($PreviousManifestSha256) { Assert-MatInventoryPath (Join-Path $history 'inno-previous.json') $install }
    return
}
if ($Action -eq 'Image') {
    $expected = Get-PreviousHashes $runtime
    if ($expected.Count) {
        $image = Join-Path $runtime $stable[0]
        Assert-MatInventoryPath $image $install
        if ((Get-FileHash -LiteralPath $image).Hash -ne $expected[$stable[0]]) { throw 'Previous capture image differs from its approved inventory' }
    }
    return
}
if ($Action -eq 'Recover') {
    if (![IO.Directory]::Exists($parked)) { return }
    [void](Confirm-OldRuntime $parked $true)
    if ($CommittedNoMat) {
        [IO.Directory]::Move($parked,(Join-Path $history ('inno-disabled-'+[guid]::NewGuid().ToString('N'))))
    } else { [IO.Directory]::Move($parked,$runtime) }
    return
}
if ($Action -in 'Restore','Finish') {
    if (![IO.File]::Exists($ChangeFile)) { return }
    $change = [IO.File]::ReadAllText($ChangeFile)
    if ($change -eq 'park') {
        Assert-MatInventoryPath $parked $install
        if ($Action -eq 'Restore') { [IO.Directory]::Move($parked,$runtime) }
        else { [IO.Directory]::Move($parked,(Join-Path $history ('inno-disabled-'+[guid]::NewGuid().ToString('N')))) }
    } elseif ($change -cmatch '^[a-f0-9]{64}-[a-f0-9]{64}\.pins\z') {
        if ($Action -eq 'Restore') {
            $owned = Join-Path $catalog $change
            Assert-MatInventoryPath $owned $install
            if ((Get-Item -LiteralPath $owned).Length -ne 0) { throw 'Unexpected changed MAT receipt' }
            [IO.File]::Delete($owned)
        }
    } else {
        throw 'Unexpected MAT upgrade journal'
    }
    [IO.File]::Delete($ChangeFile)
    return
}
$pins = Confirm-OldRuntime $runtime ($Action -eq 'Park')
if ($Action -eq 'Park') {
    # The manager task is a separate operator-owned installation.
    $config = Join-Path $install 'config/sunshine.conf'
    $task = Get-ScheduledTask -TaskPath '\' | Where-Object TaskName -eq 'Sunshine MAT PCM'
    if ($task -and $task.State -ne 'Disabled' -and @($task.Actions | Where-Object { $_.Arguments -like '--supervise-bed *' -and $_.Arguments.IndexOf(('"'+$config+'"'),[StringComparison]::OrdinalIgnoreCase) -ge 0 }).Count) {
        throw 'Disable the separate MAT manager for this installation before removing the host runtime'
    }
    $hadHistory = [IO.Directory]::Exists($history)
    Confirm-Directory $history
    try { [IO.Directory]::Move($runtime,$parked) }
    catch { if (!$hadHistory) { [IO.Directory]::Delete($history) }; throw }
    try { [IO.File]::WriteAllText($ChangeFile,'park') } catch { [IO.Directory]::Move($parked,$runtime); throw }
} else {
    Confirm-Directory $history
    Confirm-Directory $catalog
    $pair = (($roles | ForEach-Object { $role=$_; $key=@($pins.Keys | Where-Object { $_ -like "$role-*.dll" })[0]; $pins[$key] }) -join '-') + '.pins'
    $receipt = Join-Path $catalog $pair
    if (Test-Path -LiteralPath $receipt) {
        Assert-MatInventoryPath $receipt $install
        if ((Get-Item -LiteralPath $receipt).Length -ne 0) { throw 'Unexpected Inno MAT receipt' }
        return
    }
    # One zero-length name commits BOTH verified library hashes atomically.
    [IO.File]::Open($receipt,'CreateNew','Write','None').Dispose()
    try { [IO.File]::WriteAllText($ChangeFile,$pair) } catch { [IO.File]::Delete($receipt); throw }
}
