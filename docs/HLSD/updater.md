# In-app updater — High Level Design

## Why it exists

OrcaSlicer is installed by many routes: an NSIS installer, a portable zip, a DMG, an
AppImage, Flatpak, the Microsoft Store, or a distribution package. Before this
subsystem the application could only tell the user that a newer release existed and
open a browser; what to download, and whether the application could replace itself,
was left to them.

The updater answers three separate questions:

- **What is newer?** Resolved from two inputs: the running build's identity and the
  channel the user picked.
- **What kind of install is this?** A flavour derived from the filesystem, which
  decides whether an artifact can be downloaded or installed at all.
- **How does the new build get in place?** Either the application replaces itself with
  a small helper process, or it hands the user the right file and gets out of the way.

The work is split so that the first question is pure and testable, and the third is
the only part that needs a platform-specific implementation.

## Channels and identity

A channel says which releases may be offered:

| Channel | Release it resolves to | Skip is keyed by |
|---|---|---|
| Stable | the newest tag that is not a prerelease | version |
| Pre-Release | the newest tag of any kind, alpha, beta, rc or final | version |

`update_channel_from_key()` maps the stored string; anything unrecognised resolves to
Stable, so a damaged configuration can only ever be more conservative.

The identity of a build is the **digest of the artifact it came from**, not its
version string. The digest is recorded by the install itself and read on the next start.

A release is offered even when it has no digest or no asset for this platform: the
caller then opens the Store, Flathub or the release page instead of installing. A
release that cannot be installed is still news, and hiding it would leave the user
on a stale build forever.

Switching channel offers that channel's current artifact even when it sorts lower, so
a pre-release user who chooses Stable graduates to the final release. That candidate is
marked as a downgrade (`is_downgrade`): it is still offered, because that is what the
switch asks for, but an automatic check never downloads it in the background, and the
dialog says it is older than the installed version. A build installed
outside the application carries no channel, so the channel is read from its version
instead: `-dev`, `-rc`, `-beta` and `-alpha` are pre-release, the rest stable, and an
unparseable version counts as stable. That inferred channel may only switch to a candidate that
does not sort lower, and a version that cannot be compared takes no switch at all:
otherwise a hand-installed `2.6.0-rc1` would be offered an older stable on a switch,
and a click would replace a newer build with an older one.

`resolve_update()` performs the whole decision and returns a candidate plus a reason
string for the log. It is pure — no network, no wx, no globals — so every rule above
is covered by `tests/libslic3r/test_update_channel.cpp` without a fixture; the cache,
marker and lock rules below are covered by `tests/libslic3r/test_update_handoff.cpp`.

## Install flavours

The flavour is decided once per run from filesystem and environment facts:

| Flavour | Recognised by | Update path |
|---|---|---|
| `windows_installer` | `uninstall.exe` beside the executable | in-app |
| `windows_portable` | neither that file nor a build tree | direct download |
| `macos_bundle` | running from `.app/Contents/MacOS`, writable volume | Sparkle |
| `linux_appimage` | `$APPIMAGE` and `$APPDIR`, executable under `$APPDIR` | direct download |
| `flatpak` | `/.flatpak-info` | Flathub page |
| `msix` | Windows package identity | Microsoft Store |
| `other` | distro package, source build, build tree, read-only bundle | release page |

`in_app_install_supported()` and `is_download_only()` name the two special cases, so
the GUI decides a button label once and the helper is only ever started for a flavour
that can use it. An executable inside a CMake build tree resolves to `other` on both
Windows and macOS: a development build must never replace the tree it runs from.

macOS does not go through any of the resolving below. The bundle asks Sparkle, which
reads its own feed; the channel only decides which feed it reads.

## The flows

Every check resolves the same way. When something newer exists, the prefetch helper
downloads it, verifies it, records a verified marker beside the artifact and exits. The
application keeps running and shows a notification:

```
check → resolve_update → prefetch (download, verify, mark) → notification
                                                              ↓
                                                     user opens the dialog
                                                              ↓
                                    install helper (lock, verify, uninstall, extract, record, relaunch)
```

