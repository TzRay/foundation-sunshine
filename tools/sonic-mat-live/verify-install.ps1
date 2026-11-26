param([string]$InstallRoot = (Join-Path $env:ProgramFiles 'Sunshine'))
$ErrorActionPreference = 'Stop'

# Compare the installed host payload with the capture selected by Task Scheduler.
# A running task can keep using a different version after a host-only upgrade.
$task = Get-ScheduledTask -TaskName 'Sunshine MAT PCM'
$action = @($task.Actions)
if ($action.Count -ne 1) { throw 'The MAT capture task must have a single executable action.' }
$installed = Get-Item -LiteralPath (Join-Path $InstallRoot 'tools\mat-capture\sunshine-plugin-mat-capture.exe')
$registered = Get-Item -LiteralPath $action[0].Execute.Trim('"')
$owner = Get-Content -LiteralPath (Join-Path $env:ProgramData 'Sunshine\MAT\manager.json') -Raw -ErrorAction SilentlyContinue
$manager = if ($owner) { $owner | ConvertFrom-Json }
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
$live = if ($manager.manager_pid -and $manager.manager_created) { [Sunshine.MatManagerImage]::Read($manager.manager_pid, $manager.manager_created) }
$installedHash = (Get-FileHash -Algorithm SHA256 -LiteralPath $installed.FullName).Hash
$taskHash = (Get-FileHash -Algorithm SHA256 -LiteralPath $registered.FullName).Hash
$liveHash = if ($live) { (Get-FileHash -Algorithm SHA256 -LiteralPath $live).Hash }
[pscustomobject]@{
    task = $task.TaskName
    state = [string]$task.State
    installedComponent = $installed.FullName
    installedSha256 = $installedHash
    taskComponent = $registered.FullName
    taskSha256 = $taskHash
    installationMatchesTask = $installedHash -eq $taskHash
    runningImage = $live
    runningSha256 = $liveHash
    runningImageMatchesTask = if ($live) { $live -eq $registered.FullName -and $liveHash -eq $taskHash } else { $null }
}
