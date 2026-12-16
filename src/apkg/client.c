/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 John Knipper */
#include "apkg_client.h"
#include "internal.h"
#include <errno.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int append(char *out, size_t cap, size_t *used, const char *format,
                  ...) {
    int n;
    va_list ap;
    va_start(ap, format);
    n = vsnprintf(out + *used, cap - *used, format, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= cap - *used)
        return -1;
    *used += (size_t)n;
    return 0;
}
apkg_status apkg_plan_format(const apkg_plan *p, char **out) {
    size_t cap, used = 0, i;
    char digest[65], root[33];
    ak_json j = {0};
    char target[32];
    int b;
    char *text;
    if (!out)
        return APKG_INVALID;
    *out = NULL;
    if (!p)
        return APKG_INVALID;
    if (p->changes)
        return ak_changes_format(p, out);
    /* Room for each effect's own line, not for the longest path a line
     * could hold: a package of many files stays within the bound. */
    cap = 4096;
    for (i = 0; i < p->view.effect_count; i++) {
        size_t line = p->effects[i].destination.size + 512;
        if (line > AK_MAX - cap)
            return APKG_LIMIT;
        cap += line;
    }
    if (p->absent) {
        size_t policy_size = strlen(p->root_record);
        if (policy_size > (AK_MAX - cap) / 2)
            return APKG_LIMIT;
        cap += policy_size * 2;
    }
    if (p->requirements) {
        size_t size = strlen(p->requirements);
        if (size > (AK_MAX - cap) / 2)
            return APKG_LIMIT;
        cap += size * 2;
    }
    text = malloc(cap);
    if (!text)
        return APKG_NOMEM;
    ak_tohex(p->view.plan_digest.bytes, 32, digest);
    ak_tohex(p->view.root_id.bytes, 16, root);
    {
        int parsed = ak_json_parse(p->root_record, strlen(p->root_record), &j);
        if (parsed) {
            free(text);
            return parsed == -2 ? APKG_NOMEM : APKG_INVALID;
        }
    }
    b = ak_member(&j, 0, "body");
    if (ak_string(&j, ak_member(&j, b, "target"), target, sizeof target)) {
        ak_json_free(&j);
        free(text);
        return APKG_INVALID;
    }
    if (append(text, cap, &used,
               "%s\nRoot folder: %s\nRoot identity: %s\nTarget: %s\nApproved "
               "plan: %s\n\n",
               p->absent ? "Initialize package root" : "Install signed package",
               p->root, root, target, digest))
        goto limit;
    if (!p->absent) {
        int arr = ak_member(&j, b, "installed");
        size_t last = 0;
        char authority[33], key[65];
        for (i = (size_t)arr + 1; i < j.tokens[arr].next; i = j.tokens[i].next)
            last = i;
        {
            int d = ak_member(&j, (int)last, "descriptor"),
                body = ak_member(&j, d, "body"),
                sig = ak_member(&j, (int)last, "signature");
            if (ak_string(&j, ak_member(&j, body, "authority"), authority,
                          sizeof authority) ||
                ak_string(&j, ak_member(&j, sig, "public_key"), key,
                          sizeof key))
                goto limit;
        }
        if (append(text, cap, &used,
                   "Package: %s\nPublisher: %s\nSignature: verified, "
                   "authorized key %s\nReview: no "
                   "independent review asserted here\nRuntime test: no runtime "
                   "qualification "
                   "asserted here\n\n",
                   p->name, authority, key))
            goto limit;
    } else {
        int policy = ak_member(&j, b, "policy");
        const char *roles[] = {"authorities", "channels", "reviewers", "testers"};
        const char *labels[] = {"publisher", "channel", "reviewer", "tester"};
        for (size_t role = 0; role < 4; role++) {
            int authorities =
                ak_member(&j, ak_member(&j, policy, "body"), roles[role]);
            if (authorities < 0)
                continue;
            for (i = (size_t)authorities + 1; i < j.tokens[authorities].next;
                 i = j.tokens[i].next) {
                char authority[33];
                int keys = ak_member(&j, (int)i, "keys");
                size_t k;
                if (ak_string(&j, ak_member(&j, (int)i, "id"), authority,
                              sizeof authority))
                    goto limit;
                for (k = (size_t)keys + 1; k < j.tokens[keys].next;
                     k = j.tokens[k].next) {
                    char key[65];
                    if (ak_string(&j, ak_member(&j, (int)k, "public_key"), key,
                                  sizeof key) ||
                        append(text, cap, &used,
                               "Authorize %s %s with key %s\n",
                               labels[role], authority, key))
                        goto limit;
                }
                if (!role && ak_member(&j, (int)i, "permissions") >= 0 &&
                    append(text, cap, &used,
                           "Allow publisher %s to place system packages in "
                           "the root\n",
                           authority))
                    goto limit;
            }
        }
    }
    if (p->requirements) {
        ak_buf lines = {0};
        lines.max = cap;
        apkg_status code = ak_system_format(p->requirements, &lines);
        if (!code && lines.bad)
            code = (apkg_status)lines.bad;
        if (code || append(text, cap, &used, "%s\n", lines.data + 1)) {
            free(lines.data);
            ak_json_free(&j);
            free(text);
            return code ? code : APKG_LIMIT;
        }
        free(lines.data);
    }
    if (append(text, cap, &used, "All planned effects:\n"))
        goto limit;
    for (i = 0; i < p->view.effect_count; i++) {
        const apkg_effect_view *effect = &p->effects[i];
        if (append(text, cap, &used, "%s %.*s\n",
                   effect->kind == APKG_EFFECT_TRUST      ? "Trust grants"
                   : effect->kind == APKG_EFFECT_DATABASE ? "Commit database"
                                                          : "Create",
                   (int)effect->destination.size, effect->destination.data))
            goto limit;
        if (i >= 2) {
            ak_json f = {0};
            char hash[65], size[21], mode[21];
            {
                int parsed =
                    ak_json_parse(effect->record.data, effect->record.size, &f);
                if (parsed) {
                    ak_json_free(&j);
                    free(text);
                    return parsed == -2 ? APKG_NOMEM : APKG_INVALID;
                }
            }
            if (ak_equal(&f, ak_member(&f, 0, "type"), "file")) {
                if (ak_string(&f, ak_member(&f, 0, "sha256"), hash,
                              sizeof hash) ||
                    ak_string(&f, ak_member(&f, 0, "size"), size,
                              sizeof size) ||
                    ak_string(&f, ak_member(&f, 0, "mode"), mode,
                              sizeof mode) ||
                    append(text, cap, &used,
                           "  %s bytes, mode %s (decimal), SHA-256 %s\n", size,
                           mode, hash)) {
                    ak_json_free(&f);
                    goto limit;
                }
            }
            ak_json_free(&f);
        }
    }
    ak_json_free(&j);
    *out = text;
    return APKG_OK;
limit:
    ak_json_free(&j);
    free(text);
    return APKG_LIMIT;
}
void apkg_client_text_free(char *s) { free(s); }
/* The store directory of every context this process's client calls open,
 * unless a call names its own. Set once, before the calls it is meant for. */