Nothing installs without that click. There is no install at quit: quitting in any state
leaves the verified artifact in the cache, and the next start notifies again.

`update_action()` owns the choice between doing nothing, prefetching and notifying, and
takes readiness as an input on top of the skip and manual-check rules. It is pure, so the
policy is tested rather than observed. Readiness is a filesystem fact:
`download_is_verified()` requires the artifact at its expected size *and* a marker naming
the candidate's digest, because the helper renames the file before verifying it.

The notification carries one action, which opens the same dialog as Help → Check for
Updates: release notes, channel, "Install and restart", "Skip this Version", "Cancel". A
manual check opens that dialog for any offer, verified or not: "Install and restart" starts
the helper, which downloads what the cache does not hold yet. A manual check that finds
nothing answers "This is the newest version." The automatic check never opens it. A reply
that is not a release list at all is a failed check: the release on offer stays, and a
manual check says it could not check rather than claiming the build is newest. An empty
reply is the exception: the service answers it when nothing is newer, so it counts as up
to date, as 2.5.x read it.

Neither the notification nor the candidate is persisted. The next check recomputes both
from the release list and the cache, which is why an artifact that finished while the
application was closed still produces a notification at the next start.

`Skip this Version` stops offering that build and deletes the cached artifact. The deletion
takes the install lock and a per-download lock, because a prefetch helper started before a
restart may still be writing the `.part`, or an install may be using it; when either lock
is held, the deletion is deferred to the next skipped check.

In stealth mode the startup check does not run, because it starts a background download;
the re-check after a channel change and Help → Check for Updates still run, and both answer
with the dialog.

A failed download leaves a message in `update_failed-<install>.txt`. The running
application reads it on its poll, offers the release through the notification and removes
it; a note left by a run whose application did not get that far is shown as a notification
at the next start. The detailed trail is in `updater.log`. A failed install is visible in
the helper window instead, because every install is started by the user.

The helper's window is the startup splash, in an ordinary frame so that the user can reach
it from the taskbar. It draws in the theme the handoff names, because the application's own
window is the one the user was using a moment before, and falls back to the system theme.
Its Cancel button is shown while the download runs and while the helper waits for the
application to close; an install already in flight cannot be undone.

## What the two processes exchange

Everything travels through the OS cache directory, never the data directory: it holds
a download the user can lose, and the data directory is small and synced. The
application resolves the cache and puts its path in the handoff, because the helper's
environment may resolve a different one. This is the Windows path; macOS hands the same
three questions to Sparkle and keeps no state of its own.

Downloads are kept per install, under `downloads/<install identity>/`, keyed by the tree
the application runs from, which is the tree the update installs into. The extracted
helper and the handoff that names the job are keyed the same way. Two installs share one
cache, and each one downloads the artifact for its own platform and channel: a single
directory would let one install consume a file the other had verified, run a helper the
other extracted, or overwrite the job the other had handed to its helper. The pending
record and the installed record are keyed the same way, so one install cannot settle,
overwrite or delete the record of another.

| File | Written by | Read by | Purpose |
|---|---|---|---|
| `handoff-<install>-<job>.json` | app | helper, once | the job: asset, digest, size, install root, parent pid, lock path, theme. A prefetch and an install each get their own, so neither consumes the other's |
| `installed-<install>.json` | helper | app, next start | what was installed, and the tree it belongs to |
| `pending-<install>.json` | helper, before the install | app, next start | the install in flight; a leftover is dropped on the next start, since the lock proves no helper is still running |
| `install.lock` | app, then helper | both | an OS file lock held for the life of the holder |
| `download.lock` | the helper that downloads | app, skip path | held while a download writes; a skip or an install defers while it is held |
| `<artifact>.verified` | prefetch helper, after verification | app | the digest the artifact verified for |
| `update_failed-<install>.txt` | helper | app, next start | why a background download failed |
| `downloads/<install>/`, `helper/<install>/`, `updater.log` | both | both | artifact, extracted helper, log |

