#ifndef EDC_STATE_MIGRATE_H
#define EDC_STATE_MIGRATE_H

/* Upgrading a workspace database in place, one version at a time, never asking the user to delete
 * a file. The invariants, in the order they must hold:
 *
 *  1. BACK UP FIRST, AND PROVE THE BACKUP OPENS: nothing touches the live database until the copy
 *     passes `PRAGMA quick_check` -- a copy that cannot be read is a file, not a backup.
 *  2. ONE TRANSACTION PER STEP, WITH THE VERSION STAMP INSIDE IT, so a crash leaves the database
 *     at a complete version and never half-migrated.
 *  3. FAILURES KEEP THE ORIGINAL: a rolled-back step leaves the file exactly as it was and the
 *     error names the backup. A migration diagnostic never says "remove".
 *  4. DOWNGRADES ARE REFUSED, NOT ATTEMPTED.
 *
 * Steps live in a registry rather than a switch, so a test can extend the chain with a synthetic
 * step and exercise every branch (backup, atomicity, idempotence, refusal). */

#include <stdbool.h>
#include <stddef.h>

struct sqlite3;

struct edc_migration
{
    int from; /* the version this step upgrades FROM */
    bool (*step)(struct sqlite3 *db, char *err, size_t err_cap);
    /* Optional post-condition, run inside the step's transaction: a step that "succeeded" but left
     * the schema wrong must roll back rather than stamp the version. */
    bool (*verify)(struct sqlite3 *db, char *err, size_t err_cap);
};

const struct edc_migration *edc_migrations(void);

const struct edc_migration *edc_migration_find(int from);

int edc_migration_lowest_version(void);

bool edc_migrate_run(struct sqlite3 *db, const char *db_path, int from, char *err,
                     size_t err_cap);

bool edc_migrate_run_with(struct sqlite3 *db, const char *db_path, int from,
                          const struct edc_migration *registry, int target, char *err,
                          size_t err_cap);

#endif
