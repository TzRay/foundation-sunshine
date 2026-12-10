# Use the same filesystem path for PowerShell cmdlets and .NET I/O, including
# when the caller changed PowerShell's location without changing the process CWD.
function Resolve-MatPath([string]$Path) {
    $provider = $null
    $drive = $null
    $full = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Path,[ref]$provider,[ref]$drive)
    if ($provider.Name -ne 'FileSystem') { throw "Filesystem path required: $Path" }
    $full = [IO.Path]::GetFullPath($full)
    if ($full.Length -gt [IO.Path]::GetPathRoot($full).Length) { $full = $full.TrimEnd('\') }
    return $full
}
function Assert-MatDeploymentAcl($Acl,[switch]$Ancestor,[switch]$VolumeRoot){
 $trusted=@('S-1-5-18','S-1-5-32-544','S-1-5-80-956008885-3418522649-1831038044-1853292631-2271478464')
 $descriptor=[Security.AccessControl.RawSecurityDescriptor]::new($Acl.GetSecurityDescriptorBinaryForm(),0)
 if($null -eq $descriptor.DiscretionaryAcl){throw 'Deployment requires a DACL'}
 if($Acl.GetOwner([Security.Principal.SecurityIdentifier]).Value -notin $trusted){throw 'Deployment owner is not trusted'}
 # An existing protected child cannot be replaced by permission to create a
 # sibling. Its parent must still protect deletion, attributes and ownership.
 $write=0x50000000 -bor [int][Security.AccessControl.FileSystemRights]'DeleteSubdirectoriesAndFiles,ChangePermissions,TakeOwnership'
 if(!$Ancestor -or !$VolumeRoot){$write=$write -bor [int][Security.AccessControl.FileSystemRights]'WriteAttributes,WriteExtendedAttributes,Delete'}
 if(!$Ancestor){$write=$write -bor [int][Security.AccessControl.FileSystemRights]'Write'}
 foreach($rule in $descriptor.DiscretionaryAcl){
  if(([int]$rule.AceFlags -band [int][Security.AccessControl.AceFlags]::InheritOnly) -or $rule.AceType -eq 'AccessDenied'){continue}
  if($rule.AceType -ne 'AccessAllowed'){throw 'Unsupported deployment ACL grant'}
  if(($rule.AccessMask -band $write) -and $rule.SecurityIdentifier.Value -notin $trusted){throw 'Deployment permits untrusted writes'}
 }
}
function Get-MatVolumeMapping([string]$Root) {
    if (!('Sunshine.MatVolume' -as [type])) {
        Add-Type -Namespace Sunshine -Name MatVolume -MemberDefinition @'
        [DllImport("kernel32.dll", CharSet=CharSet.Unicode, ExactSpelling=true)]
        public static extern bool GetVolumeNameForVolumeMountPointW(string root, System.Text.StringBuilder volume, int size);
        [DllImport("kernel32.dll", CharSet=CharSet.Unicode, ExactSpelling=true)]
        public static extern bool GetVolumePathNamesForVolumeNameW(string volume, [Out] char[] paths, int size, out int needed);
        [DllImport("kernel32.dll", CharSet=CharSet.Unicode, ExactSpelling=true)]
        public static extern uint QueryDosDeviceW(string name, System.Text.StringBuilder device, int size);
'@
    }
    $volume = [Text.StringBuilder]::new(64)
    if (![Sunshine.MatVolume]::GetVolumeNameForVolumeMountPointW($Root,$volume,$volume.Capacity) -or
        $volume.ToString() -notmatch '^\\\\\?\\(Volume\{[0-9a-f-]{36}\})\\\z') { throw "Unverified volume mount point: $Root" }
    $targets = foreach ($name in $Root.Substring(0,2),$Matches[1]) {
        $target = [Text.StringBuilder]::new(1024)
        if (![Sunshine.MatVolume]::QueryDosDeviceW($name,$target,$target.Capacity)) { throw "Unverified volume device: $name" }
        $target.ToString()
    }
    $size = 0
    [void][Sunshine.MatVolume]::GetVolumePathNamesForVolumeNameW($volume.ToString(),$null,0,[ref]$size)
    if ($size -le 0) { throw "Unverified volume paths: $Root" }
    $paths = [char[]]::new($size)
    if (![Sunshine.MatVolume]::GetVolumePathNamesForVolumeNameW($volume.ToString(),$paths,$paths.Length,[ref]$size)) {
        throw "Unverified volume paths: $Root"
    }
    $drive = [IO.DriveInfo]::new($Root)
    return @{Drive=$targets[0]; Volume=$targets[1]; Mounted=($Root -in (-join $paths).Split([char]0));
        FixedNtfs=($drive.DriveType -eq 'Fixed' -and $drive.DriveFormat -eq 'NTFS')}
}
function Get-MatRetainedRecord([string]$Install,$File) {
    if ($File.path -notmatch '^tools/mat-capture/(sunshine-plugin-object-tap|sunshine-sonic-mat-worker)-([0-9a-f]{16})\.dll$' -or
        $File.sha256.Substring(0,16) -ne $Matches[2]) { return }
    return Join-Path $Install ('.mat-releases/retained/'+$Matches[1]+'-'+$File.sha256)
}
function Assert-MatInventoryPath([string]$Path,[string]$InstallRoot) {
    $full = Resolve-MatPath $Path
    $root = Resolve-MatPath $InstallRoot
    if ($full -notmatch '^[a-z]:\\') { throw "Local protected inventory path required: $Path" }
    if ($full -ne $root -and !$full.StartsWith($root.TrimEnd('\')+'\',[StringComparison]::OrdinalIgnoreCase)) { throw "MAT inventory outside installation: $Path" }
    $anchor = [Environment]::GetFolderPath('ProgramFiles')
    $ancestor = $false
    while ($full) {
        $item = Get-Item -LiteralPath $full -Force
        if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw "Reparse point in MAT inventory: $full" }
        $volumeRoot = $false
        if ($full -eq [IO.Path]::GetPathRoot($full)) {
            # Resolve the drive in this process's DOS namespace. A substituted
            # directory hides its real parents even when its own ACL looks safe.
            $mapping = Get-MatVolumeMapping $full
            if (!$mapping.Mounted -or $mapping.Drive -notmatch '^\\Device\\[^\\]+\z' -or $mapping.Drive -ne $mapping.Volume) {
                throw "Drive does not directly name its mounted volume: $full"
            }
            $volumeRoot = $mapping.FixedNtfs
        }
        Assert-MatDeploymentAcl (Get-Acl -LiteralPath $full) -Ancestor:$ancestor -VolumeRoot:$volumeRoot
        if ($full -eq $anchor) { break }
        if ($full -eq $root) { $ancestor = $true }
        $full = [IO.Path]::GetDirectoryName($full)
    }
}
function Test-MatRetainedLibrary([string]$Install,$File) {
    $record = Get-MatRetainedRecord $Install $File
    if (!$record) { return $false }
    if (Test-Path -LiteralPath $record -PathType Leaf) {
        Assert-MatInventoryPath $record $Install
        if ([IO.File]::ReadAllText($record) -ceq $File.path) { return $true }
    }
    $catalog = Join-Path $Install '.mat-releases/inno'
    if (!(Test-Path -LiteralPath $catalog)) { return $false }
    Assert-MatInventoryPath $catalog $Install
    $pattern = if ($File.path -like '*sunshine-plugin-object-tap-*') { $File.sha256+'-*.pins' } else { '*-'+$File.sha256+'.pins' }
    foreach ($pair in Get-ChildItem -LiteralPath $catalog -Filter $pattern -File) {
        if ($pair.Name -cnotmatch '^[0-9a-f]{64}-[0-9a-f]{64}\.pins$') { continue }
        Assert-MatInventoryPath $pair.FullName $Install
        if ($pair.Length -eq 0) { return $true }
    }
    return $false
}
# These UTF-16 strings are linked into the Windows capture image by
# runtime_hashes.cmake. Read the image as data, including for pre-inventory builds.
function Get-MatCapturePins([string]$Image) {
    $bytes = [IO.File]::ReadAllBytes($Image)
    $text = [Text.Encoding]::Unicode.GetString($bytes)
    if ($bytes.Length -gt 1) { $text += [char]0 + [Text.Encoding]::Unicode.GetString($bytes,1,$bytes.Length-1) }
    $pins = @{}
    foreach ($base in 'sunshine-plugin-object-tap','sunshine-sonic-mat-worker') {
        $names = @([regex]::Matches($text,"($base-([a-f0-9]{16})\.dll)\x00") |
            ForEach-Object { $_.Groups[1].Value } | Select-Object -Unique)
        if ($names.Count -ne 1) { continue }
        $prefix = $names[0].Substring($base.Length+1,16)
        $hashes = @([regex]::Matches($text,"($prefix[a-f0-9]{48})\x00") |
            ForEach-Object { $_.Groups[1].Value } | Select-Object -Unique)
        if ($hashes.Count -eq 1) { $pins[$names[0]] = $hashes[0] }
    }
    return $pins
}
function Assert-MatTaskCaller($Task) {
    $caller = [Security.Principal.WindowsIdentity]::GetCurrent().User
    $user = [string]$Task.Principal.UserId
    $taskSid = if ($user -match '^S-\d-') { $user }
               elseif ($user) { ([Security.Principal.NTAccount]$user).Translate([Security.Principal.SecurityIdentifier]).Value }
    if ([Diagnostics.Process]::GetCurrentProcess().SessionId -eq 0 -or $caller.Value -ne $taskSid) {
        throw 'Run managed verification in the interactive session of the registered MAT task owner'
    }
}
function Start-MatTaskInCurrentSession {
    $scheduler = New-Object -ComObject Schedule.Service
    $scheduler.Connect()
    $task = $scheduler.GetFolder('\').GetTask('Sunshine MAT PCM')
    # TASK_RUN_USE_SESSION_ID | TASK_RUN_USER_SID. Bind both, including in RDP.
    [void]$task.RunEx($null,12,[Diagnostics.Process]::GetCurrentProcess().SessionId,[Security.Principal.WindowsIdentity]::GetCurrent().User.Value)
}
# The service process launches sunshine.exe. Its own PID is not the MAT owner.
function Get-MatHostIdentity([string]$InstallRoot) {
    $path = Join-Path $InstallRoot 'sunshine.exe'
    $hosts = @(Get-Process -Name sunshine -ErrorAction SilentlyContinue | Where-Object Path -eq $path)
    if ($hosts.Count -gt 1) { throw "Multiple hosts use $path" }
    if ($hosts) {
        return [pscustomobject]@{ Id=$hosts[0].Id; Created=$hosts[0].StartTime.ToFileTimeUtc() }
    }
}
function Get-MatServiceRunning([string]$InstallRoot) {
    [void](Get-MatServiceTarget $InstallRoot)
    $state = (Get-Service SunshineService).Status
    if ($state -notin 'Stopped','Running') { throw "SunshineService is $state" }
    return $state -eq 'Running'
}
function Get-MatServiceTarget([string]$InstallRoot) {
    $wrapper = [IO.Path]::GetFullPath((Join-Path $InstallRoot 'tools/sunshinesvc.exe'))
    $service = Get-CimInstance Win32_Service -Filter "Name='SunshineService'" -ErrorAction Stop
    if (!$service -or $service.PathName.Trim().Trim('"') -ne $wrapper) {
        throw "SunshineService does not run the selected installation's wrapper: $wrapper"
    }
    return $service
}
function Get-MatWrapperProcesses([string]$InstallRoot) {
    $path = Join-Path $InstallRoot 'tools/sunshinesvc.exe'
    Get-Process -Name sunshinesvc -ErrorAction SilentlyContinue | Where-Object Path -eq $path
}
function Get-MatRunningWrapperIdentity([string]$InstallRoot) {
    $service = Get-MatServiceTarget $InstallRoot
    $wrapper = Get-MatWrapperProcesses $InstallRoot | Where-Object Id -eq $service.ProcessId
    if (!$wrapper) { throw 'The running service PID does not identify the approved wrapper' }
    return [pscustomobject]@{Id=$wrapper.Id; Created=$wrapper.StartTime.ToFileTimeUtc()}
}
function Wait-MatHostExit([string]$InstallRoot) {
    # SCM can publish SERVICE_STOPPED before sunshinesvc exits. Its child
    # sunshine.exe has a separate lifetime and owns the MAT publication.
    $deadline = [DateTime]::UtcNow.AddSeconds(20)
    while ((Get-MatWrapperProcesses $InstallRoot) -or (Get-MatHostIdentity $InstallRoot)) {
        if ([DateTime]::UtcNow -ge $deadline) { throw 'Sunshine service wrapper or host worker did not exit normally' }
        Start-Sleep -Milliseconds 200
    }
}
function Stop-MatHost([string]$InstallRoot) {
    if (Get-MatServiceRunning $InstallRoot) {
        Stop-Service SunshineService
        (Get-Service SunshineService).WaitForStatus('Stopped',[TimeSpan]::FromSeconds(20))
    }
    # SCM may already say Stopped while the wrapper, host, or its publisher is exiting.
    Wait-MatHostExit $InstallRoot
    $capture = Join-Path $InstallRoot 'tools/mat-capture/sunshine-plugin-mat-capture.exe'
    if (Test-Path -LiteralPath $capture -PathType Leaf) {
        & $capture --wait-for-stop | Out-Host
        if ($LASTEXITCODE) { throw "MAT capture did not drain ($LASTEXITCODE)" }
    }
}
function Start-MatHost { Start-Service SunshineService }

function Wait-MatPipeVerifier($Reader,[int]$Seconds,[scriptblock]$StopSource,[string]$Name) {
    try {
        $deadline = [DateTime]::UtcNow.AddSeconds($Seconds)
        while ([DateTime]::UtcNow -lt $deadline) {
            Start-Sleep -Milliseconds 500
            if ($Reader.HasExited) { throw "Pipe reader exited early; inspect $Name.stderr.log" }
        }
        & $StopSource
        if (!$Reader.WaitForExit(10000) -or $Reader.ExitCode -ne 0) { throw "Pipe receiver did not complete cleanly: $Name" }
    } finally {
        try { if (!$Reader.HasExited) { $Reader.Kill(); [void]$Reader.WaitForExit(5000) } }
        finally { $Reader.Dispose() }
    }
}

function Set-MatSetting([string]$Config,[string]$Key,[string]$Value) {
    if ($Value -match '[\r\n]' -or ($Key -eq 'audio_sink' -and $Value.Contains('#'))) { throw "Invalid value for $Key" }
    $text = [IO.File]::ReadAllText($Config)
    $pattern = '(?m)^[ \t]*' + [regex]::Escape($Key) + '[ \t]*=[^\r\n]*'
    $line = "$Key = $Value"
    if ([regex]::IsMatch($text,$pattern)) {
        $text = [regex]::Replace($text,$pattern,[Text.RegularExpressions.MatchEvaluator]{param($m) $line})
    } else {
        if ($text.Length -and !$text.EndsWith([char]10)) { $text += [Environment]::NewLine }
        $text += $line + [Environment]::NewLine
    }
    [IO.File]::WriteAllText($Config,$text,[Text.UTF8Encoding]::new($false))
}
function Get-MatPublication([string]$Config,$Identity) {
    if (!$Identity) { return }
    $path = "$Config.mat-$($Identity.Id)-$($Identity.Created)"
    try {
        # The host holds a writable, delete-on-close handle for this exact lifetime.
        $stream = [IO.File]::Open($path,'Open','Read','ReadWrite,Delete')
    } catch [IO.FileNotFoundException] { return }
    try {
        $reader = [IO.StreamReader]::new($stream,[Text.Encoding]::UTF8)
        $text = $reader.ReadToEnd()
    } finally { $stream.Dispose() }
    if (!$text.EndsWith([char]10)) { return }
    if ($text -cnotmatch '^([01]) "(bed|native|objects)" "((?:[^"\\]|\\.)*)"\r?\n\z') {
        throw 'Invalid applied MAT configuration'
    }
    return [pscustomobject]@{ Id=$Identity.Id; Created=$Identity.Created; Enabled=$Matches[1] -eq '1'
        Source=$Matches[2]; Sink=[regex]::Replace($Matches[3],'\\(.)','$1') }
}
function Wait-MatPublication([string]$Config,[string]$InstallRoot) {
    $deadline = [DateTime]::UtcNow.AddSeconds(30)
    do {
        $publication = Get-MatPublication $Config (Get-MatHostIdentity $InstallRoot)
        if ($publication) { return $publication }
        Start-Sleep -Milliseconds 200
    } while ([DateTime]::UtcNow -lt $deadline)
    throw 'The running Sunshine host did not publish its MAT configuration'
}
function Read-MatManager([string]$Path,$Applied) {
    try {
        $stream = [IO.File]::Open($Path,'Open','Read','ReadWrite,Delete')
        try {
            $reader = [IO.StreamReader]::new($stream,[Text.Encoding]::UTF8)
            $manager = $reader.ReadToEnd() | ConvertFrom-Json
        } finally { $stream.Dispose() }
    } catch [IO.IOException], [UnauthorizedAccessException] { return }
    if ($manager.applied_host_pid -eq $Applied.Id -and $manager.applied_host_created -eq $Applied.Created -and
        $manager.source -eq $Applied.Source) { return $manager }
}
function Wait-MatManagerImage([string]$StateFile,$Applied,[string]$Registered) {
    $wait = [Diagnostics.Stopwatch]::StartNew()
    do {
        $manager = Read-MatManager $StateFile $Applied
        if ($manager.manager_pid -and $manager.manager_created) {
            $image = [Sunshine.MatManagerImage]::Read($manager.manager_pid,$manager.manager_created)
            if ($image -eq $Registered) { return $image }
        }
        Start-Sleep -Milliseconds 200
    } while ($wait.Elapsed.TotalSeconds -lt 5)
    if (!$manager.manager_pid -or !$manager.manager_created) { throw 'Current MAT manager identity missing' }
    if (!$image) { throw 'Current MAT manager PID and creation time do not identify a readable process' }
    throw 'MAT manager running image differs from its task'
}
function Open-MatControlEvent([string]$Name,[Security.AccessControl.EventWaitHandleRights]$Rights) {
    try {
        if ($PSVersionTable.PSEdition -eq 'Core') { return [Threading.EventWaitHandleAcl]::OpenExisting($Name,$Rights) }
        return [Threading.EventWaitHandle]::OpenExisting($Name,$Rights)
    } catch [Threading.WaitHandleCannotBeOpenedException] { return }
}
function Send-MatManagerRequest {
    $request = Open-MatControlEvent 'Global\SunshineMatLiveManagerRequest' 'Modify'
    if (!$request) { return $false }
    try {
        $ack = Open-MatControlEvent 'Global\SunshineMatLiveManagerAck' 'Modify,Synchronize'
        if (!$ack) { return $false }
        try {
            [void]$ack.Reset()
            [void]$request.Set()
            if (!$ack.WaitOne(15000)) { throw 'MAT manager did not acknowledge capture demand' }
            return $true
        } finally { $ack.Dispose() }
    } finally { $request.Dispose() }
}
function Wait-MatManager($Applied,[string]$State,[string]$StateFile) {
    $task = Get-ScheduledTask -TaskName 'Sunshine MAT PCM' -TaskPath '\'
    if ($task.State -ne 'Running') {
        Assert-MatTaskCaller $task
        Start-MatTaskInCurrentSession
    }
    $requested = $false
    $deadline = [DateTime]::UtcNow.AddSeconds(30)
    do {
        $manager = Read-MatManager $StateFile $Applied
        if ($State -eq 'ready' -and !$requested) {
            if (!$manager) { Start-Sleep -Milliseconds 200; continue }
            $priorUpdate = $manager.updated_ms
            $requested = Send-MatManagerRequest
        } elseif ($manager -and ($State -ne 'ready' -or $manager.updated_ms -gt $priorUpdate)) {
            if ($manager.state -eq $State) { return $manager }
            if ($manager.state -eq 'error') { throw "MAT capture failed: $($manager.last_error)" }
        }
        Start-Sleep -Milliseconds 200
    } while ([DateTime]::UtcNow -lt $deadline)
    throw "MAT manager did not reach $State for host $($Applied.Id)/$($Applied.Created)"
}

function Get-MatDiskSettings([string]$Config) {
    $values = @{}
    foreach ($line in [IO.File]::ReadAllLines($Config)) {
        if ($line -cmatch '^[ \t]*(mat_live|mat_source|audio_sink|stream_audio)[ \t]*=[ \t]*(.*)$') {
            $key = $Matches[1]
            # config::parse_option strips # comments outside quotes; the first
            # nonempty setting wins. Preserve the parsed value's original bytes.
            $value = [regex]::Match($Matches[2],'^(?:[^"#]|"(?:\\.|[^"\\])*(?:"|$))*').Value
            if (![string]::IsNullOrWhiteSpace($value) -and !$values.ContainsKey($key)) { $values[$key] = $value }
        }
    }
    $source = if ($values.mat_source -cin 'bed','native') { $values.mat_source } else { 'objects' }
    $truth = @('true','yes','enable','enabled','on','1')
    $audio = !$values.ContainsKey('stream_audio') -or $values.stream_audio -in $truth
    return [pscustomobject]@{Source=$source; Enabled=($audio -and $values.mat_live -in $truth); Sink=[string]$values.audio_sink; Audio=$audio}
}
