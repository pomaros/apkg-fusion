<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 John Knipper -->

# Signed channels

The common library implements authenticated discovery and role-separated policy.
The producer supports verified immutable file publication and an atomic current
reference. Context-owned host HTTP discovery, selected archive transfer,
journaled replay floors, independent observations and default-client integration
are implemented below. Online freshness and broader revocation policy remain
separate questions; host HTTP evidence does not qualify AROS network transport.

## Immutable discovery objects

A channel uses the common `apkg-json-1` envelope, type `channel`. Its body has
required `entries`, `id` and `sequence`, with optional `published_on`. The id is a persistent 128-bit lowercase
hex identity. Sequence is a positive uint64 decimal string. An empty entries
array is valid. Entries sort uniquely by exact descriptor SHA-256; this neutral
wire order is not version preference or channel priority.

Each entry requires:

- `archive`: `sha256` (64 lowercase hex characters) and `size` (uint64 decimal
  string, from 8 through 2,147,483,647 bytes).
- `descriptor`: the complete canonical signed descriptor object.
- `signature`: its complete detached descriptor-signature envelope.

The optional `publication` object carries publisher-reported application/build
first days. The [publication news contract](publication-news.md) specifies its
validation, preservation and shared recent-query semantics. These dates are
covered by the channel signature and do not establish online freshness, author
trust, review or runtime qualification. Optional `attestations` remain separate
signed observations as described below.

Descriptor schema, embedded payload facts and package signatures are verified
before an entry is exposed. A repeated descriptor or two different descriptors
with the same authority/name/target/version/revision refuse the complete channel
as a conflict. Mixed authors and targets are permitted: they remain distinct
rows with explicit local authorization and target verdicts. Unknown fields or
required features refuse. Author-supplied review/runtime status fields therefore
cannot manufacture qualification through this schema.