The digest of the build a `.part` belongs to is recorded beside it, so a resumed
download can never be appended to a file for a different build. A `.part` that is
already the size of the release is verified instead of fetched again, and a verified
artifact is kept until it is installed rather than downloaded once per start. The
artifact is reported ready only when a `.verified` marker beside it names the candidate's
digest: the helper renames the file before verifying it, so the name and its size are not
identity.

A download whose size or digest does not match the listing is dropped with its digest
marker, so the next check fetches it again rather than trusting its size. A file that
cannot be read is set aside instead: a read error says nothing about the bytes, so the
check is repeated on the next start rather than the file being thrown away.

The lock is an OS-level lock on an open handle, not a pid file: the OS releases it
when the holder dies, and a held lock cannot be read through another handle, so it
carries no state. The file stays behind, empty, and the next holder locks it again:
deleting it would let a waiter lock the unlinked handle while another process locks a
new file under the same name. It prevents two installs, and the cleanup respects it. A
second lock in the download directory is held by whichever helper downloads, so a skip's
cleanup and an install that follows a click both wait or refuse rather than race it. The
helper releases it once the new build is in place and recorded, before it starts it: the
new build's own startup settles those records, and must not find the lock held.

## Installing

**Windows.** The installer is `packaging/windows/orca-slicer.nsi`, built by `makensis`
over a tree staged with `cmake --install`; it is not a CPack generator, because CPack's
template forces administrator rights and Program Files.

A fresh install is per-user: `%LOCALAPPDATA%\Programs\OrcaSlicer`, an entry in the
user's own hive, and shortcuts in the user's own profile. Writing those needs no
token, so the install asks for none, and an in-app update of it is promptless. This
is the default because it is the only scope where nothing privileged ever reads from
a folder the user can write.

An install can also be made for all users: the user types a folder outside their
profile on the directory page. That folder is the only place the scope is chosen; it
decides the hive, the shortcut context and whether the run elevates. Before a shared
tree is chosen, the installer says what that means and asks once more. A silent
caller uses `/AllUsers`, which starts it on the usual all-users tree, or
`/CurrentUser` for the per-user one, because that is how a package manager manifest
asks. The folder page is shown on every interactive run: it starts on the tree the
record names, or on the per-user default, and the user can change it. `/D=` names a
tree for a caller, and a silent run has no page.

An all-users tree is one outside this user's profile: `%PROGRAMFILES64%\OrcaSlicer`,
which every install the CPack installer made sits in, or any other shared folder a
`/D=` names. An installer run replaces such a tree in place, with one administrator
prompt, as the 2.5.x installer had. An in-app update does the same: it installs into the
tree it runs from, so the copy stays where it is. No write access to the tree is granted
to the installing user, and an elevation does read files from that tree, such as the
payload list and the uninstaller. The tree must therefore be one only administrators can
write: one any standard user can write lets them change what an elevated update or
uninstall reads and runs.

The all-users entry is in HKLM's 32-bit view, which is where every installer so far
has written it, and it stays there because the key is the product, not the tree: an
upgrade from any earlier installer rewrites the same key instead of adding a second
OrcaSlicer to the installed-apps list, and Windows reads both views alike. Before
writing it, the installer deletes the entry wherever an earlier install left one:
both views of HKLM, and the user's own hive. It deletes such a key only when it names
the tree being installed, or when the tree it names no longer holds the executable. A
key naming another live tree stays, because that install still runs and its entry is
true.

A record resolves two things. On an interactive run without `/D=`, it is the folder
the page starts on, so a double-click over an earlier install offers that tree rather
than adding a second copy beside it: this user's own record first, then the machine's,
and only when the tree it names still holds the executable. It also names the copy
this run removes first, even when the user or the caller chooses another folder. The
user's own record is followed only when its tree is inside this user's profile, because
the record is user-writable: a tree outside the profile would turn the run into an
all-users one, and the installer would then elevate and write there with the
administrator token. A `/D=` tree whose path contains `..` is refused outright,
because the scope test compares path prefixes and `..` in the middle would make it
decide about a different path. A tree the caller marks with `--tree-named` — the
marker the helper's install job passes — is used as given. The marker exists because
NSIS strips `/D=` from its own command line, so a tree named as the default and a
double-click are indistinguishable once the parameters are parsed, and a copy that
named its own tree must not be taken for one that named nothing.

