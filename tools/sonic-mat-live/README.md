# Native sources to a dedicated MAT worker

Windows packages bundle the publisher, tap, worker and MinHook notice under
`tools/mat-capture`. Users enable MAT in the Web UI and apply the setting;
Sunshine starts capture, requesting Windows elevation only when needed, and
signals cooperative stop on shutdown. No user script or copied parameter is
required. Automatic selection requires one unambiguous audiodg; unsupported
components or ambiguous engines fail visibly, without changing endpoints or
trying several engines. The following manual commands are developer diagnostics.

Host builds bundle these components by default. For a MinGW-only build without
Visual Studio, configure Sunshine with `-DSUNSHINE_BUILD_MAT_CAPTURE=OFF`.
This omits the MAT build target and packaged capture files; normal Sunshine
builds no longer invoke MSVC for MAT. Leave the option enabled to bundle capture.

This opt-in tool captures pre-mix object passes and hands owned PCM/XYZ/gain to
the dedicated native worker, then publishes complete IEC carrier cycles through
the private live pipe. The selected UUYC/plugin route uses
`sunshine-plugin-object-tap.dll` and `sunshine-plugin-mat-capture.exe`.
Objects remain the default source. The same publisher now accepts explicit
`manage-live.ps1 -Source bed -Endpoint <id|default>` for 48 kHz float32 stereo,
5.1 or 7.1 endpoint PCM. Bed mode submits a full static 7.1.4 bed with absent
channels silent; it installs no object-tap hooks and keeps a silent render stream
active so an idle endpoint continues producing capture packets. A manually
started bed capture uses the endpoint resolved at startup.

## Managed Sunshine integration

With the matching Sunshine build, select `mat_live = enabled` and
`mat_source = bed` or `mat_source = native`. The managed source uses `audio_sink` (name or endpoint ID);
an empty value follows the current default output. Bed capture does not select
the Opus virtual-sink policy. The interactive-user publisher selects and restores
the default output for each MAT lease.

When the selected endpoint or mix format changes, the manager retires the old
publisher. A recovery-capable client can resume audio in the current video
session. An explicit capture stop sends EOS so the client can drain buffered audio.

`native` forwards the Windows endpoint's own Dolby MAT output, preserving the
system mix, height/object audio and metadata instead of re-encoding loopback PCM.
Select an endpoint already configured for Dolby Atmos for home theater. A silent
shared-mode render client keeps that endpoint's Windows graph active; application
audio still passes through the normal Windows renderer. Two pinned callbacks
bind the copied output to the explicit endpoint and Dolby implementation.
No old startup frames or synthetic MAT are inserted. Client PLAY still selects
current complete cycles, so receiver acquisition from an ongoing stream remains
a hardware acceptance requirement.

The capture runtime includes the audio route helper, capture executable, object
tap and MAT worker. `native-output-capture.exe` also
provides bounded `--capture-endpoint` / `--publish-endpoint` diagnostics. Native
output uses actual callback completion QPC, not a calibrated original media PTS.
It rejects missing callbacks, renderer changes and invalid cycles. A device
invalidation ends the current epoch and permits the manager to retry only after
the helper has stopped and both original entries have been restored. Unsupported
formats fail; they do not silently fall back to the PCM-bed source.

### Approved Windows updates

