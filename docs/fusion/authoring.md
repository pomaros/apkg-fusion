<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 John Knipper -->

# Common authoring checkpoint

`tools/apkg-build` builds a common-engine PKG/1 artifact from the existing
apkg-pack drawer and sibling `NAME.arospkg.toml`. It is an ALPHA-AUTHOR
implementation checkpoint, separate from the provisional publishing bridge in
`tools/apkg-publish`. It creates no managed root, trust policy or channel.

```sh
make build/apkg
./build/apkg keygen author.key
./tools/apkg-build Drawer --output package.pkg --sign author.key \
  --authority 0123456789abcdef0123456789abcdef --runtime native
```

Use `--format zip` with a `.zip` output for the experimental
[signed ZIP profile](signed-zip.md). The default remains PKG/1.

The authority is an explicitly chosen persistent publisher identity; it is not
inferred from a key or directory name. Publishing an artifact does not make that
authority trusted by clients. Root trust must independently authorize the exact
public key. `key-public` reports the public identity of an existing key.

## Source and metadata

`apkg source-inventory FOLDER` emits one canonical JSON observation on
success, without a status footer. Its `controls` array binds each interpreted
`.ameta` path to exact SHA-256 and size; these are source observations, not
additional payload entries. It hashes regular files in chunks, records
explicit directories and ordinary modes, and interprets per-directory `.ameta`
using the existing portable C parser. This interpretation is confined to source
observation: installed-tree operations never guess that an arbitrary personal
`.ameta` is authoring control.

Malformed headers/lines, parser reports, stale names, reserved control names,
unrepresentable comments and conflicts between live semantic attributes and
`.ameta` refuse the complete inventory. Unknown extension key/value pairs remain
ordered opaque facts. The host execute bit controls the native execute-inhibit
bit, matching `pkg_ameta_publish_word`; other protection bits remain intact.
Controls are limited to 1 MiB each and 2 MiB cumulatively; inventory JSON remains
bounded to 2 MiB. Unsupported paths, links and unknown live metadata refuse.
The source wrapper's allocation tests instrument its own allocations; the
inherited standalone `.ameta` service retains its own allocator.

The source drawer is copied privately. File bytes, paths, modes and control-file
hashes must agree with the first observation, and a second observation confirms
that the source did not change during copying. A changed control refuses even
when it spells the same effective protection word differently. Some hosts omit
xattrs during copy; missing recognized semantic carriers are supplied from the
validated source inventory, while new or conflicting copied values refuse.

The payload contains the named drawer, any explicitly declared sibling icon,
a byte-exact `Package.arospkg.toml` provenance copy and generated
`application.json` when `[launch]` is present. Hidden files and empty directories
remain entries. `.ameta` controls become signed semantic metadata, not ordinary
payload files. A mismatching pre-existing `application.json` refuses rather than
being replaced. Temporary owner-write permission allows generated files inside
a private copy of a read-only drawer; its original mode is restored before
signing. Source bytes and modes remain untouched.

`apkg source-entry PATH` observes only one named file/drawer and selects its
entry from the parent `.ameta`. It validates the parent control's syntax but
never inventories sibling file content. Unselected records, including names
absent outside the selected payload, are not imported or published. Selected
parent metadata must agree with any nondefault live semantic carrier; ambiguity
refuses. The builder re-observes selected drawer/icon facts after copying and
binds them explicitly into the signed payload. This preserves source-drawer
metadata even if the host copy primitive omits its carrier xattr.

