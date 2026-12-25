/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 John Knipper */
#ifndef APKG_CLIENT_H
#define APKG_CLIENT_H
#include "apkg.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Shared CLI/GUI presentation: all destinations, bytes, modes and hashes.
 * Caller owns *text and releases it with apkg_client_text_free. */
apkg_status apkg_plan_format(const apkg_plan *, char **text);
void apkg_client_text_free(char *);
apkg_status apkg_recent_format(const apkg_recent *, int json, char **,
    apkg_error **);
apkg_status apkg_news_format(const apkg_news *, int json, char **, apkg_error **);
/* Download one http:// or https:// URL to `output` (NULL: the URL's last
 * path segment; "-": standard output), like curl -fLo, with no root or trust
 * involved. The file takes its name only once complete and, with
 * expected_sha256 (64 lowercase hex digits), only when it matches. maximum 0
 * means 2 GiB - 1. A host uses the system's curl; AROS uses the built-in
 * client and its TLS. digest and size may be NULL. */
apkg_status apkg_client_fetch(const char *url, const char *output,
                              const char *expected_sha256, uint64_t maximum,
                              apkg_digest *digest, uint64_t *size,
                              apkg_error **);
/* Ask a project index which projects resemble `words`. `service` is a URL
 * template holding {searchTerms} once, as an OpenSearch description gives
 * it; the engine has none built in, and the words are sent to that address
 * only. No root or trust is involved and a row installs nothing: it names a
 * project and the page it lives on. The answer is JSON, an array of objects
 * or an object whose "items" is one; "full_name" or "name", "description",
 * "url", "platforms" and "score" (0 to 1) are read. Texts are one line of
 * printable ASCII; url is "" unless it is an http(s) address; score is 0 to
 * 100, or -1 when the index gave none. At most 50 rows are kept. */
typedef struct {
    const char *name, *description, *url, *platforms;
    int score;
} apkg_discovery_row;
typedef struct apkg_discovery apkg_discovery;
apkg_status apkg_client_discover(const char *service, const char *words,
                                 apkg_discovery **, apkg_error **);
size_t apkg_discovery_count(const apkg_discovery *);
/* Rows the index sent beyond those kept. */
size_t apkg_discovery_more(const apkg_discovery *);
const apkg_discovery_row *apkg_discovery_at(const apkg_discovery *, size_t);
apkg_status apkg_discovery_format(const apkg_discovery *, int json, char **,
                                  apkg_error **);
void apkg_discovery_free(apkg_discovery *);
/* The reader of authors' ZIP and LHA archives: unpack `archive` below the
 * existing drawer `directory`, every member at its path in the archive, and
 * return 0, or nonzero with a one-line reason in `why`. A channel may name
 * an author's archive instead of offering its PKG/1 archive; the engine
 * rebuilds the signed archive from it only when a reader is set.
 * Process-wide: set it once at start. NULL: none. */
typedef int (*apkg_unpack_fn)(const char *archive, const char *directory,
                              char why[160]);
apkg_status apkg_client_unpacker(apkg_unpack_fn);
/* Compare a source-install proposal across earlier commits in one batch.
 * Require the exact plan on the original snapshot. After a successful item,
 * require its predicted after digest as the next before digest, and the same
 * selection and effects as previewed. Approval still uses the full plan. */
typedef struct {
    apkg_digest before, after, selection;
} apkg_source_proposal;
apkg_status apkg_client_source_proposal(const apkg_plan *, apkg_source_proposal *);
typedef int (*apkg_confirm_fn)(void *, const apkg_plan *,
                               const char *presentation);
/* The store directory (apkg_open_options.store) of every context the client
 * calls of this process open from now on, unless a request names its own.
 * NULL or "" returns to the stores beside the root. Process-wide: set it
 * once at start, before the calls it is meant for. */
apkg_status apkg_client_store(const char *directory);
/* The working-memory budget (max_memory_bytes) of every context this
 * process's client calls open, unless a call sets its own; 0 restores the
 * default. At least 16 MiB. The largest record held at once (descriptor,
 * root state, plan) is an eighth of it, at most 16 MiB. */
