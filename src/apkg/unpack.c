/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Tomasz Staniak
 *
 * The reader of authors' archives for the engine (apkg_client_unpacker):
 * arospkg's own ZIP and LHA readers, which apkg 0.8 installs with. They
 * check every member path before writing any (no volume names, no "..",
 * no absolute paths), inflate ZIP members through fixed buffers and hold an
 * LHA archive in memory. Linked by the programs that set the reader (the
 * apkg command, PkgManager) with zlib; the engine itself does not need it. */
#include "apkg_client.h"
#include "../../components/arospkg/src/libpkg/zip.h"
#include "../../components/arospkg/src/libpkg/arc.h"
#include <stdio.h>

int ak_unpack_author_archive(const char *archive, const char *directory,
                             char why[160]);
int ak_unpack_author_archive(const char *archive, const char *directory,
                             char why[160]) {
    why[0] = 0;
    /* One member up to 1 GiB, the archive's members together below the
     * 2 GiB a PKG/1 archive can hold. arc_extract keeps an LHA member at
     * the reader's own in-memory limit. */
    if (arc_extract(archive, directory, "", 1073741824L, 2147483647L, NULL,
                    NULL, why)) {
        if (!why[0])
            snprintf(why, 160, "unreadable archive");
        return -1;
    }
    return 0;
}

void ak_register_archive_readers(void);
void ak_register_archive_readers(void) {
    apkg_client_unpacker(ak_unpack_author_archive);
    apkg_client_zip_reader(zip_visit_signed);
}
