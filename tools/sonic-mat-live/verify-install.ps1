param(
    [string]$InstallRoot = (Join-Path ([Environment]::GetFolderPath('ProgramFiles')) 'Sunshine'),
    [ValidateSet('objects','bed','native')][string]$Source,
    [switch]$Offline,
    [hashtable]$ExpectedFiles
)
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot/mat-service.ps1"
$InstallRoot = Resolve-MatPath $InstallRoot
$installed = Get-Item -LiteralPath (Join-Path $InstallRoot 'tools/mat-capture/sunshine-plugin-mat-capture.exe')
$hash = (Get-FileHash -LiteralPath $installed.FullName).Hash
$components = @{}
foreach ($name in 'sunshine-audio-route.exe','sunshine-plugin-mat-capture.exe','sunshine-plugin-object-tap','sunshine-sonic-mat-worker') {
    $pattern = if ($name.EndsWith('.exe')) { $name } else { "$name-*.dll" }
    $files = @(Get-ChildItem -LiteralPath $installed.DirectoryName -Filter $pattern -File | Where-Object {
        $relative = 'tools/mat-capture/'+$_.Name
        if ($ExpectedFiles) { $ExpectedFiles.ContainsKey($relative) }
        elseif ($_.Extension -eq '.dll') {
            $record = Get-MatRetainedRecord $InstallRoot @{path=$relative;sha256=(Get-FileHash -LiteralPath $_.FullName).Hash}
            !$record -or !(Test-Path -LiteralPath $record) -or [IO.File]::ReadAllText($record) -ne $relative
        } else { $true }
    })
    if ($files.Count -ne 1) { throw "Expected one active MAT component matching $pattern" }
    $digest = (Get-FileHash -LiteralPath $files[0].FullName).Hash.ToLowerInvariant()
    if ($ExpectedFiles -and $ExpectedFiles['tools/mat-capture/'+$files[0].Name] -ne $digest) { throw "MAT component differs from approved release: $name" }
    if (!$name.EndsWith('.exe') -and $files[0].Name -ne ($name+'-'+$digest.Substring(0,16)+'.dll')) { throw "Incorrect MAT library identity: $name" }
    $components[$name] = [pscustomobject]@{path=$files[0].FullName; sha256=$digest}
}
$config = Join-Path $InstallRoot 'config/sunshine.conf'
if (!$Offline) {
    $applied = Wait-MatPublication $config $InstallRoot
    if ($Source -and $Source -ne $applied.Source) { throw 'Running host has a different MAT source' }
    $Source = $applied.Source
} elseif (!$Source) { throw 'Offline verification requires the intended source' }
# Get-Process.Path can be empty for the task's elevated process even when the
# normal user's limited query permission suffices for the image and start time.
if (-not ('Sunshine.MatManagerImage' -as [type])) {
    Add-Type -TypeDefinition @'
using System.Runtime.InteropServices;
using System.Security.Principal;
using System.Text;
using Microsoft.Win32.SafeHandles;
namespace Sunshine {
    public static class MatManagerImage {
        [DllImport("kernel32.dll")]
        static extern SafeProcessHandle OpenProcess(uint access, bool inherit, uint pid);
        [DllImport("kernel32.dll")]
        static extern bool GetProcessTimes(SafeProcessHandle process, out long created, out long exited, out long kernel, out long user);
        [DllImport("advapi32.dll", SetLastError=true)]
        static extern bool OpenProcessToken(SafeProcessHandle process, uint access, out SafeAccessTokenHandle token);
        [DllImport("advapi32.dll", SetLastError=true)]
        static extern bool GetTokenInformation(SafeAccessTokenHandle token, int kind, out int value, int size, out int used);
        public static string Token(uint pid, long created, out bool elevated) {
            elevated = false;
            using (var process = OpenProcess(0x1000, false, pid)) {
                long start, exit, kernel, user;
                SafeAccessTokenHandle token;
                if (process.IsInvalid || !GetProcessTimes(process, out start, out exit, out kernel, out user) ||
                    start != created || !OpenProcessToken(process, 8, out token)) return null;
                using (token) using (var identity = new WindowsIdentity(token.DangerousGetHandle())) {
                    int value, used;
                    if (!GetTokenInformation(token, 20, out value, sizeof(int), out used)) return null;
                    elevated = value != 0;
                    return identity.User.Value;
                }
            }
        }
        [DllImport("kernel32.dll", CharSet=CharSet.Unicode)]
        static extern bool QueryFullProcessImageNameW(SafeProcessHandle process, uint flags, StringBuilder image, ref int size);
        public static string Read(uint pid, long created) {
            using (var process = OpenProcess(0x1000, false, pid)) {
                long start, exit, kernel, user;
                if (process.IsInvalid || !GetProcessTimes(process, out start, out exit, out kernel, out user) || start != created) return null;
                var path = new StringBuilder(32768);
                var size = path.Capacity;
                return QueryFullProcessImageNameW(process, 0, path, ref size) ? path.ToString() : null;
            }
        }
    }
}
'@
}
$result = [ordered]@{ source=$Source; installedComponent=$installed.FullName; installedSha256=$hash; offline=[bool]$Offline; components=$components }
if ($Source -eq 'objects') {
    if (!$Offline -and $applied.Enabled) {
        $pattern = '(?:^|\s)--automatic\s+' + $applied.Id + '\s+' + $applied.Created + '(?=\s)'
        $deadline = [DateTime]::UtcNow.AddSeconds(20)
        do {
            $children = @(Get-CimInstance Win32_Process -Filter "Name = 'sunshine-plugin-mat-capture.exe' AND ParentProcessId = $($applied.Id)" |
                Where-Object { $_.ExecutablePath -eq $installed.FullName -and $_.CommandLine -match $pattern })
            if (!$children.Count -and !(Get-Process -Name audiodg -ErrorAction SilentlyContinue)) { break }
            if ($children.Count -eq 1) {
                $child = Get-Process -Id $children[0].ProcessId -ErrorAction SilentlyContinue
                if ($child) {
                    $created = $child.StartTime.ToFileTimeUtc()
                    if ($created -ge $applied.Created -and [Sunshine.MatManagerImage]::Read($child.Id,$created) -eq $installed.FullName) {
                        $elevated = $false
                        $hostElevated = $false
                        $owner = [Sunshine.MatManagerImage]::Token($applied.Id,$applied.Created,[ref]$hostElevated)
                        $publisher = [Sunshine.MatManagerImage]::Token($child.Id,$created,[ref]$elevated)
                        if (!$publisher -or $publisher -ne $owner -or (($ExpectedFiles -or $hostElevated) -and !$elevated)) {
                            throw 'Objects publisher token differs from the expected host account or elevation'
                        }
                        $result.runningImage = $installed.FullName
                        $result.publisherPid = $child.Id
                        $result.publisherCreated = $created
                        $result.publisherSid = $publisher
                        $result.publisherElevated = $elevated
                        break
                    }
                }
            }
            Start-Sleep -Milliseconds 200
        } while ([DateTime]::UtcNow -lt $deadline)
        if (!$result.runningImage) {
            if (Get-Process -Name audiodg -ErrorAction SilentlyContinue) { throw 'The current host has no matching live objects capture process' }
            $result.publisherState = 'pending-audio-engine'
        } else { $result.publisherState = 'identified' }
    }
} else {
    $task = Get-ScheduledTask -TaskName 'Sunshine MAT PCM' -TaskPath '\'
    $actions = @($task.Actions)
    $dir = Join-Path ([Environment]::GetFolderPath('ProgramFiles')) "SunshineSonicMatLive/$hash"
    $registered = Join-Path $dir $installed.Name
    $stateDir = Join-Path ([Environment]::GetFolderPath('CommonApplicationData')) 'Sunshine/MAT'
    if ($actions.Count -ne 1 -or $actions[0].Execute.Trim('"') -ne $registered) { throw 'Unexpected MAT task action' }
    $workerHash = $components['sunshine-sonic-mat-worker'].sha256
    $worker = Join-Path $dir ("sunshine-sonic-mat-worker-{0}-{1}.dll" -f $workerHash,$hash.Substring(0,16))
    $expectedArgs = '--supervise-bed "{0}" "{1}" "{2}"' -f $config,$stateDir,$worker
    if ($actions[0].Arguments -ne $expectedArgs -or (Get-FileHash -LiteralPath $worker).Hash -ne $workerHash) {
        throw 'MAT task selects another configuration or worker'
    }
    $taskHash = (Get-FileHash -LiteralPath $registered).Hash
    if ($taskHash -ne $hash) { throw 'MAT task uses a different capture executable' }
    $result.task = $task.TaskName
    $result.state = [string]$task.State
    $result.taskComponent = $registered
    $result.taskSha256 = $taskHash
    $result.installationMatchesTask = $true
    if (!$Offline) {
        $manager = Read-MatManager (Join-Path $stateDir 'manager.json') $applied
        if (!$manager -or !$manager.manager_pid -or !$manager.manager_created) { throw 'Current MAT manager identity missing' }
        $result.runningImage = [Sunshine.MatManagerImage]::Read($manager.manager_pid,$manager.manager_created)
        if ($result.runningImage -ne $registered) { throw 'MAT manager running image differs from its task' }
        $result.runningImageMatchesTask = $true
    }
}
[pscustomobject]$result
