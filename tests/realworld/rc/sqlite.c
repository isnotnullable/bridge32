/*
 * SQLite: SQL over an in-memory database and over a file database with a
 * rollback journal (the Windows VFS: CreateFileW, LockFileEx, ReadFile at
 * offsets, FlushFileBuffers, DeleteFileW).
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#include "rc.h"
#include "sqlite3.h"

static int row_cb(void *u, int n, char **v, char **names)
{
    rc_out *o = (rc_out *)u;
    int i;
    (void)names;
    for (i = 0; i < n; i++) rc_printf(o, "%s%s", i ? "|" : "", v[i] ? v[i] : "NULL");
    rc_printf(o, "\n");
    return 0;
}

static void q(rc_out *o, sqlite3 *db, const char *sql)
{
    char *err = NULL;
    int rc = sqlite3_exec(db, sql, row_cb, o, &err);
    if (rc != SQLITE_OK) rc_printf(o, "error %d: %s\n", rc, err ? err : "?");
    sqlite3_free(err);
}

static void fill(sqlite3 *db, int n)
{
    sqlite3_stmt *st;
    unsigned s = 12345;
    int i;
    sqlite3_exec(db, "CREATE TABLE t(id INTEGER PRIMARY KEY, name TEXT, grp INTEGER, val REAL, blob BLOB)", 0, 0, 0);
    sqlite3_exec(db, "BEGIN", 0, 0, 0);
    sqlite3_prepare_v2(db, "INSERT INTO t(name, grp, val, blob) VALUES(?, ?, ?, ?)", -1, &st, NULL);
    for (i = 0; i < n; i++) {
        char name[32], blob[16];
        unsigned r = rc_rand(&s);
        int k;
        snprintf(name, sizeof name, "item-%05u-%c", r % 100000u, 'a' + (int)(r % 26));
        for (k = 0; k < 16; k++) blob[k] = (char)rc_rand(&s);
        sqlite3_bind_text(st, 1, name, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(st, 2, (int)(r % 97));
        sqlite3_bind_double(st, 3, (double)(r % 100000u) / 7.0);
        sqlite3_bind_blob(st, 4, blob, 1 + (int)(r % 16), SQLITE_TRANSIENT);
        sqlite3_step(st);
        sqlite3_reset(st);
    }
    sqlite3_finalize(st);
    sqlite3_exec(db, "COMMIT", 0, 0, 0);
}

static void queries(rc_out *o, sqlite3 *db)
{
    q(o, db, "SELECT count(*), sum(grp), printf('%.6f', avg(val)), min(name), max(name) FROM t");
    q(o, db, "SELECT grp, count(*), printf('%.4f', sum(val)), hex(min(blob)) FROM t GROUP BY grp ORDER BY grp LIMIT 12");
    q(o, db, "SELECT name, printf('%.3f', val) FROM t WHERE name LIKE 'item-0%' ORDER BY val DESC LIMIT 8");
    q(o, db, "SELECT grp, name, rank() OVER (PARTITION BY grp ORDER BY val) AS r FROM t WHERE grp < 3 ORDER BY grp, r LIMIT 15");
    q(o, db, "WITH RECURSIVE c(x) AS (SELECT 1 UNION ALL SELECT x + 1 FROM c WHERE x < 20) "
             "SELECT group_concat(x * x, ','), total(x) FROM c");
    q(o, db, "SELECT a.grp, count(*) FROM t a JOIN t b ON a.grp = b.grp AND a.id < b.id AND b.id < a.id + 40 "
             "GROUP BY a.grp ORDER BY 2 DESC, 1 LIMIT 5");
}

static void features(rc_out *o, sqlite3 *db)
{
    q(o, db, "SELECT sqlite_version() IS NOT NULL, 7 / 2, 7.0 / 2, -7 % 3, 1 << 40, abs(-9223372036854775807)");
    q(o, db, "SELECT printf('%5.2f|%-6s|%x|%e|%g|%q', 3.14159, 'ab', 48879, 12345.678, 1e-5, 'it''s')");
    q(o, db, "SELECT upper('mixed Case'), lower('ÄBC'), length('héllo'), substr('abcdef', 2, 3), replace('aaa', 'a', 'bb')");
    q(o, db, "SELECT round(2.5), round(-2.5), round(1234.5678, 2), cast('12abc' AS INTEGER), cast(3.99 AS INTEGER)");
    q(o, db, "SELECT json_object('a', 1, 'b', json_array(1, 2.5, 'x', NULL)), json_extract('{\"p\":{\"q\":[10,20,30]}}', '$.p.q[1]')");
    q(o, db, "SELECT key, value FROM json_each('[3,1,4,1,5,9,2,6]') ORDER BY value, key");
    q(o, db, "SELECT date('2026-12-16', '+1 month', 'start of month'), strftime('%j %w', '2024-02-29'), julianday('2000-01-01')");
    q(o, db, "SELECT length(randomblob(16)), typeof(1), typeof(1.0), typeof('x'), typeof(x'00'), typeof(NULL)");
    q(o, db, "SELECT 1e308 * 10, -1e308 * 10, 0.1 + 0.2 = 0.3, 9007199254740993, 1.0e-320 > 0");
    q(o, db, "SELECT exp(1), ln(10), sqrt(2), pow(2, 0.5), sin(1), atan2(1, 2), floor(-2.5), ceil(-2.5)");
}

int RC_CALL rc_test(char *out, int cap)
{
    sqlite3 *db = NULL;
    RC_BEGIN(out, cap);
    rc_printf(o, "sqlite %s\n", sqlite3_libversion());

    /* in memory */
    if (sqlite3_open(":memory:", &db) != SQLITE_OK) { rc_printf(o, "open failed\n"); RC_END(); }
    features(o, db);
    fill(db, 3000);
    queries(o, db);
    q(o, db, "CREATE INDEX ti ON t(grp, val)");
    q(o, db, "SELECT grp, printf('%.5f', val) FROM t WHERE grp = 42 ORDER BY val LIMIT 6");
    q(o, db, "SAVEPOINT s1; DELETE FROM t WHERE grp > 10; SELECT count(*) FROM t; ROLLBACK TO s1; RELEASE s1; SELECT count(*) FROM t");
    q(o, db, "SELECT * FROM nope");
    q(o, db, "INSERT INTO t(id) VALUES(1)");
    q(o, db, "SELECT count(*) FROM pragma_integrity_check WHERE integrity_check = 'ok'");
    sqlite3_close(db);

    /* a file, through the Windows VFS */
    remove("rc_sqlite.db");
    if (sqlite3_open("rc_sqlite.db", &db) != SQLITE_OK) { rc_printf(o, "file open failed: %s\n", sqlite3_errmsg(db)); RC_END(); }
    q(o, db, "PRAGMA journal_mode");
    q(o, db, "PRAGMA page_size = 1024");
    fill(db, 2000);
    q(o, db, "BEGIN; UPDATE t SET val = val * 2 WHERE grp % 2 = 0; ROLLBACK");
    q(o, db, "BEGIN; DELETE FROM t WHERE grp % 3 = 0; COMMIT");
    queries(o, db);
    sqlite3_close(db);
    if (sqlite3_open_v2("rc_sqlite.db", &db, SQLITE_OPEN_READONLY, NULL) == SQLITE_OK) {
        q(o, db, "SELECT count(*), sum(grp), printf('%.6f', total(val)) FROM t");
        q(o, db, "PRAGMA integrity_check");
        q(o, db, "PRAGMA page_count");
        q(o, db, "DELETE FROM t");
    } else rc_printf(o, "reopen failed\n");
    sqlite3_close(db);
    rc_printf(o, "removed %d\n", remove("rc_sqlite.db") == 0);
    RC_END();
}

