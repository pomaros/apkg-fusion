<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 John Knipper -->

# Staging a signed system update

Use this handoff to update one signed system package on an **already managed**
installation. Fusion prepares the files, records the request, checks the root
journal and applies the update. The distribution boots an independent ISO or
RAM environment, mounts the right volumes, decides when to restart and
provides rescue. A fresh install still uses the
[installation path](system-packages.md#fetch-then-apply).

## Run the host test

Run this from the repository root on Linux or macOS with a C compiler,
Make, Python 3.11 or later and curl.

```sh
make test-system-staging
```

The [nine tests](../../tests/apkg/test_system_staging.py) create temporary
roots and sign a small synthetic `aros-base` for `x86_64-aros-v1-native`
with test keys. They install 1.0, edit a setting, add a user file and publish
2.0. The HTTP test stops the local server after staging. Other cases terminate
a separate process during placement and recovery. The second run exercises
the fallback for handlers without `ReplaceObject`. Expect `OK` twice.
Run `make test-fusion` for the integration suite.

## Try it with a boot ISO

Use a disposable VM and take a snapshot before starting. Build the client
from the same revision for the installed system and the ISO. Include
`src/apkg/staging.c` if you maintain your own source list. The repository's
`make -s print-apkg-sources` includes it. Use the supported ABI and CPU of
your image. The fixture above contains sample data and cannot boot a machine.

1. Install an older managed system with your installer. Check that the root
   policy trusts the channel and grants the signing authority system package
   permission. Put an exact copy of the canonical policy on the trusted boot
   image as `S:SystemPolicy`. Keep your channel ID and package name there too.
2. Use a persistent, private work drawer outside the target root. Create it
   once on a separate writable volume. Check volume identities on both boots.
   This example uses `DH0:` for the installed system and `DATA:Update` for
   work. Replace the sample channel ID and URL with yours. Save a user file
   and edit a configuration file declared by the package.
3. On the installed system, check the root first. If `list` fails, resolve
   that before staging. Publish a newer signed build and run the following
   commands in an AROS Shell.

```text
C:apkg list DH0:
C:MakeDir DATA:Update
Set channel cdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcd
Set endpoint https://updates.example.org/v1
C:apkg system-stage DH0: DATA:Update $channel aros-base $endpoint
```

Expect exit code zero and `system=staged`. The installed files and generation
should still be unchanged. `system=current` means there is no request to
boot. A failed stage must never trigger an automatic restart.

4. Disconnect the VM's network. Boot the independent ISO with its own
   `SYS:`, libraries, policy and client. Set the same channel ID again.
   Run the boot command even when `DATA:Update/Pending` is missing.

```text
Set channel cdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcd
C:apkg system-boot DH0: DATA:Update $channel aros-base --policy SYS:S/SystemPolicy --yes
```

**Check the return code immediately.** Only zero permits normal startup.
In a Shell script use `FailAt 1` to stop on any nonzero code and arrange for
the caller to stay in rescue. Some refusals are below the usual Shell
failure threshold. Do not retry in an unattended loop.

5. Expect `system=applied`. Verify the installed files, the edited setting
   and the user file. Repeat the boot command. Expect `system=idle`, with no
   further change to the installed generation. Then boot the installed system.

```text
C:apkg verify DH0: aros-base --store DATA:Update/Store
C:apkg system-boot DH0: DATA:Update $channel aros-base --policy SYS:S/SystemPolicy --yes
```

## Interrupt and recover

Restore the VM snapshot and stage again. Keep the network disconnected and
the ISO first in the boot order. Reset during file placement, after the first
changed system file is visible. Boot the ISO again and repeat the same
`system-boot` command. Try a second reset during recovery. Check verification,
settings and the user file again. Record the commit, target, handler, return
code and `system=` line for each run.

| Observation | Expected behavior |
|---|---|
| Reset before the commit decision | The engine restores the old state. A matching request can then apply. |
| Reset during placement | The journal rolls forward. A completed recovery with no further installation reports `recovered`. |
| Reset after commit before acknowledgement | The matching build reports `current` and clears the request without reinstalling. |
| Missing request | A pending journal still requires recovery. A ready root with no request reports `idle`. |
| Missing work volume, wrong policy, damaged required archive or changed request | Stop in rescue on any nonzero result. Preserve the journal and work drawer for diagnosis. |
| Target resolves to the running AROS `SYS:` | Boot refuses before recovery or installation, with or without `ReplaceObject`. The engine refuses the same placement and its recovery outside the boot command too. Staging is allowed on the running system. |

For a negative test, damage a copy of the mirrored archive **before the first
apply** in a disposable VM. Expect a refusal, unchanged installed files and
a retained request. Restore the exact archive from the VM snapshot and retry.
Never clear a journal to force the machine to boot.

## Integration details

The [client API](../../include/apkg_client.h) exposes
`apkg_client_system_stage` and `apkg_client_system_boot`. Both calls take
the root, work drawer, 32-hex-digit channel ID and package name. Stage takes
the endpoint. Boot takes trusted policy bytes and authorizes unattended
execution. The CLI requires `--yes` for boot. Neither call reboots the system.

- Keep `WORK` exclusive to this root and these calls. The client binds it to
  the root ID, keeps a signed file channel in `Mirror` and retained content
  in `Store`. A root that receives a new identity
  ([renewal](operations.md#root-identity-renewal)) takes its drawer along
  with `--stage-work WORK` at the same root path. For a fresh installation,
  exclude populated work drawers from the distribution image and create a
  private empty drawer on the target. Preserve live recovery data.
  Allow room for the archive, imported objects and temporary
  copies. Preserve both directories until the transaction is complete.
- Stage flushes the mirror, publishes `Pending` and flushes the work directory
  before reporting success. On AROS the handler must support `ACTION_FLUSH`.
  A failed flush can leave a visible request. Inspect it from rescue.
- `Pending` records the root, channel, snapshot, package, version, revision
  and descriptor digest. It contains no endpoint or policy. It is an
  unsigned request on trusted local storage. Boot checks the signed local
  selection and compares the entire record before starting a new plan.
  Never refresh `Mirror` independently while a request is outstanding.
- The [root journal](journal.md) governs an interrupted operation. Recovery
  runs first and can restore missing objects from the local archive. If the
  root state is temporarily aside, policy and identity are checked again
  after recovery. Acknowledgement follows success. An acknowledgement error
  can occur after commit, so inspect the root before retrying.
- A nonzero result with `system=pending` indicates unfinished recovery.
  `refused` and `unavailable` also require a rescue decision. Treat the
  return code as authoritative.
- The mirror carries one archive. Use a self-contained package or already
  satisfied dependencies. There is no automatic takeover, migration,
  rollback, boot image compatibility check or bootloader change.

See [test evidence and remaining target work](status.md#system-staging).
