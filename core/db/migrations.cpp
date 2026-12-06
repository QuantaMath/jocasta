#include "db/migrations.h"

#include <sqlite3.h>

namespace jocasta {
namespace {

const char* kInitialSchema = R"SQL(
CREATE TABLE schema_version (
  version INTEGER NOT NULL
);

CREATE TABLE documents (
  id           INTEGER PRIMARY KEY,
  sha256       TEXT NOT NULL UNIQUE,
  title        TEXT NOT NULL,
  orig_name    TEXT NOT NULL,
  rel_path     TEXT NOT NULL,
  mime         TEXT NOT NULL,
  size_bytes   INTEGER NOT NULL,
  page_count   INTEGER,
  width        INTEGER,
  height       INTEGER,
  category_id  INTEGER REFERENCES categories(id) ON DELETE SET NULL,
  doc_date     TEXT,
  added_at     TEXT NOT NULL,
  modified_at  TEXT NOT NULL,
  status       TEXT NOT NULL DEFAULT 'active',
  trashed_at   TEXT,
  created_by   INTEGER REFERENCES users(id),
  notes        TEXT,
  extra_json   TEXT
);
CREATE INDEX idx_doc_cat     ON documents(category_id, status);
CREATE INDEX idx_doc_added   ON documents(added_at);
CREATE INDEX idx_doc_docdate ON documents(doc_date);
CREATE INDEX idx_doc_mime    ON documents(mime);
CREATE INDEX idx_doc_status  ON documents(status);

CREATE TABLE doc_text (
  document_id INTEGER PRIMARY KEY REFERENCES documents(id) ON DELETE CASCADE,
  body TEXT NOT NULL,
  has_text_layer INTEGER NOT NULL
);

CREATE TABLE categories (
  id INTEGER PRIMARY KEY,
  parent_id INTEGER REFERENCES categories(id) ON DELETE CASCADE,
  name TEXT NOT NULL COLLATE NOCASE,
  sort_order INTEGER DEFAULT 0,
  UNIQUE(parent_id, name)
);

CREATE TABLE tags (
  id INTEGER PRIMARY KEY,
  name TEXT NOT NULL UNIQUE COLLATE NOCASE,
  color INTEGER
);

CREATE TABLE document_tags (
  document_id INTEGER REFERENCES documents(id) ON DELETE CASCADE,
  tag_id      INTEGER REFERENCES tags(id) ON DELETE CASCADE,
  PRIMARY KEY (document_id, tag_id)
);
CREATE INDEX idx_dt_tag ON document_tags(tag_id, document_id);

CREATE TABLE rules (
  id INTEGER PRIMARY KEY,
  name TEXT NOT NULL,
  priority INTEGER DEFAULT 100,
  match_field TEXT NOT NULL,
  match_type  TEXT NOT NULL,
  pattern     TEXT NOT NULL,
  set_category_id INTEGER REFERENCES categories(id) ON DELETE SET NULL,
  add_tag_id      INTEGER REFERENCES tags(id) ON DELETE SET NULL,
  enabled INTEGER NOT NULL DEFAULT 1
);

CREATE TABLE jobs (
  id INTEGER PRIMARY KEY,
  kind TEXT NOT NULL,
  document_id INTEGER,
  payload TEXT,
  state TEXT NOT NULL,
  attempts INTEGER DEFAULT 0,
  error TEXT,
  created_at TEXT NOT NULL
);
CREATE INDEX idx_jobs_state ON jobs(state, id);

CREATE TABLE users (
  id INTEGER PRIMARY KEY,
  name TEXT UNIQUE NOT NULL,
  pw_hash TEXT,
  role TEXT NOT NULL DEFAULT 'admin'
);

CREATE TABLE audit_log (
  id INTEGER PRIMARY KEY,
  at TEXT NOT NULL,
  user_id INTEGER,
  action TEXT NOT NULL,
  document_id INTEGER,
  detail TEXT
);
CREATE INDEX idx_audit_at ON audit_log(at);

CREATE TABLE meta (
  key TEXT PRIMARY KEY,
  value TEXT NOT NULL
);

CREATE VIRTUAL TABLE doc_fts USING fts5(
  title, notes, body, tags,
  content='', contentless_delete=1,
  tokenize='unicode61 remove_diacritics 2');
CREATE VIRTUAL TABLE doc_tri USING fts5(
  name, content='', contentless_delete=1, tokenize='trigram');

CREATE TRIGGER documents_ad AFTER DELETE ON documents BEGIN
  DELETE FROM doc_fts WHERE rowid = old.id;
  DELETE FROM doc_tri WHERE rowid = old.id;
END;
)SQL";

const char* kTagIdentity = R"SQL(
CREATE TABLE tags_v2 (
  id INTEGER PRIMARY KEY,
  name TEXT NOT NULL,
  normalized_name TEXT,
  color INTEGER,
  created_at TEXT,
  updated_at TEXT
);
INSERT INTO tags_v2(id,name,normalized_name,color,created_at,updated_at)
  SELECT id,name,NULL,color,NULL,NULL FROM tags;
DROP TABLE tags;
ALTER TABLE tags_v2 RENAME TO tags;
CREATE UNIQUE INDEX idx_tags_normalized ON tags(normalized_name);
CREATE INDEX idx_tags_name ON tags(name);
)SQL";