The installer is the only one that resolves the record; the helper decides
elevation from writability alone and reads no record: a per-user tree in the profile is
writable, and a tree under Program Files never is. The installer takes the 64-bit view
first, then WOW6432Node, which is where the 32-bit installers write and where this one
writes its own, and within a view `InstallLocation`, else the CPack-era
`Software\SoftFever\OrcaSlicer` default value, else `UninstallString`. It expands a
`REG_EXPAND_SZ` value and drops trailing separators before comparing, so one tree never
reads as two strings.

The in-app updater has no folder page. It removes the copy in the tree the application
runs from, then installs the new one into that same tree. A per-user install updates
without a prompt; an all-users one prompts once per update, because writing it needs the
token.

Which scope a run is in follows from the folder alone: a tree inside this user's
profile, or inside `%LOCALAPPDATA%` — which a redirect can put elsewhere — is a per-user
install, and every other tree is an all-users one. The answer does not depend on the
token, so a run and the elevated copy it starts agree, and an
administrator who installs into Program Files writes the machine hive instead of a
per-user entry for a shared folder. The scope fixes the hive, the shortcut context and
whether the run elevates; a per-user tree this user cannot write is elevated for too,
and stays per-user. The directory page decides it again when it is left, and a folder
typed there that needs the token this run did not take hands over to an elevated copy
of the installer instead of failing in the install or ending the wizard. Both the rule
and that hand-off use `$PROFILE`, so an installer started with another account's
credentials decides for *that* account; see Limits.

The helper decides the token from the target alone, because that is all it can see, and
the installer asks for one from inside `.onInit` whenever the run needs it. The update
installs into the tree it removes, so a per-user target is writable and the helper starts
the installer unelevated. A target under Program Files is not writable, so the helper
takes the token and asks once. A shared target this user can write is the other way
round: the helper takes no token and the installer still does. The result is the same
install with one prompt.

Every install and update removes a previous copy only when a record names it: the
target's own tree when a record names it, and the tree a record names that this run
replaces when the user or the caller chooses another folder. A tree no record names is
never removed; its files are overwritten in place. The helper's `--uninstall` names the
tree it replaces, so the installer never falls back to a second, live install. Each tree
that is removed is checked with an append-open probe, because Windows refuses to open a
running image for writing: a copy running from one stops the run with 2 before anything
is written. An interactive run offers Retry so the user can close OrcaSlicer and try
again, and Cancel stops it with 2; a silent run aborts with 2 and shows nothing. The uninstaller
removes exactly its payload, the shortcuts and the entry, and
keeps `data_dir`, which is not in its list. A copy without an uninstaller is not removed
this way. An uninstaller that cannot be started stops the run before anything is
written, unless an earlier tree was already removed; one that starts and cannot remove
everything leaves that copy partly gone, and the run reports the tree as changed.

The uninstaller runs with NSIS's `_?=` option. Without it an NSIS uninstaller
copies itself to `$TEMP` and the original process returns at once, so the install
would go on while the old files were still being removed. With `_?=` it runs in
place and the wait is for the removal itself. It then cannot delete its own
executable, which the installer deletes once it returns.

The payload is then written straight into the tree. A sibling `<tree>.new` would need
create and delete rights on the tree's parent, which an unprivileged run on a shared
tree does not have, so everything happens inside the tree. The executable is extracted
last, so the tree never becomes runnable half-written and a failed extraction leaves no
executable. A `data_dir` folder (the portable data directory, presets and
configuration) and a file the user keeps beside the application are not in the payload
and stay where they are. On a move, the old tree's `data_dir` is renamed into the new
tree, or copied across drives; a carry that fails leaves it in the old folder. Because
the tree directory itself is never deleted, the permissions it already has survive
every update.