A separate detached signature uses the existing 83-byte APKG-SIG transcript,
domain 2 (`channel`). Descriptor signatures remain domain 1. Signing and
verification share the same framing rules; no format/domain fallback occurs.
A snapshot is bounded by the context's object limit (16 MiB by default) and
holds at most 4,096 entries. It embeds the complete descriptor of every
retained build, so the object limit, not the smaller working reserve of plans
and state records, bounds it: a [system package](system-packages.md#limits)
lists thousands of files in each build. This is not an archive-content verifier: authenticating an
archive reference does not prove that its bytes have been fetched or retained.

## Root policy and role separation

Policy still requires `authorities`. It now optionally accepts `channels`, an
array with the same sorted `id`/`keys` shape. Keys are nonempty Ed25519 grants;
duplicate ids/keys and unknown fields refuse. Both role arrays are shown during
root-initialization confirmation and persisted in the exact approved policy.
Existing authority-only policies remain valid and grant no channel trust.
The [attestation profile](attestations.md) adds optional `reviewers`/`testers`
arrays with the same grant shape; every supplied role is displayed for approval.
An `authorities` entry may also carry `"permissions":["system"]`, the right to
place [system packages](system-packages.md#authorization) in the root; the
field is refused on every other role and with any other value.

A channel key authorizes discovery for its named channel id. It does not
approve package authors, targets, system writes, review or runtime testing.
An authority key authorizes package signatures for its named authority and does
not grant channel privileges; it authorizes system packages only with the
`system` permission. The operator may explicitly grant both roles to
one key/id; possession of one role never creates the other. Nothing updates
the policy implicitly, and no subscription installs keys.

### Changing the policy

Rotation, reset and revocation are one operation: `apkg_plan_policy`, or
`apkg policy ROOT POLICY-FILE`, replaces the whole policy with a complete
canonical policy object. Its presentation lists every grant added and revoked,
role by role, the `system` permission included, and every installed package
whose signing key loses its authority grant. Those packages stay installed; their author trust reads as
untrusted. The plan rewrites root state only, through the common journal:
installed records, channel floors and retained observations are unchanged, and
a plan made before any other change is stale. A rollback never crosses a policy
change, in either direction; reverting a change is another policy plan.

A producer's new key therefore reaches a root only when its operator approves
a policy naming it. A signed statement by the old key endorsing the new one
would let a client propose that plan, not skip it; that statement format is
not defined.

## Public context API and lifetime

`apkg_channel_read` copies the signed object and verifies its configured id,
channel signature and current root policy. The explicit minimum-sequence
argument rejects snapshots below the caller's known floor. The API creates no
files, fetches nothing, creates no root and performs no recovery. A ready root
with explicit trust policy is required.

`apkg_channel_get` and `apkg_channel_entry_at` expose immutable borrowed views
owned by the channel handle. Names and full descriptor/signature byte views
remain valid after input buffers and the original context are freed, until the
channel itself is freed. Views include exact descriptor/archive digests,
archive length, revision and separate signature/author-trust/target facts.

`apkg_channel_package` rechecks the root path/physical binding, root id, target
and exact policy before decoding a selected descriptor. Another root or changed
policy/target requires a fresh channel observation. Author and target checks
still run independently through the existing signed-package reader. Returned
packages own their bytes and survive channel/context release. This lookup does
does not itself fetch an archive or promise blob availability. The
[selected transfer](#host-http-discovery-and-selected-archive-transfer) performs transport and binds
received bytes to the selected artifact separately.

Freshness is **unknown**. A valid signature and explicit sequence floor do not
prove the latest online state. Reads enforce the root's explicitly accepted
sequence/digest plus any stricter caller floor. The view exposes
`accepted_sequence` independently; it is unknown before first acceptance.
Revocation observation and current review status remain separate facts.

## Root source list

A root keeps its own ordered list of named sources, each a channel identity at
an endpoint, as pkg's channel list did:

```sh
apkg source-add ROOT NAME ENDPOINT CHANNEL-ID [--confirm DIGEST]
apkg source-remove ROOT NAME [--confirm DIGEST]
apkg source-list ROOT
apkg source-install ROOT NAME [--recommends] [--confirm DIGEST]
```

The list lives in root state as an optional `sources` array and changes only
through a state-only plan that shows each source added or removed and the
resulting order. Adding a source first opens and verifies its channel under
the current policy, so it never stands in for granting the channel key.
Removing one leaves what was installed from it in place. Names are 1 to 63
letters, digits, `.`, `_` or `-`, starting with a letter or digit; names and
endpoint/channel pairs are unique, and a root lists at most 256 sources (see
[limits](#limits)).

`source-install` reads every enabled source in order and installs or upgrades
the named package. The newest trusted candidate for the root's target wins;
an equal version and revision goes to the earlier source. Dependencies are
pooled across the list under the same rule, and each package is prepared from
the source that offers it. Each source that supplies a package advances its own
replay floor and contributes its observations; the others are untouched. A
source that cannot be read and has no [kept index](#kept-indexes-and-offline-use),
the same name from two authorities, and candidates with no defined order
refuse rather than narrow the choice silently. System packages never come
from this list (see [system updates](#system-updates)). A package
that is already current yields an unchanged result. Rollback keeps the current
list, and a list change itself is never rolled back.

## Software Sources

Software Sources build on the root source list above, in the way apt and dnf
manage their repositories. The list itself, its order and every addition or
removal stay in root state and change only through an approved plan. What a
machine keeps about each source locally (whether it is enabled, its last
verified index, the system source) is local, unsigned state beside the root.
None of it grants a key or a permission.

```sh
apkg source-list ROOT [--json]
apkg source-enable ROOT NAME
apkg source-disable ROOT NAME
apkg source-refresh ROOT [NAME] [--json]
apkg source-search ROOT TEXT [--json]
apkg source-import ROOT FILE [--confirm DIGEST]
apkg system-source ROOT [--json]
apkg system-source ROOT NAME [--package NAME]
apkg system-source ROOT ENDPOINT CHANNEL-ID [--package NAME]
```

The same operations are client calls in `include/apkg_client.h`, one per
operation: `apkg_client_source_enable`, `apkg_client_source_list_format`,
`apkg_client_source_refresh`, `apkg_client_source_search`,
`apkg_client_source_import`, `apkg_client_system_source_set` and
`apkg_client_system_source_get`. Each output is tab-separated text lines or,
with `json` set, one canonical JSON object: sorted keys, numbers as strings,
no whitespace, so the engine's own reader can parse it. The header describes
every column and field.

### Enabled and disabled sources

A disabled source stays in the list, in its place, with its kept index. It
is not refreshed, searched or installed from until it is enabled again.
Enabling and disabling take effect at once and need no plan, because neither
widens what the root trusts. A source that is removed and added again starts
enabled. `source-list` shows, per source: order, name, channel ID, endpoint,
`enabled` or `disabled`, whether an index is kept, when it was fetched (UTC),
the publisher day of that snapshot and its sequence.

### Kept indexes and offline use

Each time a source's channel is read and verified (`source-add`,
`source-import`, `source-refresh`, `source-install`), the exact signed
snapshot is kept for it. `source-refresh` reads one source or every enabled
source and reports per source one of:

| Result | Meaning |
|---|---|
| `updated` | A newer verified snapshot is now kept. |
| `unchanged` | The source still serves the kept snapshot. |
| `offline` | The source cannot be reached; its kept index stays in use. |
| `refused` | The source served something not accepted, such as an older snapshot or other content at the kept sequence; the kept index stays. |
| `none` | No usable index: the source cannot be read and nothing valid is kept. |

The report gives the fetch time and the publisher day of the index in use,
so an old index is visible as such. The command fails only when a source has
no usable index.

A kept index is never trusted by itself. Every use reads it again under the
root's current policy and replay floor, as a freshly fetched channel is read,
so a withdrawn channel key, a damaged file or a snapshot below the root's
floor makes it unusable. A source is always read with the kept snapshot's
sequence as its minimum: a server can never move a machine back to an older
index, and two different snapshots at one sequence are refused. To accept a
channel that was legitimately started over, remove the source and add it
again.

`source-search` and `source-list` read no network. `source-install` reads
every enabled source live. A source that cannot be read takes part with its
kept index: its packages still count when the newest build is chosen, but a
choice that needs its archives refuses and names the source, rather than
silently installing something else. A source with no kept index refuses as
before.

### Search

`source-search ROOT TEXT` matches package names and summaries,
case-insensitively, over the kept indexes of all enabled sources and returns
one row per package name: the build `source-install` would choose, its
source, the other sources offering the name with their newest version, and a
state.

| State | Meaning |
|---|---|
| `install`, `upgrade` | The build install would choose. |
| `current` | The installed build is the newest offered. |
| `older` | Only builds older than the installed one are offered. |
| `other-authority` | Offered only by another authority than the installed package's. |
| `conflict` | Install would refuse: several authorities, or builds without an order. |
| `system` | A system package, which no application source supplies. |
| `unavailable` | Untrusted, or built for another system. |

The choice follows install exactly: the newest trusted build for the root's
target wins, and an equal version and revision goes to the earlier source in
the list. The installed package's authority is kept: a build of the same
name signed by another authority is never a replacement, and install refuses
it with that reason.

`apkg_client_source_details` answers for one exact name what a client's page
of it shows: every build the enabled sources' kept indexes offer, with its
source, version, archive size, target, author, signature and trust state and
the signed presentation fields (summary, category, licence, repository), and
which build search chooses. It is JSON only, reads no network and changes
nothing.

### Limits

A root lists at most 256 sources, and the canonical list in root state is at
most 64 KiB (about 250 sources with 200-byte endpoints). Additions beyond
either refuse with `APKG_LIMIT` before any source is read. While installing,
the indexes of all enabled sources are held at once and together may use at
most half of the context's working memory; beyond that install refuses and
asks to disable sources.

### Distribution defaults

A distribution ships its default sources as a file and imports it once,
typically right after `apkg init`:

```json
{
  "sources": [
    {"name": "aros", "endpoint": "https://example.org/aros", "channel": "<32 hex digits>"},
    {"name": "extras", "endpoint": "https://example.org/extras", "channel": "<32 hex digits>", "enabled": false}
  ],
  "system": {"source": "aros", "package": "aros-base"}
}
```

`source-import ROOT FILE` adds the sources the root does not list yet, in
file order after the existing ones, through one plan, and keeps their
indexes. `enabled` (default `true`) applies only to sources it adds. A source
the root already lists at the same endpoint and channel is skipped, so the
import can run again after an update without undoing the user's choices; a
listed name with another endpoint or channel refuses. `system` is optional:
either `{"source": NAME}` or `{"endpoint": ..., "channel": ...}`, each with an
optional `package` (default `aros-base`), and it applies only when the root
has no system source yet. Whitespace and key order are free; keys and values
are as shown.

### System updates

Application sources never supply a system package (descriptor kind `system`):
`source-install` refuses one by name, and does not take one as a dependency
either, whatever the source and whatever its signer may do elsewhere. Adding
an application source therefore never changes where `aros-base` comes from.
Permission to place a system package comes only from the root's trust policy
(the `system` permission of an authority), as before.

The system source is chosen separately: `system-source ROOT NAME` copies the
endpoint and channel of a listed source, `system-source ROOT ENDPOINT
CHANNEL-ID` names them directly, and `--package` names the system package.
Because the selection is a copy, later changes to the source list leave it
in place. The selection only supplies defaults:

```sh
apkg system-stage ROOT WORK
apkg system-boot ROOT WORK --policy FILE --yes
```

are the [staging](system-staging.md) commands with the channel, package and
endpoint taken from it; the long forms still take them explicitly.

### Storage

Local source state lives in `ROOT.apkg-sources/`, beside the root as the
object and archive stores are (`DH0:.apkg-sources` for a volume root):

| File | Content |
|---|---|
| `settings` | Canonical JSON: `disabled` (names) and `system` (`channel`, `endpoint`, optional `name`, `package`). |
| `s<16 hex>.idx` | The last verified signed snapshot of one source, in the [source profile](sources.md#local-file-framing-and-replacement) format. |
| `s<16 hex>.at` | When it was fetched, its sequence, publisher day and snapshot digest. |

The 16 hex digits begin the SHA-256 of the source name, so names stay within
the 30 characters of FFS. Files are replaced atomically. Removing a source
removes its files. Deleting the whole directory loses only convenience: all
sources are enabled again, indexes are fetched on next use, and the system
source must be chosen again.

## Atomic local publication

`tools/apkg-channel ARCHIVE --directory CHANNEL --id CHANNEL-ID --sign KEY`
publishes one real PKG/1 artifact. It verifies the entire archive through the
common engine in a private, discarded validation root. That root authorizes the
artifact's claimed author key only for cryptographic/content/CPU verification;
it grants no author/account/channel rights to a client. The producer never
exports an existing root's private object store or recovery history.

The file layout is:

```text
CHANNEL/current                              # 64 lowercase SHA-256 hex + LF
CHANNEL/archives/ARCHIVE-SHA256.pkg
CHANNEL/snapshots/CHANNEL-SHA256/channel.json
CHANNEL/snapshots/CHANNEL-SHA256/channel.signature.json
CHANNEL/.publish.lock
```

Archive transfer uses 64 KiB chunks, with length and SHA-256 checks during copy.
Channel metadata is bounded to 16 MiB, the engine's object limit; a signature
envelope to 16 KiB. A publication that would exceed it is refused;
[retire old builds](#retiring-old-builds) to make room. Objects and metadata files are flushed and
published exclusively; existing immutable files must match instead of being
replaced. Parent directories are flushed, including on retry. A partial,
unreferenced snapshot may have missing files after process death; retry fills
only the missing files and verifies existing ones. Corrupt existing files refuse.

The sole commit is an atomic replacement of `current`, after the complete signed
snapshot and archive are retained/flushed. The producer checks that the previous
reference still matches before replacing it. Cooperative writers hold a stable
OS file lock across catalogue read/modify/sign/commit; process death releases
that lock without deleting another writer's lock file. Two concurrent publishers
therefore retain both entries and advance the sequence serially.

Before this commit, interruptions preserve the previous complete head. After
commit, the new head names complete immutable material. A final directory-flush
failure reports that the reference was updated but durability was not confirmed;
it does not blindly restore an old head. Idempotent retry verifies the retained
artifact/snapshot and finishes flushing. A successful identical retry does not
increment sequence. The same descriptor with different archive/signature bytes,
or different content under the same build identity, refuses explicitly.

The configured channel id and current signing key must remain continuous.
Changing a key requires a separate rotation protocol, not implicit acceptance
of a new signer. Sequence advances relative to the authenticated current head;
the producer alone cannot protect a reader from an older valid head. Readers
use the explicitly approved per-root replay floors below. This profile uses Linux/macOS POSIX locking, links, atomic replace
and flush operations. It does not certify Windows, network-filesystem semantics,
native DOS or power-loss durability.

Process death may leave owned private validation directories or unpublished
`.incoming-*`/`.current-*` files. Retry ignores unrelated preparations; it never
guesses that another writer has died or performs automatic garbage collection.

## Retiring old builds

A snapshot embeds the full descriptor of every build it lists and is bounded
to 16 MiB, so a channel that only grows is eventually refused: a system
package lists its whole inventory, about 1 MB per build. The producer retires
builds explicitly:

```sh
tools/apkg-channel ARCHIVE --directory CHANNEL --id CHANNEL-ID --sign KEY --keep N
tools/apkg-channel --directory CHANNEL --id CHANNEL-ID --sign KEY --keep N
```

With `--keep N` the next snapshot lists only the N newest builds of each
authority/name/target; the first form publishes `ARCHIVE` in the same
snapshot, the second only retires. Builds are ordered as clients order them:
by version (numbers compared as numbers, a `-test`, `-preview` or `-rc`
pre-release before its release, then a `-rN` rebuild), then by revision. A
group whose builds have no defined order, such as `2.0-test1` beside
`2.0-rc1`, is not retired: the command refuses and nothing changes. A build
that would itself be retired at once is refused rather than published.

Retirement is a publication like any other, under the writer lock: the new
snapshot is signed with the channel key, verified, retained, and `current`
moves to it with the sequence advanced by one. Afterwards the archives that
the new snapshot no longer references are removed from `archives/`, including
those left by a retirement that stopped between its commit and its removals;
only names of the form `SHA-256.pkg` are considered. A publication without
`--keep` never removes an archive. When nothing is to be retired and the
archive is already published unchanged, the result is `changed: false` and
the sequence stays, as for any idempotent retry. With `--keep` the JSON
result adds `retired` (name, target, version and revision of each retired
build) and `archives_removed`. Older snapshot directories stay, immutable;
the archives they name may be gone.

What clients rely on is unaffected:

- Selection, `channel-update`, the [mirror](#verified-mirror) and
  [system staging](system-staging.md) take the newest trusted build of a
  package for the root's target, which every group keeps as long as its
  newest builds are signed by keys the clients trust. `update=current` and
  `system=current` compare that build with the installed one.
- Replay floors only require the sequence not to go back; retirement advances
  it.
- [Publication days](publication-news.md) of a new build come from the
  related builds of the previous head. Each kept build already carries the
  earliest day of the builds before it, so the first days survive the
  retirement of the build they were first recorded on.
- Publication news compares the newest build of each group between two
  snapshots, so retiring older builds reports nothing.
- Rollback and repair of an installed build use the root's own store and
  history, not the channel. Repair of a build whose objects the store lost,
  and the recovery of a transaction left pending with missing objects, fetch
  that build's archive from the endpoint they are given: they need the build
  still listed there. A staged system update carries its build in its own
  mirror and does not depend on the publisher. Keep at least the builds that
  installations may still be applying (`--keep 2` or more).
- A reader that fetched the previous snapshot just before the retirement may
  find a retired archive gone; it reads the channel again.

## One TOML publishing command

```sh
./tools/apkg-publish Drawer --common --channel CHANNEL \
  --sign author.key --authority AUTHOR-ID --runtime native \
  --channel-id CHANNEL-ID --channel-sign channel.key
```

The common mode builds privately with `apkg-build`, then invokes the atomic file
producer. Both signing keys must be outside the source and public channel;
source and channel trees must be disjoint. Original source bytes/modes remain
untouched. Output identifies the exact descriptor/archive/snapshot and asserts
open publication, with no independent review or runtime qualification.
The inherited publishing bridge is now an explicit `--legacy` regression path;
common publication is the default, including in the installed helpers.

## Native opening and inspection

```sh
./build/apkg channel-open ROOT CHANNEL CHANNEL-ID MIN-SEQUENCE
./build/apkg channel-inspect ROOT SNAPSHOT-DIRECTORY CHANNEL-ID MIN-SEQUENCE
./build/apkg-core verify-object channel channel.json channel.signature.json
```

`apkg_channel_open_file` opens `current`, verifies the immutable snapshot and
its role/sequence policy, checks that the object digest matches the reference,
then rechecks the reference. It creates no files and fetches no archive.
Selected package decoding checks the reference again; a changed head requires
fresh discovery. Borrowed views remain immutable observations of that snapshot.
Plans retain owned source preconditions, as specified below. Shared client
selection also binds the discovered snapshot before any archive preparation.

The JSON inspection result includes descriptor/archive identities, author trust,
target verdict, unknown freshness, unchecked payload availability and unasserted
qualifications. `channel-inspect` reads a supplied immutable snapshot directory
containing `channel.json` and `channel.signature.json`; it is not a safe mutable
two-file publishing procedure.

`verify-object` checks metadata cryptography/schema without granting signer
roles or checking archive bytes. `archive-check ROOT ARCHIVE` explicitly imports
and verifies a complete artifact against an existing root policy; it may retain
verified blobs beside that root but changes no managed generation. The publisher
uses it only with its private validation root. No implicit root initialization or
trust expansion is performed by the importer.

## Verified mirror

`apkg channel-mirror ROOT ENDPOINT CHANNEL-ID NAME DIRECTORY`
(`apkg_client_channel_mirror`) turns `DIRECTORY` into a file channel that
holds what the next update of one package needs, for an updater that applies
[where there is no network](system-packages.md#fetch-then-apply).

The channel at `ENDPOINT` is opened as `channel-open` opens it: under the
root's policy, with its replay floor, the root read-only. The mirror then
holds:

```text
DIRECTORY/current
DIRECTORY/snapshots/SNAPSHOT-SHA256/channel.json
DIRECTORY/snapshots/SNAPSHOT-SHA256/channel.signature.json
DIRECTORY/archives/ARCHIVE-SHA256.pkg
```

The snapshot files are the bytes that were served and verified, unchanged:
the mirror is authenticated by the same channel signature as its source, and
a reader checks it as it checks any file channel. Only the archive of the
selected build is copied, the newest one of `NAME` that the root's policy
trusts for the root's target; the snapshot still lists the channel's other
builds, whose archives the mirror does not hold.

Every file is written under a transfer name and renamed once whole; the
archive takes its name only with the size and SHA-256 the signed snapshot
gives it. `current` is replaced last, in one step, so a reader sees the
previous complete mirror or the new one. A transfer does not resume. After
`current` is switched, archives and snapshot directories it no longer
references are removed. A mirror that already holds the snapshot and a
verified archive is left as it is and reported unchanged. One mirror
directory has one writer at a time.

## Remaining batches

1. Independent signed review/runtime facts, issuer policy and stale/revoked
   evidence handling; online freshness/revocation policy remains explicit work.
2. Interactive native catalogue/settings integration and consumer migration. The shared planner, discovery adapter and worker channel
   operation below are implemented host checkpoints.
3. Native transport/filesystem runtime qualification and retention/cleanup policy.

The final FUSION-ALPHA publishing/discovery/operation scenario and exact-source
Linux/macOS qualification remain required. Native execution, production portal
cutover and joint-release claims remain separate gates.

## Host HTTP discovery and selected archive transfer

`apkg_channel_open_http` reads the same endpoint members as the file reader,
checks both roles and the snapshot digest, then rereads `current`. Discovery is
read-only and creates no cache. Its observer reports one operation identity,
monotonic transferred bytes and an unknown total across the metadata requests.
The root's durable replay floor is enforced automatically. A caller can supply
a stricter floor without changing the stored value.

The Linux/macOS adapter launches host `curl` directly without a shell or the
legacy client's global request state. It disables curlrc loading, retains normal
TLS certificate verification, limits redirects to five, connection time to ten
seconds and each request to 120 seconds. HTTPS redirects cannot downgrade to
HTTP. The parent independently enforces byte bounds, polls cancellation, drains
bounded diagnostics and reaps its own subprocess. Metadata is bounded in memory;
archive data streams through 64 KiB buffers. The Windows HTTP adapter is
explicitly unsupported. Local fixtures qualify HTTP behavior, not HTTPS server
interoperability or native networking.

AROS has no `curl`. Its adapter reads a channel with the inherited HTTP client
over `bsdsocket.library`, with Mbed TLS and the bundled certificate authorities
carried in the program. The client reports each received body length before
keeping it, which is where the adapter enforces the byte bound and polls
cancellation; a response is spooled to a private temporary file and then
checked against the same bound. Redirects stop at five, and an HTTPS request
never follows a redirect to another scheme. `make test-apkg-http-client` runs
the HTTP channel suite through this client on a host, over plain HTTP; TLS and
`bsdsocket` behavior are established only by a run on AROS.

`apkg_channel_fetch` requires a write context and a file/HTTP-bound channel.
It rechecks current source/root policy/target, transfers exactly the selected
archive and imports it through the common verifier. Whole-file size/SHA-256 and
exact selected descriptor/signature must all agree. It then rechecks source and
policy before retaining the archive. A valid archive belonging to another signed
package refuses even if the channel signed its whole-file digest.

Verified whole archives live privately at `<root>.apkg-archives/<sha256>.pkg`
with mode 0600 in a mode 0700 directory. Exclusive incoming files are flushed
before no-overwrite publication and directory flush. Cache hits are rehashed;
corrupt existing bytes are preserved and refused. Cancellation and ordinary
failures remove the operation's incoming file. A process killed during a copy
can leave unreferenced staging data; garbage collection is not implemented.
A failure after cache publication can leave a verified archive for safe retry.
Imported payload objects may also remain as preparation. Fetch does not commit
installed state or advance database generation.

The explicit CLI is `apkg channel-fetch ROOT ENDPOINT CHANNEL-ID INDEX
[MIN-SEQUENCE]`; `channel-open` accepts either a local directory or an HTTP(S)
URL. Observer phases distinguish checking from transfer. Selected packages
retain the source facts described below. The default common client uses this
transport; the inherited backend remains an explicit regression baseline.

## Archives rebuilt from the author's archive

A channel may leave its PKG/1 archives out and say instead where each one's
content is: the archive an author already publishes, a ZIP or an LHA at its
own address. When `archives/ARCHIVE-SHA256.pkg` is not there (HTTP 404, or no
file in a directory channel), `apkg_channel_fetch`, the restore of missing
objects and the system mirror read `upstream/ARCHIVE-SHA256/` of the same
endpoint:

```text
CHANNEL/upstream/ARCHIVE-SHA256/upstream.json
CHANNEL/upstream/ARCHIVE-SHA256/descriptor.json
CHANNEL/upstream/ARCHIVE-SHA256/signature.json
CHANNEL/upstream/ARCHIVE-SHA256/objects/OBJECT-SHA256   only objects no member holds
```

`upstream.json` is canonical JSON like every other object (sorted keys, no
spaces, numbers as decimal strings):

```json
{"archive":{"sha256":"…","size":"…"},"format":"apkg-upstream-1",
 "objects":[{"member":"MyApp/MyApp","sha256":"…","size":"…"},{"sha256":"…","size":"…"}],
 "source":{"format":"zip","sha256":"…","size":"…","url":"https://…"}}
```

PKG/1 as `tools/apkg-build` writes it is one byte sequence for one content:
the header, `descriptor.json`, `signature.json`, then every object once in
digest order. The client downloads the author's archive into the archive
cache under a transfer name (stall-bounded like `apkg fetch`, at most the size
`upstream.json` gives: 1 GiB for a ZIP, 64 MiB for an LHA, whose reader holds
it in memory), checks its size and SHA-256, unpacks it into a private drawer
beside it, and writes the archive again: each object from its member or from
`objects/`, each one checked against its digest on the way. The result then
goes through exactly the checks of a downloaded archive: whole-file size and
SHA-256 from the signed entry, then the import. Nothing in `upstream/` is
trusted; a wrong part, a changed author's archive or a changed member gives
another digest and is refused with the reason, and nothing is installed. The
transfer file and the unpack drawer are removed whatever the outcome; a cached
archive is used offline as before.

Unpacking needs a reader, which the engine does not carry:
`apkg_client_unpacker` sets it for the process. The `apkg` command (built
with `APKG_UNPACK`) and PkgManager set arospkg's own ZIP and LHA readers
(`src/apkg/unpack.c`, zlib), which refuse absolute paths, volume names and
`..` before writing anything. Without a reader such an archive is refused as
unsupported.

## Plain download

`apkg fetch URL [OUTPUT|-] [--sha256 HEX] [--max-bytes N]` downloads one file,
as `curl -fLo` would, through the same transport as HTTP channels: the system's
`curl` on Linux and macOS, the built-in client with its own TLS on AROS. No
root, channel or trust policy is involved, and nothing is verified beyond an
optional SHA-256 the caller supplies.

| Argument | Effect |
|---|---|
| `URL` | `http://` or `https://`. A query is allowed; spaces, credentials and a `#fragment` are refused (percent-encode other characters). `[]` and `{}` are literal. |
| `OUTPUT` | The file to write; without it, the last path segment of the URL in the current directory, the query left out. `-` writes standard output. A drawer or link refuses. |
| `--sha256 HEX` | The file keeps its name only if its SHA-256 matches; otherwise nothing is kept (status 10). Not with `-`. |
| `--max-bytes N` | Refuses a larger body (status 3). The default and ceiling is 2 GiB - 1. |

The body goes to a temporary `.apkg-fetch` file beside the output, is flushed,
then takes the output's name through the [replacement service](journal.md#replacement-without-replaceobject).
A refused or interrupted fetch leaves an earlier file of that name unchanged.
A fetch has no total time limit; on a host, curl ends a transfer slower than
one byte per second for a minute. Redirects stop at five and never leave HTTPS.
On success the size and SHA-256 are printed on standard error. The same call
is `apkg_client_fetch` in the client API.

## Project search

`apkg discover WORDS... [--service TEMPLATE] [--json]` asks a project index
which projects resemble the words and lists what it answers. It is not part of
installation: no root, channel or trust policy is involved, a row installs
nothing, and it names a project and the page it lives on.

No index is built in. `TEMPLATE` is an `http://` or `https://` URL holding
`{searchTerms}` once, as an OpenSearch description gives it; without
`--service` it is read from the `APKG_DISCOVER` variable (on AROS
`ENV:APKG_DISCOVER`, kept across restarts by `SetEnv SAVE`). With neither, the
command refuses with status 5 and sends nothing. The words are percent-encoded
as UTF-8, at most 400 bytes, and leave the machine only to that address.

The index answers with JSON: an array of objects, or an object whose `items`
is one. Of each object `full_name` or `name`, `description`, `url`,
`platforms` and `score` (0 to 1) are read; other members are ignored. The
answer is read by the [tolerant reader](../../src/apkg/loose_json.c), never by
the reader of signed documents, and is limited to 1 MiB. At most 50 rows are
kept and the rest are counted.

Nothing the index sends is trusted. Every text becomes one line of printable
ASCII: typographic dashes and quotes take their plain forms, other characters
outside ASCII a question mark, control characters a space. An address is kept
only when it is an `http://` or `https://` URL without spaces, quotes,
credentials or a fragment. `--json` prints the rows as one canonical array
with the members `description`, `name`, `platforms`, `score` (0 to 100 as
text, or null) and `url`. The same call is `apkg_client_discover` in the
client API.

PkgManager makes the same call from a window of its own: **Similar...** under
the list, or **Catalogue > Similar projects...**. The field starts with the
words of the Search field, or else the selected application's name; opening
the window sends nothing, and **Search** or Return sends the words. The window
names the host they go to. Each project is listed with its name, how alike
the index found it, its platforms, its description and the address of its
page as a link, opened through `openurl.library` like every link of the
program. The rows are not part of the catalogue: PkgManager compares them with
nothing and installs none of them. The index is the same `APKG_DISCOVER`
template, read at each search and at most 511 characters long; without one the
window says how to set it and sends nothing. The request runs in the program's
one worker, so a search waits for an operation under way, and it cannot be
cancelled once sent. `PkgManager --similar WORDS` opens the window and searches
at the start.

## Source-bound approved plans

Packages selected from file/HTTP channels retain owned origin records. Fetch
preserves those records after verifying the actual archive. Install, upgrade
and dependency resolution copy the origins of selected packages into the
canonical plan and its approval digest. Exact duplicates are folded in a stable
order; unused candidates impose no source obligation. Each record binds the
channel id, sequence, immutable snapshot digest, signer key, endpoint/transport, root id,
root/anchor paths and physical identity, policy digest and target. Paths are
hex-encoded local bytes, not executable commands. Raw immutable metadata supplied
directly to `apkg_channel_read` has no mutable endpoint to bind.

Planning verifies those facts. Execution rechecks reference, immutable object,
channel signature/role and current root policy during its CHECK phase, after
staging and before the commit decision. Snapshot bytes must still match the
original authenticated digest. Changed inputs require explicit approval of a
fresh applicable plan; network errors and cancellation do not authorize using
stale source facts. Checks run under the common mutation lock and bounded host
transport; they do not lock an external publisher. After the recorded commit
decision, source availability is irrelevant to completing local recovery.

Plan records own their bytes after channel/package objects are freed. Origins
remain in local plan/history records and are not copied into installed-state
records. Repair/removal and rollback from verified retained history therefore
work without a channel. Older journal plans without origins remain recoverable;
new origin fields are structurally validated without contacting a source during
recovery. Replay floors use the same journal through the following profile.

## Journaled replay floors

`apkg_plan_channel_accept` creates an explicit metadata plan for an already
verified channel. It grants no author/channel keys or independent qualification.
Approval and execution use the common root lock, journal, generation, recovery
and history. Reading, opening, selecting and fetching never advance a floor.
The current experimental CLI is `apkg channel-accept ROOT ENDPOINT
CHANNEL-ID [--confirm DIGEST]`: first invocation previews, the confirmed digest
executes. `channel-open` reports `accepted_sequence` or null separately from
unknown online freshness. PkgManager refresh uses the common discovery worker;
the scoped [M1 trial](evidence/m1-final/README.md) exercised refresh and offline
profile restoration. Approved channel install also records the selected floor
in its single common transaction.

Root bodies optionally contain `channel_heads`, sorted unique records with
exactly `id`, positive uint64 decimal `sequence` and `snapshot_sha256`. At most
1,024 channel identities are retained; exceeding the bound refuses rather than
forgetting older marks. Pre-floor common roots read as an empty registry. New
root generations retain it across all package operations. Policy changes or
endpoint changes do not implicitly reset it. Each accepted identity applies to
all its mirrors, independently of other identities or author trust.

Authenticated metadata below a stored sequence refuses as stale. A different
snapshot at the same sequence refuses as a conflict, including on another
mirror; equal sequence/digest is valid. Higher sequences can be observed without
writing. Only approved acceptance advances the persistent mark. Repeating an
explicit acceptance records another metadata generation while preserving the
same floor. It never silently lowers one. This protects persisted observations;
it does not prove that the observed signed head is the latest online head.

Root bodies also carry `package_generation`, a positive revision no greater than
the overall generation. Initialization starts both at 1; package operations
advance both, while channel acceptance advances only the overall generation.
Pre-extension common roots use their existing generation as the package
revision. This separates journal concurrency from package-history applicability.
A package rollback after catalogue-only updates still binds the exact current
root for execution, validates its selected history's intent/new-state hashes,
requires unchanged package revision/installed facts/policy/identity/target, and
preserves the latest replay registry. A subsequent package operation, including
rollback, invalidates reuse of that history. Restoring package state never
restores a lower catalogue floor. Attempting to use a channel-acceptance history
as a package rollback explicitly refuses; it cannot masquerade as undoing a
security floor.

Cancellation before decision restores or preserves the previous root. A
recorded decision is completed from local journal data even when the endpoint
is gone. Host tests exercise I/O failures, process death, interrupted recovery,
allocation failures and competing plans. Power-loss and native filesystem
qualification remain separate gates.

## Shared dependency-aware client workflow

`apkg_plan_channel_install` takes an already verified channel and an exact
requested descriptor digest. It checks the context/root and durable replay
state, builds the relevant metadata pool, then uses the existing resolver.
Compatible installed providers retain preference. Candidate ordering prefers
newer comparable versions/revisions and stays deterministic; conflict-driven
backtracking remains the common solver's responsibility.

Only selected new packages' archives are fetched and verified. Unselected or
already installed providers do not cause archive downloads. Metadata dependency
failure precedes archive preparation. The final canonical plan includes package
changes, installation reasons, selected source origins and the channel's new
replay floor. One approval, generation and journal commit all those facts.
Decline/cancellation/error before execution leaves installed state and floor
unchanged, while verified archive/object preparation can remain private.
Recovery/repair/rollback from retained content do not consult the channel.

The channel can contain up to its existing 4,096 rows. This workflow bounds the
relevant pool to one explicit request plus 128 candidate versions, with at most
128 installed packages and one million dependency-row inspections. Exceeding a
bound refuses; the client does not truncate the candidate set or silently omit
relations. Mandatory dependencies of existing installed packages are considered,
so replacing a provider does not ignore another package's needs. Recommendations
are included only when explicitly requested.

Shared convenience entry points live in `apkg_client.h`:

- `apkg_client_channel_open` returns an owned typed catalogue for interactive
  browsing, using the same read-only discovery as JSON queries. Channel and
  entry views remain valid after its temporary context closes. Names, versions,
  revisions and trust/target facts retain their complete common representation.
  `apkg_client_channel_selection` creates the exact selection string for a row;
  it never substitutes a name lookup or asserts installation authorization.
  Browsing and creating that string fetch no archives. A subsequent apply
  revalidates the observed snapshot and package authorization.
- `apkg_client_channel_query` performs read-only file/HTTP discovery and returns
  owned complete JSON facts, including blocked-author/target rows, accepted
  sequence, exact digests, unknown online freshness and unasserted independent
  qualifications.
- `apkg_client_channel_apply` accepts the exact selection string
  `CHANNEL-ID/SNAPSHOT-SHA256/DESCRIPTOR-SHA256`. A changed discovered snapshot
  refuses before archive preparation. It retains one plan through confirmation
  and never resolves again after approval.

The explicit common CLI uses:

```sh
./build/apkg channel-open ROOT ENDPOINT CHANNEL-ID
./build/apkg channel-install ROOT ENDPOINT CHANNEL-ID SNAPSHOT-SHA256 DESCRIPTOR-SHA256
# Repeat the same selection with --confirm PLAN-DIGEST after reviewing the plan.
```

`--recommends` opts into optional recommendations. Plan presentation includes
channel id/key/snapshot/floor plus package signer, content, ownership and
configuration effects. Author/channel trust does not assert review/runtime
qualification. The default `build/apkg` uses the same common client. The scoped
[M1 trial](evidence/m1-final/README.md) exercised representative native
interaction; comprehensive native client qualification remains open.

The actual PkgManager worker dispatches `APKG_CLIENT_CHANNEL` through the same
client function. Its advanced operation panel accepts the endpoint and complete
selection string. `pm_common_channel_query` shares complete owned discovery JSON
without reducing identities to legacy fixed-width table rows. Progress messages
copy all 128 operation-id bits, 64-bit event sequence/counters and phase. A failed
message allocation reports out-of-memory with the accurate filesystem outcome;
the final completion message is preallocated.

The fusion UI now includes a signed-catalogue window. The user supplies a
file/HTTP endpoint and channel identity, loads it on the DOS worker, searches
full names/authorities/targets, inspects independent author/channel trust and
target facts, and selects a row for install/update review. The worker copies
the catalogue into one bounded `AllocVec` allocation, including all strings,
64-bit revisions and exact selections; library handles die on the worker.
Blocked rows remain inspectable. The review button passes the selected
endpoint and exact snapshot/descriptor selection to the existing shared
plan/confirmation path. Individual signed observations retain their separate
authority and independence facts; no independent qualification is asserted
when none is authorized.

The UI owns the cancellation token until completion, allowing cancellation
during an HTTP wait without depending on another progress event. Closing the
catalogue window cancels an outstanding discovery. Failed/cancelled refreshes
retain the previous catalogue. Host tests exercise the actual discovery and
installation workers and allocation ownership; SDK header/type checks cover
the UI wiring. The main installed list now owns full common snapshot rows and
evidence, with complete name/version/revision display, search and action
identities. Installed LIST/SHOW and RUN/REMOVE have common ARexx source wiring.
ARexx INSTALL and UPGRADE with a package name run the
[root source list](#root-source-list) install from the worker, through the usual
confirmation window. ROLLBACK uses the latest applicable common package
transaction. [Desktop controls](desktop-controls.md) inventories common
settings, news, filters and ARexx adapters. The scoped M1 trial exercised
representative interactions; the exhaustive native matrix and broader legacy
compatibility remain separate qualifications.

The [attestation profile](attestations.md#channel-carriage-and-catalogue-presentation)
adds optional per-entry signed observation sets. They preserve review/runtime
claims independently of open publication, author trust and current approval.
