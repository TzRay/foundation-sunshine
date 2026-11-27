. "$PSScriptRoot/mat-service.ps1"
$MatWrapper = 'tools/sunshinesvc.exe'
$MatUnits = @('sunshine.exe',$MatWrapper,'tools/mat-capture','assets/web')

function Get-MatComparedUnits($Release,[switch]$FullHost) {
    # Earlier component-only manifests/journals never owned the service executable.
    if ($FullHost -or $Release.Files.ContainsKey($MatWrapper)) { return $MatUnits }
    return $MatUnits | Where-Object { $_ -ne $MatWrapper }
}
function Assert-MatMaintenanceLocation([string]$Install,[string]$Directory) {
    $Install = Resolve-MatPath $Install
    $entry = Resolve-MatPath $Directory
    foreach ($unit in $MatUnits) {
        $live = [IO.Path]::GetFullPath((Join-Path $Install $unit))
        if ($entry -eq $live -or $entry.StartsWith($live+'\',[StringComparison]::OrdinalIgnoreCase)) {
            throw "Run the maintenance entry outside the installation unit: $live"
        }
    }
}

function Assert-MatProtectedPath([string]$Path) {
    $anchor = [Environment]::GetFolderPath('ProgramFiles')
    $full = Resolve-MatPath $Path
    if ($full -ne $anchor -and !$full.StartsWith($anchor+'\',[StringComparison]::OrdinalIgnoreCase)) {
        throw "Protected Program Files path required: $Path"
    }
    # Check parents first. A writable ancestor can replace an otherwise read-only entry.
    if ($full -ne $anchor) { Assert-MatProtectedPath ([IO.Path]::GetDirectoryName($full)) }
    Assert-MatDeploymentEntry $full
}

# Publish the verified transaction's approved input. Never build an approval
# by hashing the installed directory, which is also the subject of the check.
function Publish-MatMaintenanceInventory([string]$Install,[string]$Manifest) {
    Assert-MatProtectedPath $Manifest
    $history = Join-Path $Install '.mat-releases'
    Assert-MatProtectedPath $history
    $current = Join-Path $history 'maintenance-current.json'
    $temp = Join-Path $history ([guid]::NewGuid().ToString('N')+'.tmp')
    [IO.File]::Copy($Manifest,$temp,$false)
    try {
        if ([IO.File]::Exists($current)) {
            Assert-MatProtectedPath $current
            [IO.File]::Replace($temp,$current,[System.Management.Automation.Language.NullString]::Value)
        } else { [IO.File]::Move($temp,$current) }
    } finally { [IO.File]::Delete($temp) }
}

function Get-MatReleaseFiles([string]$Root,[string[]]$Units=$MatUnits) {
    foreach ($unit in $Units) {
        $path = Join-Path $Root $unit
        if (!(Test-Path -LiteralPath $path)) { continue }
        Get-MatFileTree $path $unit
    }
}
function Get-MatFileTree([string]$Path,[string]$Relative) {
    $item = Get-Item -LiteralPath $Path -Force
    if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw "Release reparse point: $Relative" }
    if (!$item.PSIsContainer) {
        [pscustomobject]@{path=$Relative; sha256=(Get-FileHash -LiteralPath $Path).Hash.ToLowerInvariant()}
        return
    }
    foreach ($child in Get-ChildItem -LiteralPath $Path -Force) {
        Get-MatFileTree $child.FullName ($Relative+'/'+$child.Name)
    }
}
function Read-MatRelease([string]$Manifest,[switch]$Baseline,[switch]$FullHost) {
    $Manifest = Resolve-MatPath $Manifest
    Assert-MatProtectedPath $Manifest
    $doc = Get-Content -LiteralPath $Manifest -Raw -Encoding utf8 | ConvertFrom-Json
    if ($doc.schema -cne 'sunshine-mat-release-v1' -or !$doc.version) { throw "Invalid release manifest: $Manifest" }
    $files = @{}
    foreach ($entry in $doc.files) {
        $path = [string]$entry.path
        if ($path -notmatch '^(sunshine\.exe|tools/sunshinesvc\.exe|tools/mat-capture/[^/]+|assets/web/.+)\z' -or
            $path -match '[\\:*?"<>|\x00-\x1f]|(^|/)(\.{1,2}|)(/|$)|[ .](/|$)|(^|/)(CON|NUL|PRN|AUX|COM[0-9¹²³]|LPT[0-9¹²³])(\.|/|$)' -or
            $entry.sha256 -notmatch '^[0-9a-f]{64}\z' -or $files.ContainsKey($path)) { throw "Invalid or repeated release entry: $path" }
        $files[$path] = $entry.sha256.ToLowerInvariant()
    }
    foreach ($path in 'sunshine.exe','assets/web/index.html') {
        if (!$files.ContainsKey($path)) { throw "Incomplete release: $path" }
    }
    if ($FullHost -and !$files.ContainsKey($MatWrapper)) { throw "Incomplete full host release: $MatWrapper" }
    if (!$Baseline) {
        foreach ($name in Get-MatRuntimeNames) {
            $packaged = 'tools/mat-capture/'+$name
            if ($name.EndsWith('.dll')) {
                $base = $packaged.Substring(0,$packaged.Length-4)
                $matchesDll = @($files.Keys | Where-Object { $_ -like "$base-*.dll" })
                if ($matchesDll.Count -ne 1) { throw "Expected one packaged $name" }
                $packaged = "$base-$($files[$matchesDll[0]].Substring(0,16)).dll"
            }
            if (!$files.ContainsKey($packaged)) { throw "Missing runtime file: $packaged" }
        }
        foreach ($name in 'verify-install.ps1','mat-service.ps1','LICENSE.MinHook.txt') {
            if (!$files.ContainsKey('tools/mat-capture/'+$name)) { throw "Missing packaged file: $name" }
        }
    }
    return [pscustomobject]@{ Version=$doc.version; Files=$files }
}
function Assert-MatRelease([string]$Root,$Release,[switch]$FullHost) {
    $units = @(Get-MatComparedUnits $Release -FullHost:$FullHost)
    foreach ($unit in $units) {
        $path = Join-Path $Root $unit
        if (Test-Path -LiteralPath $path) { Assert-MatProtectedPath $path }
    }
    $actual = @(Get-MatReleaseFiles $Root $units | Where-Object {
        $Release.Files.ContainsKey($_.path) -or !(Test-MatGeneratedEntry $Root $_)
    })
    if ($actual.Count -ne $Release.Files.Count) { throw "Installed file count differs from approved $($Release.Version)" }
    foreach ($file in $actual) {
        Assert-MatProtectedPath (Join-Path $Root $file.path)
        if ($Release.Files[$file.path] -ne $file.sha256) { throw "Release mismatch: $($file.path)" }
    }
}
function Copy-MatApprovedFile([string]$From,[string]$To,[string]$Hash) {
    # An opened source cannot be replaced or modified between these two passes.
    # Unapproved bytes never reach a readable staging file.
    $entry = Get-Item -LiteralPath $From -Force
    if ($entry.FullName -notmatch '^[a-z]:\\' -or $entry.PSIsContainer) { throw "Local release file required: $From" }
    for ($ancestor=$entry; $ancestor; $ancestor=if ($ancestor.PSIsContainer) { $ancestor.Parent } else { $ancestor.Directory }) {
        if ($ancestor.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw "Candidate reparse point: $($ancestor.FullName)" }
    }
    $inputFile = [IO.File]::Open($entry.FullName,'Open','Read','Read')
    try {
        $sha = [Security.Cryptography.SHA256]::Create()
        try { $digest = [BitConverter]::ToString($sha.ComputeHash($inputFile)).Replace('-','') } finally { $sha.Dispose() }
        if ($digest -ne $Hash) { throw "Candidate differs from approved SHA-256: $From" }
        $inputFile.Position = 0
        $parent = [IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($To))
        Assert-MatProtectedPath $parent.FullName
        $dest = [IO.File]::Open($To,'CreateNew','Write','None')
        try { $inputFile.CopyTo($dest); $dest.Flush($true) } finally { $dest.Dispose() }
    } finally { $inputFile.Dispose() }
}
function Stage-MatRelease([string]$Stage,[string]$Install,[string]$Build,[string]$HostPackage,$Release) {
    foreach ($path in $Release.Files.Keys) {
        if ($path.StartsWith('tools/mat-capture/',[StringComparison]::OrdinalIgnoreCase)) {
            $name = [IO.Path]::GetFileName($path)
            $from = Join-Path $Build $name
            if (!(Test-Path -LiteralPath $from)) {
                # MSVC's build tree uses unsuffixed DLL names. The installed
                # archive uses the SHA prefix embedded in the capture image.
                if ($name -match '^(sunshine-plugin-object-tap|sunshine-sonic-mat-worker)-[0-9a-f]{16}\.dll$') {
                    $from = Join-Path $Build ($Matches[1]+'.dll')
                } elseif ($name -in 'verify-install.ps1','mat-service.ps1') { $from = Join-Path $PSScriptRoot $name }
                elseif ($name -eq 'LICENSE.MinHook.txt') { $from = Join-Path $Build '_deps/minhook-src/LICENSE.txt' }
            }
        } elseif ($HostPackage) { $from = Join-Path $HostPackage $path }
        else { $from = Join-Path $Install $path }
        Copy-MatApprovedFile $from (Join-Path $Stage $path) $Release.Files[$path]
    }
    Assert-MatRelease $Stage $Release
}
function Test-MatGeneratedEntry([string]$Install,$File) {
    if ($File.path -eq 'assets/web/.install-complete') {
        # Inno writes the ASCII word "complete" after finishing the Web unit.
        return $File.sha256 -eq 'eebbf6457e46a7f63acdf9b97390f790ba443d60cfa44b607da7e5c40aa1cc1d'
    }
    return Test-MatRetainedLibrary $Install $File
}
function Save-MatRuntime([string]$Install,[string]$Backup,$Release) {
    foreach ($path in $Release.Files.Keys | Where-Object { $_ -like 'tools/mat-capture/*' }) {
        Copy-MatApprovedFile (Join-Path $Install $path) (Join-Path $Backup $path) $Release.Files[$path]
    }
}
function Sync-MatRuntime([string]$Install,[string]$Source,$Desired,$Replaced) {
    $unit = 'tools/mat-capture'
    $live = (New-Item -ItemType Directory -Force -Path (Join-Path $Install $unit)).FullName
    Assert-MatProtectedPath $live
    foreach ($file in @(Get-MatFileTree $live $unit)) {
        $path = Join-Path $Install $file.path
        Assert-MatProtectedPath $path
        if ($Desired.Files.ContainsKey($file.path)) { continue }
        try { [IO.File]::Delete($path) }
        catch [IO.IOException], [UnauthorizedAccessException] {
            if (Test-MatGeneratedEntry $Install $file) { continue }
            $record = Get-MatRetainedRecord $Install $file
            if (!$record -or $Replaced.Files[$file.path] -ne $file.sha256) { throw }
            # Keep only an independently approved, content-addressed DLL that
            # Windows will not remove. It cannot name the replacement image.
            $parent = [IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($record))
            Assert-MatProtectedPath $parent.FullName
            if (Test-Path -LiteralPath $record) { Assert-MatProtectedPath $record }
            [IO.File]::WriteAllText($record,$file.path)
        }
    }
    foreach ($path in $Desired.Files.Keys | Where-Object { $_ -like 'tools/mat-capture/*' }) {
        $dest = Join-Path $Install $path
        if (!(Test-Path -LiteralPath $dest) -or (Get-FileHash -LiteralPath $dest).Hash -ne $Desired.Files[$path]) {
            $from = Join-Path $Source $path
            Assert-MatProtectedPath $from
            $copy = Join-Path $Source ('.switch-'+[guid]::NewGuid().ToString('N'))
            $old = $copy+'.old'
            try {
                Copy-MatApprovedFile $from $copy $Desired.Files[$path]
                if ([IO.File]::Exists($dest)) { [IO.File]::Replace($copy,$dest,$old) }
                else { [IO.File]::Move($copy,$dest) }
            } finally { [IO.File]::Delete($copy); [IO.File]::Delete($old) }
        }
        $record = Get-MatRetainedRecord $Install @{path=$path;sha256=$Desired.Files[$path]}
        if ($record -and (Test-Path -LiteralPath $record)) {
            Assert-MatProtectedPath $record
            [IO.File]::Delete($record)
        }
    }
}
function Move-MatUnit([string]$From,[string]$To) {
    [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($To))
    if ([IO.Directory]::Exists($From)) { [IO.Directory]::Move($From,$To) }
    else { [IO.File]::Move($From,$To) }
}
function Switch-MatRelease([string]$Install,[string]$Stage,[string]$Backup,$Desired,$Replaced,[switch]$RuntimeOnly) {
    $units = if ($RuntimeOnly) { 'tools/mat-capture' } else { $MatUnits }
    foreach ($unit in $units) {
        if ($unit -eq 'tools/mat-capture') { Sync-MatRuntime $Install $Stage $Desired $Replaced; continue }
        $live = Join-Path $Install $unit
        if (Test-Path -LiteralPath $live) { Move-MatUnit $live (Join-Path $Backup $unit) }
        Move-MatUnit (Join-Path $Stage $unit) $live
    }
}
function Restore-MatRelease([string]$Install,[string]$Backup,[string]$Removed,$Previous,[switch]$FullHost,$Replaced) {
    foreach ($unit in (Get-MatComparedUnits $Previous -FullHost:$FullHost)) {
        if ($unit -eq 'tools/mat-capture' -and $Replaced) { Sync-MatRuntime $Install $Backup $Previous $Replaced; continue }
        $saved = Join-Path $Backup $unit
        $live = Join-Path $Install $unit
        $existed = @($Previous.Files.Keys | Where-Object { $_ -eq $unit -or $_.StartsWith($unit+'/',[StringComparison]::OrdinalIgnoreCase) }).Count
        if (Test-Path -LiteralPath $saved) {
            if (Test-Path -LiteralPath $live) { Move-MatUnit $live (Join-Path $Removed $unit) }
            Move-MatUnit $saved $live
        } elseif (!$existed -and (Test-Path -LiteralPath $live)) { Move-MatUnit $live (Join-Path $Removed $unit) }
    }
    Assert-MatRelease $Install $Previous -FullHost:$FullHost
}
function Assert-MatRestoreSource([string]$Install,[string]$Backup,$Previous,[switch]$FullHost) {
    foreach ($unit in (Get-MatComparedUnits $Previous -FullHost:$FullHost)) {
        $source = Join-Path $Backup $unit
        $expected = @($Previous.Files.Keys | Where-Object { $_ -eq $unit -or $_.StartsWith($unit+'/',[StringComparison]::OrdinalIgnoreCase) })
        if (!(Test-Path -LiteralPath $source)) {
            if (!$expected.Count) { continue }
            $source = Join-Path $Install $unit
        }
        Assert-MatProtectedPath $source
        $actual = @(Get-MatFileTree $source $unit | Where-Object {
            $Previous.Files.ContainsKey($_.path) -or !(Test-MatGeneratedEntry $Install $_)
        })
        if ($actual.Count -ne $expected.Count) { throw "Incomplete previous version: $unit" }
        foreach ($entry in $actual) {
            $originalRoot = if (Test-Path -LiteralPath (Join-Path $Backup $unit)) { $Backup } else { $Install }
            Assert-MatProtectedPath (Join-Path $originalRoot $entry.path)
            if ($Previous.Files[$entry.path] -ne $entry.sha256) { throw "Rollback SHA-256 mismatch: $($entry.path)" }
        }
    }
}