An extraction that fails partway leaves part of the payload and no executable. The run
reports 3, "the tree changed and the new version is not in place". Extraction uses
`SetOverwrite try`, so a write that cannot overwrite reports 3 instead of stopping at a
dialog. Exit 3 never starts what is left, even when an executable survived: the tree is
changed, and the next run overwrites what the failed one left.

The payload's top-level names are written into the tree as `.payload`. The list is made
when the installer is built, from the staged tree, plus the uninstaller, so it names
exactly what the installer writes and nothing that was already in the folder. That
matters for a folder the user typed: an install into a shared folder that holds other
programs lists none of them, so the uninstaller leaves them alone, and a `data_dir`
folder is not in the list either. A file or folder that already has the name of a
payload entry is replaced, and is removed with it; the directory page's warning says so. A line that is not a plain top-level name is ignored
when the uninstaller reads the list back. The list is extracted before the payload, so
a run that stops partway is already described. The uninstaller keeps `.payload` when a
listed name could not be removed, so a rerun removes only what is left. A tree with no
list, such as one copied without it, falls back to everything but `data_dir`.

The installer reports 0 for a finished install and three failure codes of its own; 1
and 5 are unused. 2 means nothing was changed: the executable in a tree the run removes
could not be opened for writing (running, or held by another program), the administrator
prompt was declined, a recorded copy could not be started to be removed, a leftover
`.stage` or `.old` of an older build could not be cleared, a tree with `..` in its path was
refused (`/D=`, typed on the directory page, read from a record, or named by `--uninstall`),
or the wizard was closed before anything was removed. 3 means the tree changed
and the new version is not in place: the recorded copy was removed, an uninstaller that
started could not remove everything, a target uninstall was blocked after the old tree
went, the extraction failed, or the wizard was closed after the removal. 4 means a
re-launched elevated copy could not be followed: the copy that started it waits on the
elevated copy's process handle and exits with the code it exits with, and 4 is what it
says when that wait fails.

**Authorization.** The installer never asks for a token it was not started with.
`.onInit` re-launches itself through `runas`, forwarding the parameters it was given
plus `/D=` with the tree it settled on, for an all-users tree, a tree this user
cannot write, or a recorded copy outside the profile that it removes, and does not
write the machine hive any other way. A per-user install needs no token at all only
when it removes no machine-wide copy; one that removes a Program Files copy takes the
token for that copy. It writes the tree, one key in the user's own hive, and the
shortcuts in the user's own profile.
Nothing is granted to anyone, so there is no user-writable tree under Program Files for
a later elevation to read from.

The re-launched copy is started with `ShellExecuteEx` and the `runas` verb, and the copy
that started it waits on that process's handle and exits with its exit code, so a caller
gets the result of the install and not "handed off". Nothing is written to a folder
both copies share, so a prompt that takes another account's credentials, whose `$TEMP`
is not this account's, reports the real result. A prompt that is declined is 2.

A copy the directory page re-launches also gets `--skip-intro`, which skips the Welcome
and License pages the user already answered, so it starts on the directory page. A
copy started from `.onInit` shows every page. The directory page of a copy that skipped
them has its Back button disabled: Back would skip both pages again and close the wizard
with exit code 0, which the waiting copy would relay as a finished install.

A per-user install started with "Run as administrator" and another account's
credentials installs into *that* account's profile, entry and shortcuts, and a `/D=`
tree outside that profile is an all-users install to it. It is what the installer was
told to be by the account that consented; see Limits.

The helper decides nothing but writability: it starts the installer unelevated when the
tree is writable and through `runas` otherwise. It verifies the downloaded artifact and
holds it open through the install, and refuses while another process runs an image from
the tree it installs into, for up to 30 seconds.

The helper reports a failure in its window, and records it for the next start only when it
has no window. It starts `exe_path`, the copy the application runs from, again when the
install fails before the previous copy was removed, and the new build only after a
successful install. A failure after the previous copy was removed leaves no application
to start and is reported as such. The pending record, the failure note and the download
directory are keyed by the tree the update installs into, which is the tree the next start
runs from.

