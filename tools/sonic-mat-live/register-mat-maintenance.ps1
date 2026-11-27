# Run the independently installed, protected copy of this script as administrator.
param(
    [Parameter(Mandatory)][string]$Build,
    [Parameter(Mandatory)][string]$ApprovedManifest,
    [Parameter(Mandatory)][ValidatePattern('^[a-fA-F0-9]{64}$')][string]$ApprovedSha256,
    [Parameter(Mandatory)][string]$PreviousManifest,
    [Parameter(Mandatory)][ValidatePattern('^[a-fA-F0-9]{64}$')][string]$PreviousSha256,
    [string]$HostPackage,
    [string]$InstallRoot = (Join-Path ([Environment]::GetFolderPath('ProgramFiles')) 'Sunshine')
)
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot/deployment.ps1"
. "$PSScriptRoot/release-files.ps1"
$install = Resolve-MatPath $InstallRoot
Assert-MatMaintenanceLocation $install $PSScriptRoot
foreach ($name in 'register-mat-maintenance.ps1','install-bed.ps1','deployment.ps1','release-files.ps1','release-install.ps1','mat-service.ps1','deploy-approved-release.ps1') {
    Assert-MatProtectedPath (Join-Path $PSScriptRoot $name)
}
Assert-MatProtectedPath (Join-Path $install 'config/sunshine.conf')
[void](Get-MatServiceTarget $install)
$profileDir = Join-Path $PSScriptRoot ([guid]::NewGuid().ToString('N'))
Initialize-MatDeploymentDirectory $profileDir
$approved = Join-Path $profileDir 'approved.json'
$previous = Join-Path $profileDir 'previous.json'
# The two digests come from the administrator's independent release record.
Copy-MatApprovedFile (Resolve-Path -LiteralPath $ApprovedManifest).ProviderPath $approved $ApprovedSha256
Copy-MatApprovedFile (Resolve-Path -LiteralPath $PreviousManifest).ProviderPath $previous $PreviousSha256
[void](Read-MatRelease $approved -FullHost:([bool]$HostPackage))
[void](Read-MatRelease $previous -Baseline)
$releaseConfig = @{
    Build=(Resolve-Path -LiteralPath $Build).ProviderPath; InstallRoot=$install
    ApprovedManifest=$approved; PreviousManifest=$previous; Source='applied'
}
if ($HostPackage) { $releaseConfig.HostPackage=(Resolve-Path -LiteralPath $HostPackage).ProviderPath }
$registration = Join-Path $profileDir 'deployment.json'
$releaseConfig | ConvertTo-Json | Set-Content -LiteralPath $registration -Encoding utf8
Assert-MatProtectedPath $registration
$entry = Join-Path $PSScriptRoot 'deploy-approved-release.ps1'
if ($entry -match '\$\(') { throw 'Task argument substitution is not allowed in the maintenance path' }
$shell = Join-Path ([Environment]::SystemDirectory) 'WindowsPowerShell/v1.0/powershell.exe'
$sid = [Security.Principal.WindowsIdentity]::GetCurrent().User.Value
$name = 'Sunshine MAT Deployment'
$scheduler = New-Object -ComObject 'Schedule.Service'
$scheduler.Connect()
$definition = $scheduler.NewTask(0)
$definition.Principal.UserId = $sid
$definition.Principal.LogonType = 3 # TASK_LOGON_INTERACTIVE_TOKEN
$definition.Principal.RunLevel = 1 # TASK_RUNLEVEL_HIGHEST
$definition.Settings.MultipleInstances = 2 # TASK_INSTANCES_IGNORE_NEW
$definition.Settings.ExecutionTimeLimit = 'PT0S'
$definition.Settings.DisallowStartIfOnBatteries = $false
$definition.Settings.StopIfGoingOnBatteries = $false
$action = $definition.Actions.Create(0)
$action.Path = $shell
$action.Arguments = '-NoProfile -NonInteractive -ExecutionPolicy RemoteSigned -File "{0}" -Registration "{1}"' -f $entry,$registration
$action.WorkingDirectory = $PSScriptRoot
$security = "D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;GRGX;;;$sid)"
# Register the fixed action and its security descriptor in the same operation.
[void]$scheduler.GetFolder('\').RegisterTaskDefinition($name,$definition,6,$sid,$null,3,$security)
[pscustomobject]@{task=$name; action=$entry; registration=$registration; approvedSha256=$ApprovedSha256}