1. On the independent release machine, use `new-release-manifest.ps1 -Package <packaged-root> -Version <version> -Output <new-json>`. It lists `sunshine.exe`, all files in `assets/web` and all files in `tools/mat-capture`, including the packaged scripts, notice and content-named DLLs. Record the manifest SHA-256 through your release approval channel. Obtain the previous installed release's approved inventory the same way. For a legacy baseline with additional historical files, approve their paths and digests individually before migration. Building a digest on the candidate machine alone cannot approve a release.
2. On the host, install the reviewed maintenance kit under a dedicated administrator-owned directory in Program Files. Copy `register-mat-maintenance.ps1`, `deploy-approved-release.ps1`, `install-bed.ps1`, `restore-mat-release.ps1`, `deployment.ps1`, `release-files.ps1`, `release-install.ps1` and `mat-service.ps1` from that reviewed release. If using a raw MSVC build as input, also include `verify-install.ps1`. Ordinary users need read access only. Existing installations of the old deployment task need an explicit administrative replacement. Record its principal, action and script digest and disable it before migration. The capture task has the separate name `Sunshine MAT PCM`.
3. As the signed-in administrator, invoke the **protected** `register-mat-maintenance.ps1` with `-ApprovedManifest`, `-ApprovedSha256`, `-PreviousManifest`, `-PreviousSha256`, and `-Build <packaged-tools/mat-capture-or-native-build>`. Add `-HostPackage <packaged-root>` to update the host/Web, and `-InstallRoot` for a custom protected installation. Registration pins both approved manifests and the fixed candidate locations. It creates an on-demand task. When the stream is idle, run the registered `Sunshine MAT Deployment` task. The task takes its audio source and sink from the host's applied configuration, or the saved configuration when the service is stopped.
4. The result and rollback inventory are under `<install>/.mat-releases/<transaction>/`. `installed-pending-first-start` records an offline installation. A running check records the new host PID, FILETIME and component identity. To revert, run the protected `restore-mat-release.ps1 -Transaction <transaction> -InstallRoot <install>` after streaming ends. It checks the approved previous inventory, restores the full previous Web directory, original configuration bytes, capture task and service state. If a process was interrupted during switching, the next invocation completes recovery before processing the new candidate.

For a manual bed installation, the protected `install-bed.ps1` accepts `-Build`, the two **protected** manifests, optional `-HostPackage` and `-AudioSink <name-or-ID>`. `-Source` also accepts `native`, `objects` or `applied`. `-VerifyRunning` temporarily starts a stopped service. For the optional live bed pipe check, install the reviewed `verify-managed-bed.ps1` and `tests/mat-live/bed_pipe_verify.py` beside the protected kit, provide a protected `-Python <python.exe>`, and place the reviewed `bed-source-probe.exe` there when using `-SourceTones`. Managed bed/native capture uses the current interactive user's logon task for access to Dolby's user registration. Objects capture is launched by the host.

The maintenance transaction drains the host and its capture child. It preserves
an occupied, previously approved hash-named DLL until Windows releases the file.
The protected record in `.mat-releases/retained` identifies its exact bytes.
Native Inno packages remember the full SHA-256 digests of their seven MAT
files. During an upgrade, Setup checks the old installation's ACLs before
repairing permissions, then verifies the files after quiescence. A MAT-to-MAT
update records both former library hashes as one protected entry under
`.mat-releases/inno`. For older registered packages it can read the pinned
library names and full digests from the previous capture image. A reinstall
or downgrade can select a recorded library again.
For a custom directory the installation and its inventory must be protected.
An ancestor may allow creating siblings if ordinary users cannot delete or
replace the existing path or change its permissions or attributes.
On a confirmed local fixed NTFS volume root, Modify on the root itself is
also allowed when users cannot delete children or change permissions or ownership.
Substituted or network drive letters cannot supply this trusted root.
The separate PowerShell maintenance entry requires an installation under Program Files.

When installing a package without MAT over an older MAT installation, the
previous native package inventory authenticates the whole runtime. Approved
maintenance also publishes its input manifest to the protected
`.mat-releases/maintenance-current.json` on install and rollback. Setup
uses that inventory if all seven installed files match it, or the native
package inventory if a later native install superseded it. For a
legacy package, place its independently reviewed release manifest in
`<install>/.mat-releases/inno-previous.json` and supply its approved SHA-256
to Setup as `/MATPREVIOUSSHA256=<64 hex digits>`. The same approval allows
conversion of a protected portable installation. Disable any separate,
enabled MAT manager for this host first. Setup parks the verified, idle
runtime under `.mat-releases/inno-disabled-<id>`. Setup restores it on exit
if the file installation did not reach `ssPostInstall`. An interrupted move retains the directory as
`inno-disabled.pending` for the next verified recovery. Once an ordinary
package has registered its installation, recovery archives the former runtime.
If the old approval is missing, it stays offline until the original manifest
and its independent digest are supplied. Unknown files,
insufficient permissions or occupied files stop the change.
An occupied ordinary executable leaves the previous release in place. Run
maintenance from the existing manager's signed-in session when it is active.
Offline registration starts the manager on the next logon or demand. If the
running host has no audio engine during objects verification, the result is
`installed-pending-audio-engine`. Verify the publisher again with the engine active.