The Apps & features entry follows the scope: a per-user install writes it in the
user's own hive, an all-users install in HKLM, where only an elevated run can write it.
`DisplayIcon`, `InstallLocation` and `UninstallString` do not change between releases,
so the only thing that can lag is `DisplayVersion` of an all-users install.

**Uninstalling.** The uninstaller removes the entry when it names the tree it sits in,
and nothing when the tree is not recorded: a copied tree has no entry to remove. The
Start-menu folder and the desktop shortcut are deleted from the profile the scope uses
— the user's own for a per-user install, the all-users one otherwise. The CPack-era
value in `Software\SoftFever\OrcaSlicer` that names the tree is removed with it, in both
registry views, and an install that replaces a tree removes the value naming that tree
too. A leftover would let the next uninstall or the next double-click read a folder
that no longer exists as a machine-wide record, and retarget to it. It removes a
`.stage` and an `.old` left by an older build's swap as well, since those are this
install's payload.

Only an all-users tree, which a machine record names, needs a token to uninstall, and
`un.onInit` re-launches the uninstaller through `runas` for one, because removing the
HKLM entry needs it; a silent run waits on that copy and relays its exit code. It
starts the elevated copy from `$EXEPATH`: a caller that runs the uninstaller without
`_?=`, as winget does, is already NSIS's copy in `$TEMP`, so with `_?=` naming the tree
the elevated run sits outside the tree and removes the uninstaller with the rest of the
payload. A per-user uninstall never elevates, so nothing here reads a file from a folder
the user can write.

**macOS.** Sparkle owns the update. `MacUpdater.mm` holds one
`SPUStandardUpdaterController`, and the only thing OrcaSlicer decides is which channel it
reads: one appcast for Stable and Pre-Release, where pre-release entries are tagged as a
Sparkle channel. Sparkle reads the feed, verifies the archive's EdDSA signature and the new
bundle's designated requirement against the one that is running, mounts the DMG, swaps
the bundle, keeps its own rollback, and asks for an administrator's authorization only
when the bundle or its parent is not writable — one prompt, never a permanent helper.
It also draws the update window, keeps Skip, and schedules its own checks.

Nothing on macOS goes through the handoff, the cache, the locks, the records or the
helper.

What OrcaSlicer still owes Sparkle is the DMG's signature in the release metadata.
When a release is published, a macOS job checks that the DMG on the release matches a
successful `Build all` run of the tag's commit, mounts it, reads its `CFBundleVersion`,
signs the DMG's bytes with the EdDSA key, and uploads `release-metadata.json` to the
release. The updater worker (`orcaslicer_updater`) reads that file and builds
`appcast.xml` in its Cloudflare KV store (`APPCAST_KV`), served at
`https://check-version.orcaslicer.com/appcast.xml`. The worker takes the download
URL, the short version and the prerelease channel from the release itself, and
links the release page as the item's notes. A release that
skipped that step ships a build that never sees an update, and the worker's hourly
rebuild means the feed is up to an hour behind a release. Those are the failure modes
this design adds, and the publish workflow must not miss the metadata upload.

## Trust

Four checks stand between a downloaded file and the install on Windows, and none of them
depends on the user reading a dialog:

1. **Origin.** Only `https://github.com/OrcaSlicer/OrcaSlicer/releases/download/`
   URLs are fetched, and only in the exact form `<tag>/<asset name>` — no `..`, no
   query, no other segment. The downloader keeps curl from normalising the path and
   accepts redirects only to https.
2. **Digest.** The artifact's `sha256` from the release listing is checked against the
   downloaded bytes. This proves the transfer, not the listing. A body larger than the
   size the listing announces is dropped as it arrives, so it cannot fill the disk before
   that check runs.
3. **Signature.** The installer must verify with Authenticode.
4. **Publisher.** The signer must be *ours*: the Authenticode signer's display name.
   The value is compiled in from the CI signing material, so the check names the
   certificate that actually signs the release. An empty value disables it with a
   warning, which is what a local or unsigned PR build wants and what a release build
   must not have.

Checks 3 and 4 together are what let a single click install the file without the user
judging what it is.

