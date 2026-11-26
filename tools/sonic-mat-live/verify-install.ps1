param(
    [string]$InstallRoot = (Join-Path ([Environment]::GetFolderPath('ProgramFiles')) 'Sunshine'),
    [ValidateSet('objects','bed','native')][string]$Source,
    [switch]$Offline
)
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot/mat-service.ps1"
$installed = Get-Item -LiteralPath (Join-Path $InstallRoot 'tools/mat-capture/sunshine-plugin-mat-capture.exe')
$hash = (Get-FileHash -LiteralPath $installed.FullName).Hash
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
using System.Text;
using Microsoft.Win32.SafeHandles;
namespace Sunshine {
    public static class MatManagerImage {
        [DllImport("kernel32.dll")]
        static extern SafeProcessHandle OpenProcess(uint access, bool inherit, uint pid);
        [DllImport("kernel32.dll")]
        static extern bool GetProcessTimes(SafeProcessHandle process, out long created, out long exited, out long kernel, out long user);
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
$result = [ordered]@{ source=$Source; installedComponent=$installed.FullName; installedSha256=$hash; offline=[bool]$Offline }
if ($Source -eq 'objects') {
    if (!$Offline -and $applied.Enabled) {
        $pattern = '(?:^|\s)--automatic\s+' + $applied.Id + '\s+' + $applied.Created + '(?=\s)'
        $deadline = [DateTime]::UtcNow.AddSeconds(20)
        do {
            $children = @(Get-CimInstance Win32_Process -Filter "Name = 'sunshine-plugin-mat-capture.exe' AND ParentProcessId = $($applied.Id)" |
                Where-Object { $_.ExecutablePath -eq $installed.FullName -and $_.CommandLine -match $pattern })
            if ($children.Count -eq 1) {
                $child = Get-Process -Id $children[0].ProcessId -ErrorAction SilentlyContinue
                if ($child) {
                    $created = $child.StartTime.ToFileTimeUtc()
                    if ($created -ge $applied.Created -and [Sunshine.MatManagerImage]::Read($child.Id,$created) -eq $installed.FullName) {
                        $result.runningImage = $installed.FullName
                        $result.publisherPid = $child.Id
                        $result.publisherCreated = $created
                        break
                    }
                }
            }
            Start-Sleep -Milliseconds 200
        } while ([DateTime]::UtcNow -lt $deadline)
        if (!$result.runningImage) { throw 'The current host has no matching live objects capture process' }
    }
} else {
    $task = Get-ScheduledTask -TaskName 'Sunshine MAT PCM' -TaskPath '\'
    $actions = @($task.Actions)
    $dir = Join-Path ([Environment]::GetFolderPath('ProgramFiles')) "SunshineSonicMatLive/$hash"
    $registered = Join-Path $dir $installed.Name
    $stateDir = Join-Path ([Environment]::GetFolderPath('CommonApplicationData')) 'Sunshine/MAT'
    if ($actions.Count -ne 1 -or $actions[0].Execute.Trim('"') -ne $registered) { throw 'Unexpected MAT task action' }
    $workers = @(Get-ChildItem -LiteralPath $installed.DirectoryName -Filter 'sunshine-sonic-mat-worker-*.dll')
    if ($workers.Count -ne 1) { throw 'Expected one packaged MAT worker' }
    $workerHash = (Get-FileHash -LiteralPath $workers[0].FullName).Hash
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