The supervisor follows the host PID/creation time, enable/source flags, endpoint format
and audiodg PID/creation time. It waits for the previous publisher to stop and
clean up before starting a new epoch. An enabled MAT request starts
the installed task if absent and asks the manager to retry a failed/missing
capture. A running capture is reused. Requests do not enable a disabled MAT
configuration. Host acknowledgement and source preparation share a 12-second
budget. An occupied source returns RTSP 503 immediately. Incomplete worker
cleanup or route restoration blocks replacement.
`sunshine-plugin-mat-capture.exe --stop-manager` requests an orderly stop.
Status and per-run logs are in `%ProgramData%\Sunshine\MAT`.

Internal worker protocol v5 retains source capture QPC separately from encoding
completion QPC. Only bed source rounds follow WASAPI directly; warm/drain and
object capture retain timer pacing. Ready requires source-stage carrier data;
warm-up alone is insufficient. These software checks do not verify AVR clock
synchronization. When host MAT is enabled, an unavailable requested MAT source
returns RTSP 503; changing an accepted MAT negotiation to another codec returns
415. Ordinary non-MAT clients retain their usual audio behavior.

Drain cycles and the pipe END record continue the source timeline. They do not
switch back to completion/wall-clock QPC, which can regress relative to the
capture timestamp of a virtual endpoint. This is timestamp bookkeeping, not a
measurement of the receiver's playback clock.

The private ABI is pinned to audioeng.dll 10.0.26100.9711, timestamp 0x0627570d,
image size 0x1ef000 and SHA256
`3936bffdc4aa365e74c9995359f2821aaf759a14155a180cfa95764962b9f1d3`; the verified
builds live only in `src/spatial_audio/mat_compat.h`.
The launcher checks the explicit PID/creation time, system/native component
identities and reviewed DLL hashes. Object mode also checks original callback
bytes; bed preflight checks the selected endpoint format without starting it. This is an opt-in
development path, not a general Windows capture API.

The object bridge accepts one renderer, 48 kHz/480-frame full-span dynamic
objects and 7.1.4 static channels, with at most 20 complete inputs in total.
Static channels keep their AudioObjectType, including LFE; no XYZ is invented.
Unsupported static types, multiple sources for one bed channel (mixing is not
implemented), fragmented objects, other rates, missing inputs and multiple active renderers fail the session. No
resampling, inferred silence, catch-up or sample-file input is provided.

A paired successful plugin Process can return buffered headphone output with no
object Submit. Such output-only drains do not create MAT object input, advance
its sequence or retire objects. Zero-output missing-object passes, partial object
loss and capture record gaps still fail; no silence or timed frame is inferred.

Build with CMake, Visual Studio C++ tools and the Windows SDK. CMake fetches
MinHook at `c3fcafdc10146beb5919319d0683e44e3c30d537`:

```powershell
./tools/sonic-mat-live/build.ps1 -Output ./build/mat-capture-new
```

The build and CI share the suite listed by `ctest --test-dir ./build/mat-capture-new -C Release -N`.
It covers capture options, object bridge, static-bed
mapping, route ownership, component compatibility, paired callbacks, dynamic-only
and 12 static + 2 dynamic IPC, source-clock IPC, private pipe lifecycle, native
output binding/restoration, and byte-preserving native relay.
The IPC tests run 1300 rounds with a FAKE worker and check exact type, PCM, gain,
position and EOS. The pipe suite also checks automatic stop/owner exit and
missing-installation failure; the package test stages files and checks embedded
DLL identities. CI builds the runtime too; it never attaches to audiodg, loads a
vendor encoder, starts a signal source or needs administrator privileges.
`bed-probe` is an opt-in bounded native-encoder diagnostic; `bed-source-probe
--endpoint <id|default>` plays one second of quiet per-channel tones and checks
one second of idle capture. Neither runs as part of regular CTest.

Preflight and Start first print one `COMPONENT` line each for `audioeng.dll` and
Dolby Access (version, SHA256, `supported`/`missing`/`unsupported`). Builds not
listed in `src/spatial_audio/mat_compat.h` end with exit code 3 before any hook or
elevation; `manage-live.ps1` reports them and Status shows `Unsupported`. Dolby
Access is located through its package family, so Store version folders and other
install drives work as long as the DLL contents are verified.