apkg_status apkg_client_memory(uint64_t bytes);
/* Local signed folder (descriptor.json/signature.json) or PKG/1 archive.
 * Explicit archive imports may populate a sibling verified-object store.
 * No shell, no network and no implicit initialization/trust expansion. */
apkg_status apkg_client_install(const char *root, const char *package_dir,
                                apkg_confirm_fn, void *, const apkg_observer *,
                                apkg_result **, apkg_error **);
typedef enum {
    APKG_CLIENT_INSTALL = 0,
    APKG_CLIENT_REMOVE,
    APKG_CLIENT_REPAIR,
    APKG_CLIENT_UPGRADE,
    APKG_CLIENT_ROLLBACK,
    APKG_CLIENT_RESOLVE,
    APKG_CLIENT_RECOVER,
    APKG_CLIENT_CHANNEL,
    APKG_CLIENT_CHANNEL_ACCEPT,
    APKG_CLIENT_ADOPT,
    APKG_CLIENT_ADOPT_SET,
    APKG_CLIENT_POLICY, /* argument: a complete policy object file */
    APKG_CLIENT_ROLLBACK_LAST, /* argument: package name, or "-" for any */
    APKG_CLIENT_SOURCE_INSTALL /* request form only; argument: package name */
} apkg_client_action;
/* ADOPT: argument=artifact, pool=evidence file. ADOPT_SET: argument=canonical
 * adoption-set manifest. Both use the same exact confirmation and journal. */
apkg_status apkg_client_apply(apkg_client_action, const char *root,
                              const char *argument, const char *pool,
                              apkg_confirm_fn, void *, const apkg_observer *,
                              apkg_result **, apkg_error **);
/* The same client actions with their planning inputs spelled out. INSTALL,
 * UPGRADE, RESOLVE and REPAIR take argument/pool as apkg_client_apply does;
 * CHANNEL takes argument=endpoint and pool=selection; SOURCE_INSTALL takes
 * argument=package name. system_takeover is the planning input of
 * apkg_plan_system_takeover: a system package may then replace unowned files
 * that stand in its way, and the presented plan lists each of them. */
typedef struct {
    uint32_t contract_version; /* must be APKG_CONTRACT_VERSION */
    size_t struct_size;        /* must be sizeof(apkg_client_request) */
    apkg_client_action action;
    const char *root, *argument, *pool;
    int recommendations, system_takeover;
    const char *store; /* NULL: the client default, see apkg_client_store */
    apkg_confirm_fn confirm;
    void *user;
    const apkg_observer *observer;
} apkg_client_request;
apkg_status apkg_client_request_apply(const apkg_client_request *,
                                      apkg_result **, apkg_error **);
/* Unattended install or upgrade of one named package from one channel, a
 * local directory or an http(s) endpoint. identity is the channel id in
 * lowercase hex. policy is the pinned canonical trust policy: a ready root
 * must hold exactly these bytes or the call refuses with APKG_POLICY, and
 * nothing here grants a key. An absent root is initialized with the pinned
 * policy when target is given; without a target it refuses. An interrupted
 * transaction is recovered first. The newest trusted candidate of the name
 * is planned as apkg_client_source_install does for a one-source list; a
 * current package yields an UNCHANGED result. If recovery of a pending
 * system placement lacks objects, they are fetched again from the endpoint's
 * archive of that same build and recovery is finished. A NULL confirm approves each
 * plan as made, which is the unattended form; a confirm sees every plan,
 * initialization included. Budgets of zero select the context defaults. */
typedef struct {
    uint32_t contract_version; /* must be APKG_CONTRACT_VERSION */
    size_t struct_size;        /* must be sizeof(apkg_client_update) */
    const char *root, *endpoint, *identity, *name;
    apkg_bytes policy;
    const char *target; /* NULL: never initialize */
    int takeover, recommendations;
    /* When the installed build is already the newest: restore its missing
     * or damaged files, fetching its objects again if the store lost them. */
    int repair;
    uint64_t max_object_bytes, max_memory_bytes;
    const char *store; /* NULL: the client default, see apkg_client_store */
    apkg_confirm_fn confirm;
    void *user;
    const apkg_observer *observer;
} apkg_client_update;
apkg_status apkg_client_channel_update(const apkg_client_update *,
                                       apkg_result **, apkg_error **);
