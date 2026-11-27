param(
 [Parameter(Mandatory=$true)][string]$Config,
 [Parameter(Mandatory=$true)][string]$Build,
 [Parameter(Mandatory=$true)][string]$Python,
 [Parameter(Mandatory=$true)][string]$Output,
 [ValidateRange(5,1800)][int]$Seconds=60,
 [switch]$SourceTones
)
$ErrorActionPreference='Stop'
. "$PSScriptRoot/mat-service.ps1"
. "$PSScriptRoot/release-install.ps1"
$Config = Resolve-MatPath $Config
$Output = Resolve-MatPath $Output
$Build = Resolve-MatPath $Build
$Python = Resolve-MatPath $Python
if(Test-Path -LiteralPath $Output){throw 'Fresh managed verification directory required'}
$stateFile=Join-Path $env:ProgramData 'Sunshine/MAT/manager.json'
$original=[IO.File]::ReadAllBytes($Config)
$install = Split-Path (Split-Path $Config -Parent) -Parent
$wasRunning = Get-MatServiceRunning $install
$task = Get-MatPcmTask
if (!$task -or $task.State -notin 'Ready','Running') { throw 'Managed bed verification requires an enabled, idle or running Sunshine MAT PCM task' }
$taskWasRunning = $task.State -eq 'Running'
Assert-MatTaskCaller $task
Assert-MatTaskSession $task
$savedSettings = Get-MatDiskSettings $Config
$out=(New-Item -ItemType Directory -Path $Output).FullName
function Apply-Settings {
 if (Get-MatServiceRunning $install) { Stop-MatHost $install }
 Start-MatHost
 return Wait-MatPublication $Config $install
}
function Wait-Bed([string]$State) {
 $applied = Apply-Settings
 if ($applied.Source -ne 'bed' -or $applied.Enabled -ne ($State -ne 'disabled')) {
  throw 'The running host did not apply the requested bed settings'
 }
 if ($State -eq 'error' -and $applied.Sink -ne $missingSink) { throw 'Host did not apply the missing endpoint' }
 return Wait-MatManager $applied $State $stateFile
}
function Stop-Source {
 Set-MatSetting $Config 'mat_live' 'disabled'
 $stopped=Wait-Bed 'disabled'
 if($stopped.publisher_pid){throw 'Disabled manager retained its publisher'}
}
function Start-Source {
 Set-MatSetting $Config 'mat_live' 'enabled'
 return Wait-Bed 'ready'
}
function Verify-Pipe($Manager,[string]$Name,[int]$Duration){
 $result=Join-Path $out ($Name+'.json')
 $checker=Join-Path $PSScriptRoot 'bed_pipe_verify.py'
 if(!(Test-Path -LiteralPath $checker)){$checker=Join-Path $PSScriptRoot '../../tests/mat-live/bed_pipe_verify.py'}
 $arguments='-I "'+$checker+'" --pipe "\\.\pipe\SunshineMatLive-active" --capture-log "'+$Manager.log+'" --output "'+$result+'"'
 if($SourceTones){$arguments+=' --tone-probe "'+(Join-Path $Build 'bed-source-probe.exe')+'" --endpoint "'+$Manager.endpoint+'"'}
 $reader=Start-Process -FilePath $Python -ArgumentList $arguments -WindowStyle Hidden -PassThru -RedirectStandardOutput (Join-Path $out ($Name+'.stdout.log')) -RedirectStandardError (Join-Path $out ($Name+'.stderr.log'))
 Wait-MatPipeVerifier $reader $Duration { Stop-Source } $Name
 $proof=Get-Content -LiteralPath $result -Raw -Encoding utf8 | ConvertFrom-Json
 $capture=Get-Content -LiteralPath $Manager.log -Raw -Encoding utf8
 if($proof.result -ne 'PASS' -or $proof.cycles -lt 40*$Duration -or
    $capture -notmatch ('LEASE_END_ACK cycles='+$proof.cycles+' sha256='+$proof.sha256) -or
    $capture -notmatch 'BED_STOP verified=1'){throw "Native/receiver digest or clean stop mismatch: $Name"}
 return $proof
}
try {
 Set-MatSetting $Config 'mat_source' 'bed'
 $first=Start-Source
 $short=Verify-Pipe $first 'initial' 5
 $second=Start-Source
 if($second.publisher_created -eq $first.publisher_created){throw 'MAT restart reused the old publisher'}
 $missingSink='Sunshine-MAT-missing-'+[guid]::NewGuid().ToString('N')
 Set-MatSetting $Config 'audio_sink' $missingSink
 $missing=Wait-Bed 'error'
 if($missing.publisher_pid){throw 'Missing endpoint retained its publisher'}
 [IO.File]::WriteAllBytes($Config,$original)
 Set-MatSetting $Config 'mat_source' 'bed'
 $recovered=Start-Source
 $soak=Verify-Pipe $recovered 'continuous' $Seconds
 $final=Start-Source
 @{result='PASS';source='bed';initial=$short;continuous=$soak;continuousSeconds=$Seconds;
   restartVerified=$true;endpointLossRecoveryVerified=$true;finalManager=$final;
   shieldConnected=$false;hardwarePlaybackVerified=$false;avSyncVerified=$false} |
  ConvertTo-Json -Depth 7 | Set-Content -LiteralPath (Join-Path $out 'result.json') -Encoding utf8
} finally {
 try {
  try {
   if (Get-MatServiceRunning $install) { Stop-MatHost $install }
  } finally {
   [IO.File]::WriteAllBytes($Config,$original)
   if ($wasRunning) {
    Start-MatHost
    $restored = Wait-MatPublication $Config $install
    if ($restored.Source -ne $savedSettings.Source -or $restored.Enabled -ne $savedSettings.Enabled -or $restored.Sink -cne $savedSettings.Sink) {
     throw 'The restarted host did not apply the restored MAT settings'
    }
   }
  }
 } finally {
  $current = Get-MatPcmTask
  if ($taskWasRunning -and $current.State -eq 'Ready') {
   Start-MatTaskInCurrentSession
   $wait = [Diagnostics.Stopwatch]::StartNew()
   while ((Get-MatPcmTask).State -ne 'Running') {
    if ($wait.Elapsed.TotalSeconds -ge 10) { throw 'The original running MAT task did not restart' }
    Start-Sleep -Milliseconds 200
   }
  } elseif (!$taskWasRunning -and $current.State -eq 'Running') {
   Suspend-MatPcmTask -KeepEnabled
  } elseif (!$current -or $current.State -notin 'Ready','Running') {
   throw 'Could not restore the original MAT task state'
  }
 }
}
