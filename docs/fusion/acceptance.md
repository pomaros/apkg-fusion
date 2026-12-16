<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 John Knipper -->

# Acceptance matrix

These rows define preserved capabilities and evidence needed to accept them.
They are obligations, not passes. [Implementation status](status.md) records
completed and outstanding work against the [architecture](architecture.md).

For this candidate, the operator has deferred completion of historical command
compatibility, installation conversion and prior-version import.
[Legacy support choices](legacy-support.md) define the work before those claims;
the corresponding rows below remain future support obligations, not current
candidate blockers. Existing common recovery, rollback and new-installation
tests remain active.

| Capability | Common behavior | Acceptance evidence |
|---|---|---|
| One library | Clients share contexts, resolution, ownership and transactions. | Link and integration checks exclude a second mutation engine; CLI and GUI produce equivalent state. |
| Root and snapshot identity | Bind root id, physical root, committed generation/snapshot and live preconditions. | Aliases, cloned/restored roots, stale plans and independent user edits cannot silently redirect or authorize writes. |
| Publishing identity | Keep authority/name, signing keys, channel and exact build identity distinct. | Same-name authors, mirrors, key rotation, conflicting same-version content and explicit legacy adoption follow the [data model](data-model.md). |
| Legacy uncertainty | Preserve unknown/invalid facts and evidence separately from effective compatibility defaults. | Missing ABI/reason/relations, wrong-version catalogue fallback and unavailable rollback bytes never become fabricated verified facts. |
| Unsigned migrated entries | A package of a classic installation is registered with a null signature, the reserved all-zero authority and arospkg-v1 evidence, and is recognised by that form alone. | Queries say `none`, never `verified`; a policy granting the reserved authority, a signed descriptor naming it and state in any other null-signature form are refused; `repair` refuses; a signed package of the same name does not replace it through upgrade, install or resolution; removal keeps changed and unlisted files; preview changes nothing. |
| Read-only access | Browsing and diagnostics create no root state. | Filesystem comparisons around reads of existing, absent and interrupted roots. |
| Installed inspection | Independent captured-snapshot facts distinguish descriptor signature, current captured author grants, root-target agreement, declared payload and unperformed runtime/live-file checks. | Owned lifetime, policy withdrawal, invalid signature, edits, pending roots, complete 64-bit values/relations, allocation failure and CLI/PkgManager answer equivalence; no truncation at the ARexx boundary. |
| PkgManager browsing | Preserve search, filtering, details, recent additions, updates and settings. | Native UI/ARexx scenarios on supported distributions. |
| PkgManager operations | Preserve plans, cancellation, Run and folder opening; expose repair, system writes and signer facts. | Native scenarios inspect resulting state, close-during-work and allocation-failure outcomes. |
| Exact plans | Execute approved digests, providers, destinations and trust changes. | Change channel, root, content, signer or selected provider after preview; refuse before mutation. For batch updates, change source at equal version after preview and check the second item after the first commit. Changes during staging/apply restore local state; decided recovery, retained rollback and repair remain offline. |
| CLI workflows | Preserve installation, diagnostics, environments, authoring, signing, publishing and automation. | Default/installed common product commands cover authoring, success/refusals, exact confirmation, arguments/exit codes and SDK linkage; provisional CLI/publishing remain explicit regression targets. |
| Existing APKG scripts | Provide a working command and behavior upgrade path. | Representative scripts and output/exit-code contracts for each distribution claimed. AROS One 1.3 is named upstream; other deployments remain unidentified. |
| Authoring | One TOML description drives validation, bundles and signed publication. | End-to-end round trip preserves metadata, files, attributes and launch description with untouched inputs. |
| Open publishing | Authors publish without curator approval or a central account. | Signed directory/share/web channels consumed directly; portal publication succeeds without review. |
| Selected transfer | Context-owned bounded and cancellable file/web preparation binds the received archive to the selected descriptor/signature. | Read-only discovery, corruption/truncation, wrong valid archive, cache rehash, cancellation, flush failure and retry; no installed-state commit. |
| Shared channel clients | Discovery identifies exact channel snapshot/package; one approved common plan installs selected dependencies and records the replay floor. | CLI/actual worker equivalence; installed-provider reuse, version conflicts, no unselected downloads, changed discovery/approval, decline/cancellation/allocation failure, configuration-preserving update and offline rollback. |
| Channel replay | Approved acceptance persists identity/sequence/digest through the common journal; reads never advance it. | Old valid heads and same-sequence forks refuse across mirrors/restarts; concurrent plans, process death, recovery and package rollback retain the highest accepted floor. |
| Curated catalogue | Review is independent of publication and tied to exact content. | Authors cannot grant reviewer status; changed content/target cannot inherit a qualification. |
| Runtime qualifications | Results identify content, target and environment. | Record validation and UI display; rejection of misleading or stale claims. |
| Trust | Separate author/channel signatures, key trust, review and testing. | Tampering, unknown key, replacement key, bootstrap and rotation; no silent trust expansion. |
| Targets | Select CPU/OS/ABI/runtime independently of publishing host. | Cross-host publication and consumption; CPU, ABI and runtime mismatches refused. |
| Versions | Preserve upstream versions, revisions and prerelease ordering. | Shared corpus from both projects, indeterminate comparisons and explicit downgrades. |
| Candidate comparison | Use common version/revision ordering, complete owner/target identity and exact content; keep readiness independent. | Opaque/current identity, spelling ties, content conflicts, full values, role/target/root/floor changes, CLI/actual worker equivalence, no unselected transfer and one-plan installation of a chosen newer candidate. |
| Relationships | Preserve depends, recommends, conflicts, replaces and installation reasons. | Both suites plus combined plans and replacement interruption cases. |
| Providers | Prefer compatible installed providers and show changes. | Multiple providers, incompatible ABIs, package/capability conflicts and actual loader resolution. |
| Bundles | Launch applications without registry membership. | Manual unpack and launch, moved bundles, managed adoption/movement and hostile paths. |
| Signed ZIP proposal | Use one standard ZIP for manual extraction, direct installation and a signed channel. | [Profile tests](signed-zip.md) compare signed records with PKG/1, reject untrusted authors and unlisted, missing or changed contents, and exercise upgrade, rollback and offline recovery with lost objects. |
| Payload fidelity | Preserve empty directories, hidden files, icons and AROS attributes. | Independent installed-tree comparison after host packaging and AROS installation. |
| Ownership/configuration | Preserve edits and unknown files; refuse unauthorized takeover. | Upgrade/remove/repair with edited, missing, foreign and shared files. |
| Repair | Restore verified content under trust and configuration policy. | Corrupt/missing files, edited configuration and withdrawn/unavailable sources. |
| Cancellation | Expose cancellable phases and accurate final outcomes. | Cancel during transfer, verification, preparation and mutation; verify restoration or explicit partial state. |
| Self-update | Use the common journal for signed client replacement and recovery; import old update records. | Concurrent updates, interrupted replacement/recovery, executable changes, rollback and legacy journal fixtures. |
| Maintainer alignment | Record feedback during development and agreement before a joint release. | Reviewed skeleton/scope handoff with actual approvals distinguished from proposals. |
| Recovery | Repeat recovery after operation or recovery interruption. | Inject failures between preparation, ready-journal publication, mutation and recording; private-prefix death/retry, foreign coordinators, replaced drafts, disk-full, termination and power-loss cases. |
| Live tree in use | A change that would rename a live package tree refuses with BUSY while a lock or an open file holds it, naming what is held; see the [journal](journal.md#a-live-tree-in-use). | Host fault points for the refusal before any write and for the one right before the rename, with restore, process death and a later participant; on each AROS system claimed: an assign, a current directory and an open file refuse upgrade and remove, and the operation succeeds once they are gone. |
| Rollback | Retained content supports declared offline recovery. | Disconnect channels, remove remote archives, withdraw versions and exercise retention policy. |
| Migration | Preserve original APKG records, roots, revisions, edits, settings, launch data and relations. | Fixtures and distribution runs cover validation failure, interruption, retry and original-install usability. |
| APKG history | Define import/preservation of old rollback history. | Migration reports retained/unavailable history; rollback matches the report. |
| Portal | Preserve discovery, package/version/dependency/file views, provenance, accounts, resumable push and administration. | API tests and rendered pages with open and reviewed publications. |
| Host workflows | Preserve macOS, Linux and Windows packaging, signing, publishing and automation. | Shared command/channel contracts executed on each host. |
| AROS targets | Cover x86_64 ABIv11, i386 ABIv0, x86_64 ABIv1, native Pi aarch64 and hosted aarch64. | Target-specific builds and runtime evidence; experimental builds state qualification. |
| Filesystems | Supported targets meet atomicity and durability requirements. | DOS/handler capability checks, failure and interruption tests. |
| System packages | Place a signed file list across the root itself, per file, with no second copy: explicit authority permission, exclusive file ownership, shared directories, three-way upgrade, explicit takeover, roll-forward recovery. | Install, identical-bytes ownership, conflict and takeover, each upgrade case, preserved configuration, untouched neighbours, refusals of removal/rollback/adoption, repair, verify, coexistence with bundles, cancellation, process death at every placement step and aside step, and a 4,000-file package; see [system packages](system-packages.md). Also a caller-chosen store pruned to the installed versions, refusals before the decision for missing objects and too little space, and a verified mirror applied with no network. A held file or directory refuses with BUSY and its path before the decision; a holder that appears later leaves a pending root that recovery finishes once the object is free; the running system is refused for placement and for its recovery, with or without one-step replacement. Target handlers and power loss need their own evidence. |
| Fresh installation | Install distribution package sets onto an explicit target volume. | Empty-volume installation, ownership verification and boot. |
| System upgrades | Preserve configuration, resident-library handling, deferred activation and boot fallback. | Interrupted updates and failed-boot recovery on representative targets. |
| Deferred system update | Stage one signed system build without changing installed files. Recover from the journal before acting on a request and apply offline from an independent boot environment. | [Staging tests and ISO procedure](system-staging.md) cover a stopped server, lost objects, interruption and repeated recovery, absent or altered requests, wrong policy or root, damaged archives, preservation of edits, running system refusal and idempotent acknowledgement. Require target reset and handler evidence separately. |
| Installer integration | Use an agreed interface with recorded effects. | File install and configuration edit, cancellation and failure using an implemented upstream interface. |
| Consumer adaptations | Existing pkg consumers adopt intentional common-model changes. | Each consumer's checks pass against the pinned common API and command build. |

The first merged release requires an explicit subset agreed by both maintainers.
Deferred system-installation and desktop work retains its obligations here.
Each experimental target identifies its exact test coverage. Both inherited
suites run alongside integration cases on final source and build identities.