/* A verified local mirror of what the next update of one package needs, for
 * an updater that applies where there is no network. The channel at
 * `endpoint` (http(s) or a directory) is opened under the root's policy and
 * replay floor as apkg_client_channel_open does; the root is opened read-only
 * and nothing in it or beside it changes. The newest build of `name` that the
 * root's policy trusts and whose target is the root's is selected; several
 * authors, or builds without a defined order, refuse. `directory` then
 * becomes a file channel: the signed snapshot exactly as served
 * (snapshots/DIGEST/channel.json, channel.signature.json) and the selected
 * build's archive (archives/SHA.pkg), each written under a transfer name and
 * given its name only once whole, the archive only with the size and digest
 * the signed snapshot states. `current` is replaced last, in one step: an
 * interrupted mirror is the previous complete mirror, or none. A transfer
 * does not resume; an unfinished or damaged archive is fetched again whole.
 * Afterwards archives and snapshots the mirror no longer references are
 * removed. apkg_client_channel_update with `directory` as its endpoint then
 * installs or upgrades with no network at all. The observer sees FETCH
 * progress in bytes and may cancel. */
typedef struct {
    uint32_t contract_version; /* must be APKG_CONTRACT_VERSION */
    size_t struct_size;        /* must be sizeof(apkg_client_mirror) */
    const char *root, *endpoint, *identity, *name, *directory;
    const char *store; /* NULL: the client default; a mirror reads no object */
    const apkg_observer *observer;
} apkg_client_mirror;
typedef struct {
    apkg_digest snapshot, descriptor, archive;
    uint64_t sequence, revision, archive_bytes;
    char version[256];
    int newer;     /* newer than the build installed in the root, or none is
                      installed: an update is ready */
    int installed; /* exactly the installed build: nothing to do */
    int changed;   /* 0: the mirror already held this snapshot and archive */
} apkg_client_mirror_result;
apkg_status apkg_client_channel_mirror(const apkg_client_mirror *,
                                       apkg_client_mirror_result *,
                                       apkg_error **);
/* Distribution handoff for one signed system package. Both calls take the
 * same existing, dedicated work directory outside the managed root. Stage
 * fetches online. Boot is an unattended local operation for an independent
 * rescue environment, with the exact policy supplied by that environment.
 * Only APKG_OK from boot permits automatic startup. */
typedef struct {
    uint32_t contract_version;
    size_t struct_size;
    const char *root, *work, *identity, *name;
    const apkg_observer *observer;
} apkg_system_request;
typedef enum {
    APKG_SYSTEM_UNAVAILABLE, /* no reliable boot decision */
    APKG_SYSTEM_REFUSED,     /* refusal with a ready root */
    APKG_SYSTEM_PENDING,     /* root requires recovery */
    APKG_SYSTEM_STAGED,
    APKG_SYSTEM_CURRENT,
    APKG_SYSTEM_IDLE,
    APKG_SYSTEM_APPLIED,
    APKG_SYSTEM_RECOVERED
} apkg_system_outcome;
apkg_status apkg_client_system_stage(const apkg_system_request *, const char *endpoint,
                                      apkg_system_outcome *, apkg_error **);
apkg_status apkg_client_system_boot(const apkg_system_request *, apkg_bytes policy,
                                     apkg_system_outcome *, apkg_error **);

/* Endpoint-bound discovery and exact selection shared by CLI/PkgManager.
 * selection is CHANNEL-ID/SNAPSHOT-SHA256/DESCRIPTOR-SHA256, with lowercase hex identities.
 * Apply prepares selected archives, then approves one immutable package/floor
 * plan. No implicit initialization, trust expansion or post-confirm resolution. */
