# The service process launches sunshine.exe. Its own PID is not the MAT owner.
function Get-MatHostIdentity([string]$InstallRoot) {
    $path = Join-Path $InstallRoot 'sunshine.exe'
    $hosts = @(Get-Process -Name sunshine -ErrorAction SilentlyContinue | Where-Object Path -eq $path)
    if ($hosts.Count -gt 1) { throw "Multiple hosts use $path" }
    if ($hosts) {
        return [pscustomobject]@{ Id=$hosts[0].Id; Created=$hosts[0].StartTime.ToFileTimeUtc() }
    }
}
function Get-MatServiceRunning {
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
    Stop-Service SunshineService
    (Get-Service SunshineService).WaitForStatus('Stopped',[TimeSpan]::FromSeconds(20))
    Wait-MatHostExit $InstallRoot
}
function Start-MatHost { Start-Service SunshineService }

function Set-MatSetting([string]$Config,[string]$Key,[string]$Value) {
    if ($Value -match '[\r\n]') { throw "Invalid value for $Key" }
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
    if (!(Test-Path -LiteralPath $Path -PathType Leaf)) { return }
    $manager = Get-Content -LiteralPath $Path -Raw -Encoding utf8 | ConvertFrom-Json
    if ($manager.applied_host_pid -eq $Applied.Id -and $manager.applied_host_created -eq $Applied.Created -and
        $manager.source -eq $Applied.Source) { return $manager }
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
    if ((Get-ScheduledTask -TaskName 'Sunshine MAT PCM' -TaskPath '\').State -ne 'Running') {
        Start-ScheduledTask -TaskName 'Sunshine MAT PCM' -TaskPath '\'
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
