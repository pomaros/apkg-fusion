<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 Tomasz Staniak -->

# arospkg 0.8.6: archive limits and the download

Proposed on the review branch `arospkg-large-archives`; not merged.
Upstream: arospkg [`376c16e`](https://github.com/tomaszstaniak/arospkg/commit/376c16e),
release v0.8.6. Only this change is taken; the rest of 0.8.0 to 0.8.6
(the PkgManager window, pictures, Upgrade all) is not on this branch.

## Inherited sources

| Change | Files |
|---|---|
| A downloaded archive may be 1 GiB (64 MiB), one unpacked ZIP member 1 GiB (128 MiB), all members 2 GiB (256 MiB); an LHA archive and each member 256 MiB | `libpkg/limits.h`, `arc.c` |
| `net_fetch` writes the body to `<dest>.part` as it arrives instead of holding the response in memory; a failed fetch deletes the partial file | `libpkg/net.c`, `net.h`, new `httpresp.c`, `httpresp.h` |
| The client knows the feature `large-archives` | `libpkg/relations.c` |
| An entry over a limit of clients up to 0.8.5 names `large-archives`; the review, `apkg-pack` and the index check accept the new sizes | `tools/mkindex.py`, `review.py`, `apkg-pack`, `ci_check_index.py` |
| Tests: the response reader, the limits at the new sizes, the review and feature rules | `tests/test_httpresp.c`, `test_zip_limits.c`, `make-zip-limits.py`, `test_review.py`, `test_relations.py`, `run-host-tests.sh` |

Left out: the limit of the catalogue's archive of icons (`libpkg/media.c`
is not in this tree), the version texts, and the `UPGRADEALL` line of
`tests/test_rexxcmd.c`.

## The common engine

No change. `src/apkg` has no limit on the size of an archive; its 64 MiB is
the default working memory of a context.

## Checked

`components/arospkg/tests/run-host-tests.sh` and `make test-fusion` pass on
the host. On AROS the same sources ran as arospkg 0.8.6 (x86_64 ABIv11,
mainline x86_64, Raspberry Pi); the build of this tree was not run on AROS.