apkg_status apkg_client_channel_apply(const char *root, const char *endpoint,
    const char *selection, int recommendations, apkg_confirm_fn, void *,
    const apkg_observer *, apkg_result **, apkg_error **);
apkg_status apkg_client_channel_accept(const char *root,const char *endpoint,
    const char *identity,apkg_confirm_fn,void *,const apkg_observer *,apkg_result **,apkg_error **);
apkg_status apkg_client_channel_query(const char *root, const char *endpoint,
    const char *identity, uint64_t minimum_sequence, const apkg_observer *,
    char **, apkg_error **);
/* Typed read-only discovery for interactive clients. The returned channel
 * owns every view, independently of the temporary read context. Release with
 * apkg_channel_free. Browse with apkg_channel_get/entry_at; no archive transfer
 * or root mutation. Signature/trust/target facts remain separate.
 * Selection retains the observed snapshot identity: apply refuses a changed
 * head rather than silently choosing a replacement. Caller owns *selection
 * and releases it with apkg_client_text_free. */
apkg_status apkg_client_channel_open(const char *root, const char *endpoint,
    const char *identity, uint64_t minimum_sequence, const apkg_observer *,
    apkg_channel **, apkg_error **);
apkg_status apkg_client_channel_selection(const apkg_channel *, uint64_t index,
    char **selection, apkg_error **);
/* Consistent captured root/channel pair; both outputs are independently owned.
 * Read-only, cancellable discovery; no archives or implicit acceptance. */
apkg_status apkg_client_channel_refresh(const char *root, const char *endpoint,
    const char *identity, uint64_t minimum_sequence, const apkg_observer *,
    apkg_snapshot **, apkg_channel **, apkg_error **);
apkg_status apkg_client_channel_updates(const char *root, const char *endpoint,
    const char *identity, uint64_t minimum_sequence, const apkg_observer *,
    char **, apkg_error **);
/* Read-only live system observations using the install probes. Missing
 * requirements are report facts, not a query error. No plan/archive/root writes.
 * The package form uses its already validated immutable handle. The channel
 * form selects the newest trusted current-target build by exact name; authors,
 * incomparable versions and differing equal builds refuse as ambiguous.
 * Returned text is owned by the caller (apkg_client_text_free). */
apkg_status apkg_package_requirements(const apkg_package *, char **, apkg_error **);
apkg_status apkg_channel_requirements(apkg_ctx *, const apkg_channel *,
    const char *name, char **, apkg_error **);
apkg_status apkg_client_requirements(const char *root, const char *endpoint,
    const char *identity, const char *name, char **, apkg_error **);
/* Explicit per-source profile, separate from root trust/installed state.
 * Views borrow their config owner. Reading settings validates framing only;
 * open revalidates the copied signed observation against the current root.
 * Outputs own independent handles. Offline channels convey no transfer origin.
 * save(NULL channel) saves settings only and clears any previous observation.
 * Profiles are private atomic-file replacements; concurrent saves are last-wins.
 * No automatic locations, network fallback or trust grants. */
typedef struct apkg_source_config apkg_source_config;
/* Decode one descriptive field from a presentation object, without granting
 * signature/trust/review facts. NULL/zero-size or an absent field is NOT_FOUND;
 * a recorded empty string is OK. Output is owned; free with client_text_free.
 * Known fields: summary, category, license, repository. No I/O. */
apkg_status apkg_presentation_field(apkg_bytes, const char *field, char **,
                                   apkg_error **);
typedef struct {
    apkg_text endpoint;
    apkg_id id;
    apkg_bytes observation, signature;
    apkg_bytes previous_observation, previous_signature;
} apkg_source_config_view;
apkg_status apkg_source_config_save(const char *path, const char *endpoint,
    const apkg_id *, const apkg_channel *, apkg_error **);
/* Store an explicit pair without advancing it. Raw previous bytes are cached
 * evidence, not trusted facts until channel_news authenticates them. */
apkg_status apkg_source_config_save_pair(const char *, const char *,
    const apkg_id *, const apkg_channel *, apkg_bytes, apkg_bytes, apkg_error **);