macOS gets the archive-integrity checks from Sparkle, by a different mechanism: the
downloaded archive's EdDSA signature is checked against the key compiled into the
bundle, and the downloaded bundle must satisfy the running bundle's designated
requirement, which names the same Team ID. The archive is not hashed again; the
signature covers it. The feed that names the archive is not signed, so the checks do
not authenticate which releases are offered or what their notes say; see Limits.

A release build carries the pins it needs and cannot be configured without them:
`ORCA_RELEASE_BUILD=ON` makes the configure fail when any platform has no updater
signature key — without it the app cannot sign update-check requests — when Windows
has no publisher, or macOS has no Sparkle public key or build timestamp (the timestamp
is a macOS-only pin, because only the macOS bundle-version math reads it), or the
Sparkle framework is not found, and every release build sets it.
Each pin is read from the environment, which overrides the cached value whenever it is
set — including set empty, which clears it — so a tree reconfigured after a publisher,
signature key or timestamp was rotated or cleared cannot keep the old one. A developer
tree that sets none of them keeps whatever its cache holds, which is what makes a local
rebuild cheap.

## Limits

- Windows portable and AppImage builds download through the browser, so the digest is
  not checked for them; they also cannot replace themselves.
- Every Windows account has its own copy of a per-user install, and its own update of
  it. Two accounts on one machine therefore run two builds, and neither sees the other's
  version. An all-users install is what a lab or an IT deployment wants; an installer run
  or an in-app update over it prompts once per update, and one copy is shared by every
  account.
- An in-app update never changes the install folder. To move a copy, run the installer
  and pick another folder on the directory page; that run removes the old tree when a
  record names it.
- A per-user install started with "Run as administrator" and another account's
  credentials installs into that account's profile: its tree, its entry, its shortcuts.
  The installer cannot tell that apart from an administrator installing for themselves.
- Typing a folder outside the profile in an interactive install asks for the token
  after the directory page and starts an elevated copy of the installer. That copy
  gets `--skip-intro`: it skips the Welcome and License pages the user already
  answered and opens on the directory page, with Back disabled because Back would
  skip the pages again and close as a finished install. The directory page is
  therefore answered twice, the second time already on the typed tree. A move away
  from a machine-wide copy elevates the same way. Declining the prompt changes
  nothing and leaves the wizard on the directory page; a wizard closed before the
  previous copy is removed reports 2.
- An install that fails after the previous copy is removed leaves no application. The
  helper does not start one, and the next run writes the tree again.
- An install that fails partway in a tree that still holds its old executable can leave
  old and new files side by side. The run reports 3, the helper does not start that copy,
  and the next run replaces the tree again.
- A `data_dir` that cannot be carried to the new tree stays in the old folder: the
  install goes on and the presets are left behind.
- An all-users tree a second account can run is not one it can update: the update runs
  through the prompt, and an account without administrator rights cannot consent.
- On macOS the update is whatever Sparkle does; a release whose metadata was never
  uploaded is a release nobody is offered.
- The macOS appcast feed is not signed (`SURequireSignedFeed` is not set in the
  bundle plist), so the feed itself is not authenticated. Sparkle still verifies
  the archive's EdDSA signature against the key compiled into the bundle, so a
  forged archive cannot be installed from a tampered feed. Whoever controls the
  feed can still withhold an update, or mislead about its availability or release
  notes. It can also re-offer any past validly signed DMG that still sorts newer
  than the installed build — for example a vulnerable older release — and Sparkle
  accepts it because the archive signature is genuine. The external updater
  worker (`orcaslicer_updater`) that builds the feed is therefore a trust root,
  and its code is not in this repository.
- The EdDSA key that signs a release's DMG is a repository secret, so any workflow in
  this repository can use it. The job that signs a release is gated only by the
  publisher allowlist and by a successful `Build all` run for the tag. Gating the key
  itself needs a `release-signing` environment with required reviewers, and the key
  stored there instead.
