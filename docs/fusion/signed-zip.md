<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 John Knipper -->

# Signed ZIP proposal

This experimental profile lets an author distribute one ZIP through a
website, an archive service and a signed channel. The ordinary drawer and
its optional icon remain directly extractable. For manual installation,
copy the application drawer and its icon. Leave the top-level `.apkg/`
metadata out of the installation. Use apkg for managed system updates.

## Try it

From a clean checkout with a C compiler, zlib, make and Python 3.11 or later,
run the self-contained host tests with temporary signing keys and roots.

```sh
make test-signed-zip
```

For an existing [author drawer](authoring.md) and its sibling TOML,
use a persistent authority and a private author key. Set ROOT to a managed
test installation that trusts the author for the intended target.

```sh
make build/apkg
./tools/apkg-build Drawer --format zip --output release.zip \
  --authority "$AUTHORITY" --runtime native --sign "$AUTHOR_KEY"
unzip -l release.zip
./build/apkg archive-check "$ROOT" release.zip
./build/apkg install "$ROOT" release.zip
```

The final command previews the changes. Review them before repeating it
with `--confirm DIGEST` using the printed digest. To publish the identical
archive to a local test channel, use a separate channel key.

```sh
./tools/apkg-channel release.zip --directory "$CHANNEL" \
  --id "$CHANNEL_ID" --sign "$CHANNEL_KEY"
```

The [channel](channels.md#atomic-local-publication) retains the exact ZIP
bytes under its usual digest-based `.pkg` cache name. Import detects the
container from its header. A channel currently binds one archive to a
descriptor. Choose one container before publication. The builder still
defaults to PKG/1.

## Proposed wire profile

1. Store `.apkg/descriptor.json` and `.apkg/signature.json` first, in that
   order, uncompressed. The manifest is the existing canonical signed
   descriptor, including file hashes, modes, target, dependencies and
   configuration handling. Its detached author signature uses the existing
   descriptor domain. The signature record is at most 16 KiB.
2. Follow with exactly the descriptor inventory in order. Each file has
   its ordinary name and complete contents, including repeated content.
   Use explicit directory entries ending in a slash, with zero data.
   Declare each mode in the descriptor and match it in the ZIP Unix mode
   bits. The top-level `.apkg` name is reserved. File entries use `blob`
   references. Inline payload entries are outside this profile.
3. Use a single-disk ZIP32 with stored or raw DEFLATE payloads, up to 65,534
   entries including metadata, paths up to 1,024 bytes and both archive and
   total expanded size at most 2,147,483,647 bytes. The local and central
   headers must agree in physical order. The only allowed payload flag is
   UTF-8. Encryption, data descriptors, comments, extra fields, links,
   prepended data and trailing bytes are outside this profile.

The signature authenticates the manifest. Each file must match its signed
size and SHA-256, including when a verified object already exists. The
channel additionally binds the size and SHA-256 of the entire ZIP. A
recompressed copy changes that channel identity. Manual extraction alone
does not verify a signature or reconstruct AROS-specific metadata.

## Engine and recovery

The CLI and PkgManager register the streaming reader in
[zip.c](../../components/arospkg/src/libpkg/zip.c). Library clients must
register a reader with `apkg_client_zip_reader` before use. Builds without
one return UNSUPPORTED. The [importer](../../src/apkg/signed_zip.c) checks
the manifest and signer with the common engine and streams members into
the verified store without extracting paths into a live tree. A refused
import may retain verified objects. It cannot authorize installed changes.

The same approved plans, journal and [offline boot](system-staging.md)
handle both containers. During recovery the exact descriptor from the
approved state must match before the reader supplies missing objects.
The installed root needs no network connection for recovery from a
complete staged mirror.

Legacy ZIP and LHA archives keep the separate catalogue metadata path.
A failed signature or payload check on a signed ZIP ends that import.
Catalogue provenance, independent review, runtime qualification and the
integrity of installed files remain separate facts. The format and user
interface terminology are open for maintainer review.