/* Explicit refresh: authenticate comparison with the prior cached observation,
 * then atomically save the new pair. Captured output owns the written frame;
 * concurrent writes remain last-wins and do not alter this captured result. */
apkg_status apkg_source_config_refresh(const char *, const char *, const apkg_id *,
    const apkg_snapshot *, const apkg_channel *, apkg_source_config **, apkg_error **);
apkg_status apkg_source_config_read(const char *path, apkg_source_config **,
    apkg_error **);
const apkg_source_config_view *apkg_source_config_get(const apkg_source_config *);
void apkg_source_config_free(apkg_source_config *);
apkg_status apkg_source_config_open(const apkg_source_config *, const char *root,
    apkg_snapshot **, apkg_channel **, apkg_error **);
const char *apkg_outdated_fields(void);
/* Accepts a library view or its unchanged owned deep copy. Unknown readiness
 * and freshness remain explicit. Ambiguous unqualified package lists refuse.
 * Text is owned; release with apkg_client_text_free. */
apkg_status apkg_update_summary_format(const apkg_update_summary_view *,
    const char *field, char **, apkg_error **);
apkg_status apkg_client_outdated(const char *root, const char *endpoint,
    const char *identity, const char *field, const apkg_observer *, char **,
    apkg_error **);
apkg_status apkg_client_folder(const char *, const char *, char **,
                               apkg_error **);
apkg_status apkg_client_run(const char *, const char *, apkg_error **);
apkg_status apkg_client_query(const char *root, const char *match, char **,
                              apkg_error **);
/* Exact installed name, read-only inspection. NULL/empty field emits all
 * fields as name/value lines; a field emits its value only. Unperformed
 * checks remain unknown/not-checked. Free text with apkg_client_text_free. */
const char *apkg_info_fields(void);
apkg_status apkg_inspection_format(const apkg_inspection *, const char *field,
    char **, apkg_error **);
apkg_status apkg_client_info(const char *root, const char *name,
    const char *field, char **, apkg_error **);
/* Same advertised info fields, with available and unknown installed/root
 * facts for a channel row. Owned text; metadata does not authorize installation. */
apkg_status apkg_channel_info(const apkg_channel *, uint64_t entry,
    const char *field, char **text, apkg_error **);
apkg_status apkg_channel_attestations_format(const apkg_channel *, uint64_t entry,
    char **, apkg_error **);
apkg_status apkg_attestation_format(const apkg_attestation *, char **, apkg_error **);
/* Read-only folder: descriptor.json, signature.json, attestation.json and
 * attestation.signature.json. No network/evidence fetch or implicit policy. */
apkg_status apkg_client_attestation(const char *root, const char *folder,
    char **, apkg_error **);
/* Self-update of the client from a channel, for a client installed as a
 * managed package of `root`. `executable` is the running client's path; it
 * must be a file of an installed package with its recorded bytes. The newest
 * trusted candidate of the same authority/name/target that carries the file at
 * the same path is applied through apkg_client_channel_apply, so the shared
 * plan, confirmation, journal and recovery apply. check_only reports without
 * planning. *report (owned, apkg_client_text_free) says what was found and that
 * a restart is required. Recorded copies and an unsettled legacy arospkg
 * self-update refuse. */
apkg_status apkg_client_self_update(const char *root, const char *endpoint,
    const char *identity, const char *executable, int check_only,
    apkg_confirm_fn, void *, const apkg_observer *, char **report,
    apkg_result **, apkg_error **);
/* The root's ordered source list. add opens and verifies the channel under the
 * current policy first; neither add nor remove grants or withdraws a key.
 * install reads every listed source in order and installs or upgrades `name`:
 * the newest trusted candidate wins, an equal version goes to the earlier
 * source, dependencies are pooled across the list, and an unreadable source,
 * two authors for one name or incomparable candidates refuse. A current
 * package yields an UNCHANGED result. list text: ORDER<TAB>NAME<TAB>ID<TAB>
 * ENDPOINT lines (apkg_client_text_free), followed by the columns of
 * apkg_client_source_list_format below. install reads enabled sources only;
 * a source that cannot be read but has a kept verified index takes part with
 * that index, and a choice that needs its archives refuses and names it. It
 * never installs a system package (kind "system") from the list, nor one
 * signed by another authority than the installed package's. */