int RC_CALL rc_bench_count(void) { return 1; }
const char *RC_CALL rc_bench_name(int i) { (void)i; return "SQLite (insert, index, query)"; }

static int sum_cb(void *u, int n, char **v, char **names)
{
    unsigned *h = (unsigned *)u;
    int i;
    (void)names;
    for (i = 0; i < n; i++) if (v[i]) *h = (*h ^ (unsigned)rc_hash(v[i], strlen(v[i]))) * 16777619u;
    return 0;
}

unsigned RC_CALL rc_bench(int i, int quick)
{
    sqlite3 *db = NULL;
    unsigned h = 2166136261u;
    (void)i;
    sqlite3_open(":memory:", &db);
    fill(db, quick ? 4000 : 40000);
    sqlite3_exec(db, "CREATE INDEX ti ON t(grp, val); CREATE INDEX tn ON t(name)", 0, 0, 0);
    sqlite3_exec(db, "SELECT grp, count(*), sum(val), max(name) FROM t GROUP BY grp", sum_cb, &h, 0);
    sqlite3_exec(db, "SELECT count(*) FROM t a JOIN t b ON a.name = b.name AND a.id <> b.id", sum_cb, &h, 0);
    sqlite3_exec(db, "SELECT name FROM t WHERE grp BETWEEN 10 AND 20 ORDER BY val LIMIT 50", sum_cb, &h, 0);
    sqlite3_exec(db, "UPDATE t SET val = val + 1 WHERE grp % 5 = 0; DELETE FROM t WHERE grp % 7 = 0", 0, 0, 0);
    sqlite3_exec(db, "SELECT count(*), printf('%.3f', total(val)) FROM t", sum_cb, &h, 0);
    sqlite3_close(db);
    return h;
}