static char client_store[AK_PATH];
apkg_status apkg_client_store(const char *directory) {
    if (directory && strlen(directory) >= sizeof client_store)
        return APKG_LIMIT;
    strcpy(client_store, directory ? directory : "");
    return APKG_OK;
}
static uint64_t client_memory;
apkg_status apkg_client_memory(uint64_t bytes) {
    if (bytes && (bytes < AK_MAX || bytes > SIZE_MAX))
        return APKG_LIMIT;
    client_memory = bytes;
    return APKG_OK;
}
void ak_client_store(apkg_open_options *options, const char *store) {
    if (!store || !*store)
        store = client_store;
    options->store = (apkg_text){*store ? store : NULL, strlen(store)};
    if (client_memory && !options->max_memory_bytes)
        options->max_memory_bytes = client_memory;
}
apkg_status apkg_client_install(const char *root, const char *dir,
                                apkg_confirm_fn confirm, void *user,
                                const apkg_observer *observer,
                                apkg_result **out, apkg_error **e) {
    return ak_client_install(root, dir, 0, NULL, confirm, user, observer, out,
                             e);
}
apkg_status ak_client_install(const char *root, const char *dir, int takeover,
                              const char *store, apkg_confirm_fn confirm,
                              void *user,
                              const apkg_observer *observer, apkg_result **out,
                              apkg_error **e) {
    apkg_open_options options = {0};
    apkg_ctx *c = NULL;
    apkg_snapshot *s = NULL;
    apkg_package *package = NULL;
    apkg_plan *plan = NULL;
    apkg_approval *approval = NULL;
    apkg_status code;
    char *presentation = NULL;
    if (e)
        *e = NULL;
    if (!out)
        return APKG_INVALID;
    *out = NULL;
    if (!root || !dir || !confirm || (takeover != 0 && takeover != 1))
        return APKG_INVALID;
    options.contract_version = APKG_CONTRACT_VERSION;
    options.struct_size = sizeof options;
    ak_client_store(&options, store);
    options.mode = APKG_WRITE;
    options.root.data = root;
    options.root.size = strlen(root);
    code = apkg_open(&options, &c, e);
    if (code)
        goto done;
    apkg_plan_system_takeover(c, takeover);
    code = apkg_snapshot_read(c, &s, e);
    if (code)
        goto done;
    code = ak_package_source(c, dir, observer, &package, e);
    if (code)
        goto done;
    code = apkg_plan_install(c, s, package, observer, &plan, e);
    if (code)
        goto done;
    code = apkg_plan_format(plan, &presentation);
    if (code)
        goto done;
    if (!confirm(user, plan, presentation)) {
        code = APKG_CANCELLED;
        goto done;
    }
    code = apkg_plan_approve(c, plan, &plan->view.plan_digest, &approval, e);
    if (code)
        goto done;
    code = apkg_execute(c, plan, approval, observer, out, e);
done:
    apkg_client_text_free(presentation);
    apkg_approval_free(approval);
    apkg_plan_free(plan);
    apkg_package_free(package);
    apkg_snapshot_free(s);
    apkg_close(c);
    return code;
}