apkg_status apkg_client_source_add(const char *root, const char *name,
    const char *endpoint, const char *identity, apkg_confirm_fn, void *,
    const apkg_observer *, apkg_result **, apkg_error **);
apkg_status apkg_client_source_remove(const char *root, const char *name,
    apkg_confirm_fn, void *, const apkg_observer *, apkg_result **,
    apkg_error **);
apkg_status apkg_client_source_list(const char *root, char **text,
                                    apkg_error **);
apkg_status apkg_client_source_install(const char *root, const char *name,
    int recommendations, apkg_confirm_fn, void *, const apkg_observer *,
    apkg_result **, apkg_error **);
/* Software Sources: local settings and verified indexes of the root's source
 * list, kept beside the root in ROOT.apkg-sources (docs/fusion/channels.md,
 * "Software Sources"). None of these calls grants a key or changes what the
 * root's policy permits. Every `json` argument selects the output form: 0
 * gives tab-separated text lines, 1 one canonical JSON object (sorted keys,
 * numbers as strings, no whitespace, no trailing newline), which the
 * engine's own strict reader parses. Text is owned by the caller and
 * released with apkg_client_text_free.
 *
 * enable: keep a listed source but leave it out of refresh, search and
 * install (enabled 0), or take it back in (1). Local and immediate; no plan.
 *
 * list_format: every listed source in order with its local state. Text:
 * ORDER NAME CHANNEL-ID ENDPOINT STATE INDEX FETCHED PUBLISHED SEQUENCE,
 * tab-separated; STATE is enabled or disabled, INDEX none or kept, FETCHED an
 * UTC time (YYYY-MM-DDTHH:MM:SSZ) or -, PUBLISHED the snapshot's publisher
 * day or -, SEQUENCE the kept snapshot's sequence or -. JSON:
 * {"sources":[{"age_seconds","channel","enabled","endpoint","fetched",
 * "index","name","order","published","sequence"}],"system":S}, S as
 * system_source_get gives it or null; unknown facts are null. Reads no
 * network.
 *
 * refresh: fetch and verify the index of one source (name) or of every
 * enabled source (name NULL) and keep each verified snapshot. A snapshot
 * older than the kept one, or at its sequence with other content, is
 * refused and the kept one stays; an unreachable source keeps its last
 * verified index. One line or object per source: NAME RESULT FETCHED
 * PUBLISHED SEQUENCE DETAIL, RESULT one of updated, unchanged, offline,
 * refused or none (no usable index). *report is set whenever the root could
 * be read; the status is APKG_OK when every refreshed source has a usable
 * index, else the status of the first one without. JSON: {"sources":
 * [{"age_seconds","detail","fetched","name","published","result",
 * "sequence"}]}.
 *
 * search: one result list over the kept indexes of all enabled sources,
 * matching `text` case-insensitively in package names and summaries (empty
 * text: everything). One row per package name: the candidate install would
 * choose (newest trusted build for the root's target, an equal version from
 * the earlier source), its source, the other sources that offer the name,
 * and a state: install, upgrade, current, older, other-authority, conflict,
 * system or unavailable. Text: NAME VERSION SOURCE STATE ALSO SUMMARY, ALSO
 * a comma-separated SOURCE=VERSION list or -. JSON: {"results":[{"also":
 * [{"revision","source","version"}],"authority","name","revision","source",
 * "state","summary","version"}],"sources":[as list_format]}. Reads no
 * network.
 *
 * import: add the sources of a distribution file that the root does not list
 * yet, in file order after the existing ones, through one source-list plan
 * (confirmed as source_add is), then keep each new one's verified index. The
 * file is {"sources":[{"name","endpoint","channel","enabled"}],"system":X}:
 * "enabled" (true or false, default true) applies only to newly added
 * sources, and the optional X ({"source"} or {"endpoint","channel"}, each
 * with an optional "package") only when the root has no system source yet.
 * Sources the root already lists identically are skipped; a listed name with
 * another endpoint or channel refuses. With nothing to add the result is
 * UNCHANGED and no plan is shown.
 *
 * system_source_set: the channel that supplies the system package for the
 * defaults of system-stage and system-boot. `source` names a listed source
 * (identity NULL; its endpoint and channel are copied, so later list changes
 * do not move it) or is an endpoint, with `identity` its channel id. package
 * NULL means aros-base. Application sources never supply a system package,
 * and this selection grants nothing: system permission comes only from the
 * root's policy. system_source_get: NAME ENDPOINT CHANNEL-ID PACKAGE (NAME -
 * for a bare endpoint) or JSON {"channel","endpoint","name","package"};
 * APKG_NOT_FOUND when none is selected. */