- The macOS floor is the deployment target the build was configured with, not a number in
  this file: the bundle's `LSMinimumSystemVersion` follows `CMAKE_OSX_DEPLOYMENT_TARGET`,
  and CI builds with 10.15. Sparkle is pinned to 2.9.6 for that reason alone — 2.10 raised
  the framework's own floor to macOS 12.0, and a framework dyld refuses to load raises the
  application's floor with it. Configure reads the framework's floor and fails when the
  deployment target is below it, so a Sparkle bump cannot silently drop macOS versions.
- Sparkle cannot downgrade, so a Pre-Release user who switches to Stable stays on the
  pre-release until a newer stable ships.
- A build that starts and then crashes is not rolled back on Windows: the previous
  copy was removed before the new one was written. Sparkle keeps its own rollback on
  macOS.
- The Windows check for another running instance cannot see processes it has no
  permission to open.
- Nothing installs while the application closes on Windows. Every update ends in a restart
  the user started. On macOS Sparkle schedules its own checks and installs in its own window.
- A launch without a network cannot install a cached artifact: the asset URL and digest
  arrive with the check.
- Skip deletes the cached artifact only when no helper holds the install or download lock,
  so a skipped build's file can survive one more check.

## Where the code lives

| Concern | Files |
|---|---|
| channel, candidate, policy | `src/libslic3r/UpdateChannel.{hpp,cpp}` |
| cache, records, lock, download preparation, URL allowlist | `src/libslic3r/UpdateHandoff.{hpp,cpp}` |
| flavour detection, handoff, launching the helper | `src/slic3r/GUI/GUI_Utils.cpp`, `GUI_App.cpp` |
| helper window, modes, verification | `src/slic3r/UpdateHelper/` |
| the Windows elevation decision | `src/slic3r/UpdateHelper/InstallDecision.hpp` |
| macOS updater | `src/slic3r/GUI/MacUpdater.{hpp,mm}` |
| Windows installer | `packaging/windows/orca-slicer.nsi` |
| macOS update metadata | `scripts/release_metadata.sh`, `.github/workflows/publish_release.yml` |

## What CI checks

Two checks run on the artifacts themselves, because the parts that install cannot be
unit-tested without the release credentials:

- `scripts/check_macos_bundle.sh` reads the built bundle's plist in the macOS build job:
  `CFBundleVersion` is the packed version and build timestamp, `SUFeedURL` is the one `version.inc`
  names, the schedule keys are the ones the design sets, `LSMinimumSystemVersion` is the
  deployment target the build was configured with, and a release build carries
  `SUPublicEDKey`. A wrong value there is an update path nobody notices until a user does.
- `scripts/smoke_windows_installer.ps1` installs the built installer silently on the
  Windows job. That job runs only for a non-arm64 clang build, so the arm64 installer
  is built and, on a signing job, signed, but is never put through this smoke test.
  The script first installs the 2.5.3 release for all users, which the elevated
  runner can do, upgrades over it with no switch, and asserts one Apps & features entry,
  one Start menu shortcut, no per-user copy and no 2.5.x uninstall shortcut; the 2.5.3
  installer is downloaded and checked against its pinned SHA-256. It then asserts one
  Apps & features entry in the user's own hive with the right `InstallLocation` and no
  machine entry at all, then upgrades over the same tree three times:
  once with `uninstall.exe` held open, which must make the old copy impossible to remove
  and leave the tree intact with exit 2; once with the executable held open the way a
  running copy holds it, which must fail the append-open probe and leave the tree intact
  with exit 2; and once normally, which must replace the payload and keep `data_dir`. It
  then uninstalls and asserts the payload and the entry are gone while `data_dir` is
  kept. A machine entry written by a per-user install would be a second OrcaSlicer in
  the installed-apps list, and nothing else on that machine would say so.

What none of them covers is the install itself: Sparkle's verification and bundle swap,
and Authenticode on Windows, need the release certificate and the DMG signing key on a
job that a pull request can change. The interactive path has no check either: the
directory page, its all-users confirmation and the UAC prompt need a desktop session,
and the all-users tree needs an administrator's consent. `scripts/release_metadata.sh`
is in the same position: it mounts a real DMG and signs with the real key, so it runs
only on a published release, and a bad run is visible as a missing
`release-metadata.json` asset on the release.