`manage-live.ps1` defaults to read-only `Preflight`. `Start` requires the exact
engine identity, reviewed build, fresh output and an explicit `-Continuous` or
`-Seconds 1..60`. `Status` and `Stop` take that run's `capture.json`, validate
publisher/engine identity and report observed readiness or verified restoration.
Start exposes the fixed local `SunshineMatLive-active` pipe. On first use, enable
MAT in the Sunshine UI, save and apply (restart Sunshine), then run Start.
Subsequent tool starts/restarts connect without copying any
configuration. Only one capture publisher can own this endpoint at a time.

For an explicitly requested soak test, the source generator accepts
`spatial-probe --emit --long-run --seconds 1800 --endpoint <id> --objects 2 --bed-7.1.4`.
`--long-run` raises the source duration limit to 3600 seconds; the default remains
60 seconds. Pair it with a separately authorized `-Continuous` capture and stop
that capture while the source is still active, before closing the source.

The host verifies the elevated publisher, protected deployment location and
executable content hash before exchanging capture commands.
There is no UAC, endpoint change, installed-host edit, automatic restart or retry.
The standalone Preflight and Start commands read `build.json` and verify four
runtime files: the audio route helper, plugin publisher, plugin tap and native
worker. The build manifest contains their required
content hashes; source trees, documentation and test executables are not runtime prerequisites.
Start deploys below Program Files and rejects untrusted owners, writable ACLs
or reparse points on the deployment path/files; it never repairs an existing ACL.
Each deployed copy must match its `build.json` hash (a build file replaced after
the manifest check is removed and rejected). Start runs its elevated preflight
and passes tap/worker hashes from the verified copies and manifest only, never
from the user-writable build directory.
Native attachment requires the operator's current authorization; running software
tests does not authorize it.

`spatial-probe.exe` is a separate endpoint inventory and explicit live-generated
object source for a separately authorized test. It does not change the default
endpoint. Enable MAT in Sunshine as described in
[MAT-HOST](../../docs/MAT-HOST.md).
For an explicitly authorized generated test, `--emit --bed-7.1.4 --objects 2`
requires the full static mask before stream activation and submits a distinct
live signal to each of the 12 bed channels plus two moving objects. It does not
substitute a smaller layout or replay a file.

Historical native reports and abandoned paths remain on the
[archive branch](https://github.com/AlkaidLab/foundation-sunshine/tree/codex/mat-history-20261023).
The separate Sonic HRTF capture entry/tap and its tests were archived at
[`d006e4b`, codex/mat-sonic-archive-20261023](https://github.com/AlkaidLab/foundation-sunshine/tree/codex/mat-sonic-archive-20261023).
The current build retains the shared bridge, native session and plugin regressions.
They do not establish current game compatibility, A/V timing or HDMI/Atmos output.

The paired recorder has eight fixed encoder bindings. Distinct empty domains
can run concurrently with the selected object domain; overlapping passes or
reset/destroy during a pass on the same encoder still fail. Producers reserve bounded queue
tickets and publish a completion marker after copying; the reader never skips an
unfinished ticket. QPC ordering is checked per domain, not across independent
threads. No callback waits, allocations or silent drops are introduced.
Only one object-bearing domain is encoded. The private capture IPC is version 7;
rebuild the tap and publisher together. This does not change the MAT wire protocol.
The paired tap also preserves the native stream content type at description +12,
through input protocol v2 and object retirement, to the pinned encoder. It does
not assign a content type to loopback PCM or manufacture Atmos metadata. Content
type preservation alone does not establish receiver Atmos recognition.
On capture failure, `PLUGIN_DIAGNOSTIC` records the first failed guard and callback
counters. No logging is performed from audio callbacks.
`firstFault` is 1 for a record validation failure, 2 for a renderer binding,
3 for nested rendering, 4 for invalid render frames, 5 for an unsupported extended
submission, or 6 for an unbound callback. The three arguments provide the guard's
observed values. The original failure and stop behavior is preserved.
Assembler rejections additionally print `PLUGIN_RECORD_REJECT` with the specific
failed check and record metadata; PCM samples are not logged.