apkg_status apkg_client_source_enable(const char *root, const char *name,
                                      int enabled, apkg_error **);
apkg_status apkg_client_source_list_format(const char *root, int json,
                                           char **text, apkg_error **);
apkg_status apkg_client_source_refresh(const char *root, const char *name,
    int json, const apkg_observer *, char **report, apkg_error **);
apkg_status apkg_client_source_search(const char *root, const char *text,
    int json, char **result, apkg_error **);
/* details: what the kept indexes of the enabled sources say about one exact
 * package name, for a client's page of it; reads no network and changes
 * nothing. One canonical JSON object: {"name","offers":[{"app_first_added",
 * "archive_bytes","authority","category","chosen","first_added","license",
 * "repository","revision","signature","source","summary","system","target",
 * "target_matches","trust","version"}],"state"}, one offer per build in
 * source order; "chosen" marks the build search reports and "state" is its
 * search state. signature is valid, invalid, absent or unknown; trust is
 * accepted, rejected or unknown; absent text facts are null. APKG_NOT_FOUND
 * when no enabled source with a kept index offers the name. */
apkg_status apkg_client_source_details(const char *root, const char *name,
    char **result, apkg_error **);
apkg_status apkg_client_source_import(const char *root, const char *file,
    apkg_confirm_fn, void *, const apkg_observer *, apkg_result **,
    apkg_error **);
apkg_status apkg_client_system_source_set(const char *root,
    const char *source, const char *identity, const char *package,
    apkg_error **);
apkg_status apkg_client_system_source_get(const char *root, int json,
                                          char **text, apkg_error **);
/* Hash current declared paths against the installed signed descriptor.
 * Success means the diagnostic report completed; changed/missing/unknown are
 * report facts, never an implicit repair. Signature invalidity, unsupported
 * live nodes, interrupted roots and overflow refuse without partial text.
 * Read-only, streamed hashes; cancellation before/after inventory and between
 * comparisons. Return text with apkg_client_text_free. */
apkg_status apkg_client_verify(const char *root, const char *name,
    const apkg_observer *, char **report, apkg_error **);
/* The same check with its result as counts, for callers that decide on it
 * (apkg verify --strict, an installer). A status other than APKG_OK means
 * the check itself did not complete; the counts then are zero. Files of the
 * signed list are ok, changed or missing; a changed file declared as
 * configuration is counted as edited, not changed. Unknown files are in the
 * package's drawer but not in its list (an application's own data); a
 * system package has none, its neighbours are not its files. */
typedef struct {
    uint64_t ok, changed, edited, missing, unknown;
} apkg_verify_summary;
apkg_status apkg_client_verify_summary(const char *root, const char *name,
    const apkg_observer *, char **report, apkg_verify_summary *,
    apkg_error **);
/* Bundle inspection/launch requires no registration and mutates no root. */
apkg_status apkg_bundle_check(const char *folder, const char *target, char **,
                              apkg_error **);
apkg_status apkg_bundle_run(const char *folder, const char *target,
                            apkg_error **);
#ifdef __cplusplus
}
#endif
#endif