const char* kEditColumns = R"SQL(
ALTER TABLE documents ADD COLUMN edit_revision INTEGER NOT NULL DEFAULT 0;
ALTER TABLE documents ADD COLUMN edit_recipe TEXT;
ALTER TABLE documents ADD COLUMN edit_sha256 TEXT;
ALTER TABLE documents ADD COLUMN edit_mime TEXT;
CREATE INDEX idx_doc_edit ON documents(edit_revision) WHERE edit_revision > 0;
)SQL";

const std::vector<Migration> kMigrations = {
    {1, kInitialSchema},
    {2, kTagIdentity},
    {3, kEditColumns},
};

}  // namespace

const std::vector<Migration>& migrations() { return kMigrations; }

int latest_schema_version() { return kMigrations.back().version; }

Status apply_migrations(sqlite3* db, int* out_version) {
    int current = 0;
    {
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(db, "SELECT MAX(version) FROM schema_version", -1, &stmt, nullptr) == SQLITE_OK) {
            if (sqlite3_step(stmt) == SQLITE_ROW && sqlite3_column_type(stmt, 0) != SQLITE_NULL)
                current = sqlite3_column_int(stmt, 0);
            sqlite3_finalize(stmt);
        }
    }
    if (out_version) *out_version = current;
    bool pending = false;
    for (const Migration& m : kMigrations)
        if (m.version > current) pending = true;
    if (!pending) return {};

    // Rebuilding a referenced table (the tag identity migration) needs FK
    // enforcement off, which SQLite only honors outside a transaction. Check
    // the whole database before turning it back on.
    sqlite3_exec(db, "PRAGMA foreign_keys=OFF", nullptr, nullptr, nullptr);
    auto restore_foreign_keys = [&]() {
        sqlite3_exec(db, "PRAGMA foreign_keys=ON", nullptr, nullptr, nullptr);
    };
    for (const Migration& m : kMigrations) {
        if (m.version <= current) continue;
        char* err = nullptr;
        if (sqlite3_exec(db, "BEGIN IMMEDIATE", nullptr, nullptr, &err) != SQLITE_OK) {
            std::string msg = err ? err : "begin failed";
            sqlite3_free(err);
            restore_foreign_keys();
            return Status::error(Error::database, "migration begin failed: " + msg);
        }
        if (sqlite3_exec(db, m.sql, nullptr, nullptr, &err) != SQLITE_OK) {
            std::string msg = err ? err : "migration failed";
            sqlite3_free(err);
            sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);
            restore_foreign_keys();
            return Status::error(Error::database, "migration " + std::to_string(m.version) + " failed: " + msg);
        }
        sqlite3_stmt* stmt = nullptr;
        std::string sql = "INSERT INTO schema_version(version) VALUES(" + std::to_string(m.version) + ")";
        if (sqlite3_prepare_v2(db, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK ||
            sqlite3_step(stmt) != SQLITE_DONE) {
            sqlite3_finalize(stmt);
            sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);
            restore_foreign_keys();
            return Status::error(Error::database, "could not record schema version");
        }
        sqlite3_finalize(stmt);
        if (sqlite3_exec(db, "COMMIT", nullptr, nullptr, &err) != SQLITE_OK) {
            std::string msg = err ? err : "commit failed";
            sqlite3_free(err);
            sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);
            restore_foreign_keys();
            return Status::error(Error::database, "migration commit failed: " + msg);
        }
        current = m.version;
        if (out_version) *out_version = current;
    }
    {
        sqlite3_stmt* check = nullptr;
        bool violated = false;
        if (sqlite3_prepare_v2(db, "PRAGMA foreign_key_check", -1, &check, nullptr) == SQLITE_OK &&
            sqlite3_step(check) == SQLITE_ROW)
            violated = true;
        sqlite3_finalize(check);
        restore_foreign_keys();
        if (violated) return Status::error(Error::database, "migration left a foreign key violation");
    }
    return {};
}

}  // namespace jocasta