The [host metadata profile](payload.md#host-semantic-metadata-profile) defines
protection, UTF-8 comments, Amiga ownership facts and opaque extensions. Source
root metadata is supported as an explicitly named authored drawer in the
payload. The engine-managed outer package folder remains a separate boundary;
this authoring change does not authorize arbitrary metadata on that container.

## System packages

`kind = "system"` builds a [system package](system-packages.md). The drawer
stands for the root itself: `Drawer/C/Copy` becomes the signed path `C/Copy`,
which the engine places at `ROOT/C/Copy`. The single-drawer rule therefore
does not apply: `subdir`, `icon` and `launch` refuse, the drawer is no payload
entry of its own, and no `Package.arospkg.toml` copy is added to the payload.
`config` names files relative to the drawer and maps to `preserve` as for
bundles; directories, empty ones included, are explicit entries with their
modes.

The builder refuses what such a package cannot carry: a path the engine keeps
for itself in a root (`db` or `.pkg` at the top, any component beginning with
`.apkg` or `.pkgold`), a path deeper than 32 components, `.ameta` controls or
semantic attributes, and a drawer without a file. The legacy catalogue bound of
2,048 files per package does not apply to this kind; the source inventory's
2 MiB bound does, which is about 8,000 files. `tools/apkg-publish` publishes
the artifact as any other in its default mode; its `--legacy` bridge refuses
the kind.

## TOML and signatures

The builder reuses apkg-pack's application-description generator and catalogue
validation rules, without its ZIP extraction or whole-program reads. The common
native bundle inspector checks generated launch containment, target and program
headers using bounded streaming. CPU inspection is not runtime qualification.

Versions and revisions travel unchanged, including orderable prereleases.
Existing depends, recommends, conflicts and replaces map to common relations;
unqualified TOML names bind to the explicitly selected authority and target.
A missing minimum version means `0`, minimum revision `1`. Recommendation
reasons remain in the exact signed TOML provenance. Supported descriptive
metadata also flows through the signed descriptor and catalogue to the common
CLI and PkgManager; see [desktop library](desktop-library.md).
The new optional `config` list names relative files inside the drawer and maps
to the engine's `preserve` configuration policy. Missing, duplicate, directory
and control-file configuration entries refuse.

`[[requires_system]]` tables (`type`, `id`, integer `min_version`) become the
descriptor's signed [system requirements](data-model.md#targets-and-system-requirements);
a malformed or repeated requirement refuses. Distribution constraints and
post-install notes, which have no common execution/presentation path, refuse. Unknown fields, including author
review claims, also refuse. Existing catalogue CPU/ABI/field/relation limits
still apply to this authoring checkpoint; broader common-engine API limits do
not imply that every legacy TOML consumer can represent them.

`keygen`, `key-public` and `sign-object KEY descriptor JSONFILE` use the common
executable's portable Ed25519 service. The existing `Pkg-Secret-Key: 1` seed and
public-key file format is retained. Damaged/noncanonical keys refuse; keygen
creates a private file exclusively and never replaces an existing key. Signed
JSON uses the same APKG-SIG domain framing consumed by the engine. No provisional
global request backend is used by this path.

## Artifact publication and remaining gates

Payload objects are streamed into a real PKG/1 envelope, rehashed during writing,
flushed, then published without replacing an existing output. Descriptor and
signature precede unique digest-addressed objects. The envelope's existing
2 GiB limit applies. An I/O failure before artifact publication removes its
private staging file. Process death can leave an unpublished `.apkg-build-*`
file; a retry ignores that file and never treats it as a channel publication.
No automatic stale-file deletion is implied.

This command emits an **unpublished** artifact. The [local signed-channel
producer](channels.md#atomic-local-publication) publishes it, and
`tools/apkg-publish` connects both steps by default. The helpers use the common
`build/apkg`; `--common` remains an explicit alias and `--legacy` selects the
old bridge only for regressions/rehearsals. Installed helpers include their
parser resources and resolve the installed common engine without a checkout.
File/HTTP selection, dependency-aware installation and independent qualification
observations are implemented. The final host scenario and exact-source
Linux/macOS CI passed; the separate [M1 trial](evidence/m1-final/README.md)
exercised representative native interaction. Broader native coverage,
metadata/timestamp semantics, complete legacy migration and portal adaptation
remain separate work. Host authoring fixtures do not execute native programs.

## Selective upstream packer update

The [arospkg 0.7.2 overlay](upstream-0.7.2.md) brings the inherited ZIP packer
up to 128 MiB per member, retaining its 256 MiB expanded total limit. ELF content
receives executable ZIP mode bits, including when the publishing host did not
mark that source file executable. This concerns the standalone inherited
`apkg-pack` ZIP path. The common `apkg-build` PKG/1 path preserves source modes
and validated AROS metadata through its own inventory and descriptor; its
existing engine/transport bounds remain enforced. The ZIP size increase is not
a claim that the common engine accepts 128 MiB members.
