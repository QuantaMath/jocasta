#include "db/repo.h"

#include <sqlite3.h>

#include <algorithm>
#include <charconv>
#include <cstring>
#include <filesystem>
#include <map>
#include <mutex>
#include <numeric>
#include <set>
#include <cstdio>
#include <sstream>
#include <system_error>

#include "db/migrations.h"
#include "platform.h"
#include "search/fold.h"
#include "text/tag_norm.h"

namespace jocasta {
namespace {

class Stmt {
public:
    Stmt() = default;
    Stmt(sqlite3* db, const std::string& sql) {
        if (sqlite3_prepare_v2(db, sql.c_str(), -1, &s_, nullptr) != SQLITE_OK) {
            error_ = sqlite3_errmsg(db);
            sqlite3_finalize(s_);
            s_ = nullptr;
        }
    }
    ~Stmt() { sqlite3_finalize(s_); }
    Stmt(const Stmt&) = delete;
    Stmt& operator=(const Stmt&) = delete;
    Stmt(Stmt&& other) noexcept : s_(other.s_), error_(std::move(other.error_)) { other.s_ = nullptr; }
    Stmt& operator=(Stmt&& other) noexcept {
        if (this != &other) {
            sqlite3_finalize(s_);
            s_ = other.s_;
            error_ = std::move(other.error_);
            other.s_ = nullptr;
        }
        return *this;
    }
    sqlite3_stmt* get() const { return s_; }
    explicit operator bool() const { return s_ != nullptr; }
    const std::string& error() const { return error_; }

    void text(int i, std::string_view v) {
        sqlite3_bind_text(s_, i, v.data(), static_cast<int>(v.size()), SQLITE_TRANSIENT);
    }
    void integer(int i, int64_t v) { sqlite3_bind_int64(s_, i, v); }
    void null(int i) { sqlite3_bind_null(s_, i); }
    void opt_int(int i, const std::optional<int64_t>& v) {
        if (v) sqlite3_bind_int64(s_, i, *v);
        else sqlite3_bind_null(s_, i);
    }
    int step() { return sqlite3_step(s_); }
    void reset() { sqlite3_reset(s_); sqlite3_clear_bindings(s_); }

private:
    sqlite3_stmt* s_ = nullptr;
    std::string error_;
};

std::string col_text(sqlite3_stmt* s, int i) {
    const unsigned char* p = sqlite3_column_text(s, i);
    int n = sqlite3_column_bytes(s, i);
    return p ? std::string(reinterpret_cast<const char*>(p), static_cast<size_t>(n)) : std::string();
}

// Rows are untrusted: reject traversal, absolute paths, backslashes and
// control bytes before a stored path reaches any filesystem caller.
bool is_safe_rel_path(std::string_view rel) {
    if (rel.empty() || rel.front() == '/' || rel.find('\\') != std::string_view::npos) return false;
    for (char c : rel) {
        unsigned char u = static_cast<unsigned char>(c);
        if (u < 0x20 || u == 0x7f) return false;
    }
    size_t start = 0;
    while (start <= rel.size()) {
        size_t slash = rel.find('/', start);
        if (slash == std::string_view::npos) slash = rel.size();
        std::string_view part = rel.substr(start, slash - start);
        if (part.empty() || part == "." || part == "..") return false;
        start = slash + 1;
    }
    return true;
}

Status sqlite_status(sqlite3* db, std::string_view what) {
    return Status::error(Error::database, std::string(what) + ": " + sqlite3_errmsg(db));
}

std::string escape_sql_string(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 2);
    for (char c : s) {
        if (c == '\'') out += "''";
        else out.push_back(c);
    }
    return out;
}

// Canonical YYYY-MM-DD for a valid calendar date; a trailing time part is
// ignored. Empty or unrecognized text has no document date.
std::optional<std::string> normalize_doc_date(std::string_view raw) {
    std::string s = trim(raw);
    if (s.empty()) return std::nullopt;
    int year = 0, month = 0, day = 0, used = 0;
    if (std::sscanf(s.c_str(), "%4d-%2d-%2d%n", &year, &month, &day, &used) != 3) return std::nullopt;
    if (used < 8) return std::nullopt;
    if (static_cast<size_t>(used) < s.size() && s[static_cast<size_t>(used)] != 'T' &&
        s[static_cast<size_t>(used)] != ' ')
        return std::nullopt;
    static const int month_days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (year < 1 || month < 1 || month > 12 || day < 1) return std::nullopt;
    int limit = month_days[month - 1];
    if (month == 2 && (year % 4 == 0 && (year % 100 != 0 || year % 400 == 0))) limit = 29;
    if (day > limit) return std::nullopt;
    char buf[11];
    std::snprintf(buf, sizeof buf, "%04d-%02d-%02d", year, month, day);
    return std::string(buf);
}

struct Binding {
    enum class Kind { text, integer, real } kind = Kind::text;
    std::string s;
    int64_t i = 0;
    double d = 0;
};

void bind_all(sqlite3_stmt* stmt, const std::vector<Binding>& binds) {
    for (size_t k = 0; k < binds.size(); k++) {
        int i = static_cast<int>(k) + 1;
        const Binding& b = binds[k];
        switch (b.kind) {
            case Binding::Kind::text:
                sqlite3_bind_text(stmt, i, b.s.data(), static_cast<int>(b.s.size()), SQLITE_TRANSIENT);
                break;
            case Binding::Kind::integer: sqlite3_bind_int64(stmt, i, b.i); break;
            case Binding::Kind::real: sqlite3_bind_double(stmt, i, b.d); break;
        }
    }
}

Binding bt(std::string s) { Binding b; b.kind = Binding::Kind::text; b.s = std::move(s); return b; }
Binding bi(int64_t v) { Binding b; b.kind = Binding::Kind::integer; b.i = v; return b; }

// Filters shared by FTS search and the trigram name lookup. The caller supplies
// the FROM clause, so every condition references the document alias d.
void append_search_filters(const ParsedQuery& q, std::string& where, std::vector<Binding>& filters) {
    int sub = 0;
    auto add_placeholders = [](std::string& out, size_t count) {
        for (size_t i = 0; i < count; ++i) {
            if (i) out += ',';
            out += '?';
        }
    };
    auto add_category_filter = [&](std::string value, bool negated) {
        std::string alias = "cat" + std::to_string(++sub);
        where += negated ? " AND NOT EXISTS (WITH RECURSIVE " : " AND EXISTS (WITH RECURSIVE ";
        where += alias + "(id) AS ("
                 "SELECT id FROM categories WHERE name=? COLLATE NOCASE "
                 "UNION ALL SELECT c2.id FROM categories c2 JOIN " + alias + " ON c2.parent_id=" + alias + ".id) "
                 "SELECT 1 FROM " + alias + " WHERE " + alias + ".id=d.category_id)";
        filters.push_back(bt(std::move(value)));
    };
    for (const auto& name : q.categories) add_category_filter(name, false);
    for (const auto& name : q.excluded_categories) add_category_filter(name, true);
    if (!q.category_ids.empty()) {
        // Any selected category matches, and a category matches its descendants.
        std::string alias = "cat" + std::to_string(++sub);
        std::string marks;
        add_placeholders(marks, q.category_ids.size());
        where += " AND EXISTS (WITH RECURSIVE " + alias + "(id) AS ("
                 "SELECT id FROM categories WHERE id IN (" + marks + ") "
                 "UNION ALL SELECT c2.id FROM categories c2 JOIN " + alias + " ON c2.parent_id=" + alias + ".id) "
                 "SELECT 1 FROM " + alias + " WHERE " + alias + ".id=d.category_id)";
        for (int64_t id : q.category_ids) filters.push_back(bi(id));
    } else if (q.category_id) {
        std::string alias = "cat" + std::to_string(++sub);
        where += " AND EXISTS (WITH RECURSIVE " + alias + "(id) AS ("
                 "SELECT id FROM categories WHERE id=? "
                 "UNION ALL SELECT c2.id FROM categories c2 JOIN " + alias + " ON c2.parent_id=" + alias + ".id) "
                 "SELECT 1 FROM " + alias + " WHERE " + alias + ".id=d.category_id)";
        filters.push_back(bi(q.category_id));
    }
    for (const auto& tag : q.tags) {
        // A set membership test lets SQLite use idx_dt_tag; the correlated
        // EXISTS form scanned every document (67 ms vs 10 ms at 100k).
        std::string normalized = normalize_tag(tag);
        if (normalized.empty()) continue;
        where += " AND d.id IN (SELECT dt.document_id FROM document_tags dt JOIN tags t ON t.id=dt.tag_id "
                 "WHERE t.normalized_name=?)";
        filters.push_back(bt(std::move(normalized)));
    }
    for (const auto& tag : q.excluded_tags) {
        std::string normalized = normalize_tag(tag);
        if (normalized.empty()) continue;
        where += " AND d.id NOT IN (SELECT dt.document_id FROM document_tags dt JOIN tags t ON t.id=dt.tag_id "
                 "WHERE t.normalized_name=?)";
        filters.push_back(bt(std::move(normalized)));
    }
    if (!q.tag_ids.empty()) {
        // Any selected tag matches; the whole facet is one membership test.
        std::string marks;
        add_placeholders(marks, q.tag_ids.size());
        where += " AND d.id IN (SELECT dt.document_id FROM document_tags dt WHERE dt.tag_id IN (" +
                 marks + "))";
        for (int64_t id : q.tag_ids) filters.push_back(bi(id));
    } else if (q.tag_id) {
        where += " AND EXISTS (SELECT 1 FROM document_tags dt WHERE dt.document_id=d.id AND dt.tag_id=?)";
        filters.push_back(bi(q.tag_id));
    }
    for (const auto& mime : q.mimes) {
        where += " AND d.mime LIKE ?";
        filters.push_back(bt(mime));
    }
    for (const auto& mime : q.excluded_mimes) {
        where += " AND d.mime NOT LIKE ?";
        filters.push_back(bt(mime));
    }
    // Written as an OR over the indexed columns so SQLite can use a
    // multi-index OR; COALESCE(NULLIF(...)) forced a full scan.
    auto add_date_filter = [&](const std::string& raw, bool after, bool negated) {
        const std::string bound = normalize_doc_date(raw).value_or(raw);
        where += negated ? " AND NOT " : " AND ";
        where += after
            ? "((d.doc_date IS NOT NULL AND d.doc_date<>'' AND d.doc_date >= ?)"
              " OR ((d.doc_date IS NULL OR d.doc_date='') AND d.added_at >= ?))"
            : "((d.doc_date IS NOT NULL AND d.doc_date<>'' AND d.doc_date < ?)"
              " OR ((d.doc_date IS NULL OR d.doc_date='') AND d.added_at < ?))";
        filters.push_back(bt(bound));
        filters.push_back(bt(bound));
    };
    if (q.before) add_date_filter(*q.before, false, false);
    if (q.excluded_before) add_date_filter(*q.excluded_before, false, true);
    if (q.after) add_date_filter(*q.after, true, false);
    if (q.excluded_after) add_date_filter(*q.excluded_after, true, true);

    auto add_size_filter = [&](const SizeConstraint& size, bool negated) {
        const char* op = "=";
        switch (size.op) {
            case SizeConstraint::Op::lt: op = "<"; break;
            case SizeConstraint::Op::lte: op = "<="; break;
            case SizeConstraint::Op::gt: op = ">"; break;
            case SizeConstraint::Op::gte: op = ">="; break;
            case SizeConstraint::Op::eq: op = "="; break;
        }
        if (negated) where += std::string(" AND NOT (d.size_bytes ") + op + " ?)";
        else where += std::string(" AND d.size_bytes ") + op + " ?";
        filters.push_back(bi(static_cast<int64_t>(size.bytes)));
    };
    if (q.size) add_size_filter(*q.size, false);
    if (q.excluded_size) add_size_filter(*q.excluded_size, true);
    if (q.inbox) {
        where += " AND d.category_id IS NULL AND NOT EXISTS "
                 "(SELECT 1 FROM document_tags dt WHERE dt.document_id=d.id)";
    }
}

// Builds a folded copy of text plus a map from every folded byte to the byte
// offset it came from in the original. Used for snippets on original text.
struct FoldedMap {
    std::string folded;
    std::vector<size_t> origin;
};

FoldedMap fold_with_map(std::string_view text) {
    FoldedMap out;
    out.folded.reserve(text.size());
    out.origin.reserve(text.size());
    size_t i = 0;
    while (i < text.size()) {
        uint32_t cp = 0;
        size_t n = utf8_decode(text, i, &cp);
        if (n == 0) break;
        std::string piece = fold(text.substr(i, n));
        out.folded += piece;
        for (size_t k = 0; k < piece.size(); k++) out.origin.push_back(i);
        i += n;
    }
    return out;
}

std::string make_snippet(std::string_view title, std::string_view body, const std::vector<std::string>& terms) {
    if (terms.empty()) {
        if (body.size() <= 180) return std::string(body);
        return std::string(body.substr(0, 180)) + "…";
    }
    FoldedMap ft = fold_with_map(title);
    for (const auto& term : terms) {
        size_t at = ft.folded.find(term);
        if (at != std::string::npos && !title.empty()) {
            return std::string(title);
        }
    }
    FoldedMap fb = fold_with_map(body);
    for (const auto& term : terms) {
        size_t at = fb.folded.find(term);
        if (at == std::string::npos) continue;
        size_t orig_at = at < fb.origin.size() ? fb.origin[at] : 0;
        size_t term_len = term.size();
        size_t folded_end = std::min(at + term_len, fb.folded.size());
        size_t orig_end = folded_end < fb.origin.size() ? fb.origin[folded_end] : body.size();
        size_t start = orig_at > 70 ? orig_at - 70 : 0;
        // Move to a UTF-8 boundary.
        while (start > 0 && start < body.size() && (static_cast<unsigned char>(body[start]) & 0xC0) == 0x80) start--;
        size_t end = std::min(body.size(), orig_end + 110);
        while (end < body.size() && (static_cast<unsigned char>(body[end]) & 0xC0) == 0x80) end--;
        std::string out;
        if (start > 0) out += "…";
        out.append(body.substr(start, orig_at - start));
        out += "[";
        out.append(body.substr(orig_at, orig_end - orig_at));
        out += "]";
        out.append(body.substr(orig_end, end - orig_end));
        if (end < body.size()) out += "…";
        for (char& c : out)
            if (c == '\n' || c == '\r' || c == '\t') c = ' ';
        return out;
    }
    std::string out(body.substr(0, std::min<size_t>(body.size(), 180)));
    for (char& c : out)
        if (c == '\n' || c == '\r' || c == '\t') c = ' ';
    if (body.size() > out.size()) out += "…";
    return out;
}

constexpr int kTotalCap = kSearchTotalCap;

constexpr const char* kDocumentColumns =
    "d.id, d.sha256, d.title, d.orig_name, d.rel_path, d.mime, d.size_bytes, "
    "COALESCE(d.page_count,0), COALESCE(d.width,0), COALESCE(d.height,0), "
    "d.category_id, COALESCE(d.doc_date,''), d.added_at, d.modified_at, d.status, "
    "COALESCE(d.trashed_at,''), COALESCE(d.notes,''), COALESCE(d.extra_json,''), "
    "COALESCE(d.edit_revision,0), COALESCE(d.edit_recipe,''), COALESCE(d.edit_sha256,''), "
    "COALESCE(d.edit_mime,'')";

Document read_document(sqlite3_stmt* s) {
    Document d;
    d.id = sqlite3_column_int64(s, 0);
    d.sha256 = col_text(s, 1);
    d.title = col_text(s, 2);
    d.orig_name = col_text(s, 3);
    d.rel_path = col_text(s, 4);
    if (!is_safe_rel_path(d.rel_path)) d.rel_path.clear();
    d.mime = col_text(s, 5);
    d.size_bytes = sqlite3_column_int64(s, 6);
    d.page_count = sqlite3_column_int(s, 7);
    d.width = sqlite3_column_int(s, 8);
    d.height = sqlite3_column_int(s, 9);
    if (sqlite3_column_type(s, 10) != SQLITE_NULL) d.category_id = sqlite3_column_int64(s, 10);
    d.doc_date = col_text(s, 11);
    d.added_at = col_text(s, 12);
    d.modified_at = col_text(s, 13);
    d.status = col_text(s, 14);
    d.trashed_at = col_text(s, 15);
    d.notes = col_text(s, 16);
    d.extra_json = col_text(s, 17);
    d.edit_revision = sqlite3_column_int64(s, 18);
    d.edit_recipe = col_text(s, 19);
    d.edit_sha256 = col_text(s, 20);
    d.edit_mime = col_text(s, 21);
    return d;
}

}  // namespace

class SqliteRepo final : public IDocumentRepo {
public:
    ~SqliteRepo() override { close(); }

    Status open(const std::filesystem::path& db_path) override {
        std::lock_guard lock(mu_);
        if (db_) return Status::error(Error::conflict, "repository already open");
        std::error_code ec;
        if (db_path.has_parent_path()) std::filesystem::create_directories(db_path.parent_path(), ec);
        sqlite3* db = nullptr;
        const std::string db_path_utf8 = path_to_utf8(db_path);
        int rc = sqlite3_open_v2(db_path_utf8.c_str(), &db,
                                 SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX, nullptr);
        if (rc != SQLITE_OK) {
            std::string msg = db ? sqlite3_errmsg(db) : "cannot open database";
            sqlite3_close(db);
            return Status::error(Error::database, msg);
        }
        db_ = db;
        sqlite3_busy_timeout(db_, 5000);
        exec("PRAGMA journal_mode=WAL");
        exec("PRAGMA synchronous=NORMAL");
        exec("PRAGMA foreign_keys=ON");
        exec("PRAGMA temp_store=MEMORY");

        int version = 0;
        Status st = apply_migrations(db_, &version);
        if (!st) return st;
        if (version > latest_schema_version()) {
            return Status::error(Error::unsupported,
                                 "library schema " + std::to_string(version) + " is newer than this application (" +
                                     std::to_string(latest_schema_version()) + ")");
        }
        version_ = version;

        path_ = db_path;
        if (auto st = backfill_tags_locked(); !st) return st;
        if (auto st = open_reader(); !st) return st;
        return open_search_reader();
    }

    void close() override {
        std::lock_guard lock(mu_);
        {
            std::scoped_lock slock(read_mu_, search_mu_);
            if (search_) { sqlite3_close(search_); search_ = nullptr; }
            if (read_) { sqlite3_close(read_); read_ = nullptr; }
        }
        if (db_) {
            sqlite3_exec(db_, "PRAGMA optimize", nullptr, nullptr, nullptr);
            sqlite3_close(db_);
            db_ = nullptr;
        }
    }

    int schema_version() override { return version_; }

    Result<int64_t> insert_document(const Document& doc, const DocText& text,
                                    const std::vector<std::string>& tags) override {
        std::lock_guard lock(mu_);
        if (!db_) return Status::error(Error::database, "database is not open");
        std::optional<std::string> doc_date = normalize_doc_date(doc.doc_date);
        if (!doc_date && !trim(doc.doc_date).empty())
            return Status::error(Error::invalid_argument, "document date must be YYYY-MM-DD");
        if (auto st = begin(); !st) return st;
        Stmt ins(db_,
                 "INSERT INTO documents(sha256,title,orig_name,rel_path,mime,size_bytes,page_count,width,height,"
                 "category_id,doc_date,added_at,modified_at,status,notes,extra_json) "
                 "VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)");
        if (!ins) return rollback(ins.error());
        ins.text(1, doc.sha256);
        ins.text(2, doc.title);
        ins.text(3, doc.orig_name);
        ins.text(4, doc.rel_path);
        ins.text(5, doc.mime);
        ins.integer(6, doc.size_bytes);
        ins.integer(7, doc.page_count);
        ins.integer(8, doc.width);
        ins.integer(9, doc.height);
        ins.opt_int(10, doc.category_id);
        if (doc_date) ins.text(11, *doc_date); else ins.null(11);
        ins.text(12, doc.added_at.empty() ? now_iso8601() : doc.added_at);
        ins.text(13, doc.modified_at.empty() ? now_iso8601() : doc.modified_at);
        ins.text(14, doc.status);
        ins.text(15, doc.notes);
        ins.text(16, doc.extra_json);
        if (ins.step() != SQLITE_DONE) return rollback(sqlite_errmsg());
        int64_t id = sqlite3_last_insert_rowid(db_);

        Stmt txt(db_, "INSERT INTO doc_text(document_id,body,has_text_layer) VALUES(?,?,?)");
        if (!txt) return rollback(txt.error());
        txt.integer(1, id);
        txt.text(2, text.body);
        txt.integer(3, text.has_text_layer ? 1 : 0);
        if (txt.step() != SQLITE_DONE) return rollback(sqlite_errmsg());

        for (const auto& name : tags) {
            if (normalize_tag(name).empty()) continue;
            int64_t tag_id = 0;
            if (auto st = ensure_tag_locked(name, tag_id); !st) return rollback(st.message);
            Stmt link(db_, "INSERT OR IGNORE INTO document_tags(document_id,tag_id) VALUES(?,?)");
            link.integer(1, id);
            link.integer(2, tag_id);
            if (link.step() != SQLITE_DONE) return rollback(sqlite_errmsg());
        }
        if (auto st = reindex_locked(id); !st) return rollback(st.message);
        if (auto st = commit(); !st) return st;
        return id;
    }

    Result<Document> get_document(int64_t id) override {
        std::lock_guard lock(read_mu_);
        if (!read_) return Status::error(Error::database, "database is not open");
        std::string sql = std::string("SELECT ") + kDocumentColumns + " FROM documents d WHERE d.id=?";
        Stmt st(read_, sql);
        if (!st) return Status::error(Error::database, st.error());
        st.integer(1, id);
        if (st.step() != SQLITE_ROW) return Status::error(Error::not_found, "document not found");
        Document d = read_document(st.get());
        Stmt tags(read_,
                  "SELECT t.name FROM tags t JOIN document_tags dt ON dt.tag_id=t.id WHERE dt.document_id=? ORDER BY t.name");
        tags.integer(1, id);
        while (tags.step() == SQLITE_ROW) d.tags.push_back(col_text(tags.get(), 0));
        return d;
    }

    Result<DocText> get_text(int64_t id) override {
        std::lock_guard lock(read_mu_);
        Stmt st(read_, "SELECT body,has_text_layer FROM doc_text WHERE document_id=?");
        if (!st) return Status::error(Error::database, st.error());
        st.integer(1, id);
        if (st.step() != SQLITE_ROW) return Status::error(Error::not_found, "no text for document");
        DocText t;
        t.document_id = id;
        t.body = col_text(st.get(), 0);
        t.has_text_layer = sqlite3_column_int(st.get(), 1) != 0;
        return t;
    }

    Result<int64_t> find_by_sha(std::string_view sha256) override {
        std::lock_guard lock(read_mu_);
        Stmt st(read_, "SELECT id FROM documents WHERE sha256=?");
        if (!st) return Status::error(Error::database, st.error());
        st.text(1, sha256);
        if (st.step() == SQLITE_ROW) return sqlite3_column_int64(st.get(), 0);
        return int64_t{0};
    }

    Status update_document(int64_t id, const DocPatch& patch) override {
        std::lock_guard lock(mu_);
        std::optional<std::string> doc_date;
        bool clear_doc_date = patch.clear_doc_date;
        if (patch.doc_date && !patch.clear_doc_date) {
            doc_date = normalize_doc_date(*patch.doc_date);
            if (!doc_date) {
                if (!trim(*patch.doc_date).empty())
                    return Status::error(Error::invalid_argument, "document date must be YYYY-MM-DD");
                clear_doc_date = true;
            }
        }
        if (auto st = begin(); !st) return st;
        std::string sql = "UPDATE documents SET modified_at=?";
        std::vector<Binding> binds;
        binds.push_back(bt(now_iso8601()));
        if (patch.title) { sql += ", title=?"; binds.push_back(bt(*patch.title)); }
        if (patch.notes) { sql += ", notes=?"; binds.push_back(bt(*patch.notes)); }
        if (clear_doc_date) sql += ", doc_date=NULL";
        else if (doc_date) { sql += ", doc_date=?"; binds.push_back(bt(*doc_date)); }
        if (patch.clear_category) sql += ", category_id=NULL";
        else if (patch.category_id) { sql += ", category_id=?"; binds.push_back(bi(*patch.category_id)); }
        sql += " WHERE id=?";
        binds.push_back(bi(id));
        Stmt st(db_, sql);
        if (!st) return rollback(st.error());
        bind_all(st.get(), binds);
        if (st.step() != SQLITE_DONE) return rollback(sqlite_errmsg());
        if (sqlite3_changes(db_) == 0) return rollback("document not found");
        if (auto s = reindex_locked(id); !s) return rollback(s.message);
        return commit();
    }

    Status set_tags(int64_t id, const std::vector<std::string>& names) override {
        std::lock_guard lock(mu_);
        if (auto st = begin(); !st) return st;
        Stmt del(db_, "DELETE FROM document_tags WHERE document_id=?");
        if (!del) return rollback(del.error());
        del.integer(1, id);
        if (del.step() != SQLITE_DONE) return rollback(sqlite_errmsg());
        for (const auto& name : names) {
            if (normalize_tag(name).empty()) continue;
            int64_t tag_id = 0;
            if (auto st = ensure_tag_locked(name, tag_id); !st) return rollback(st.message);
            Stmt link(db_, "INSERT OR IGNORE INTO document_tags(document_id,tag_id) VALUES(?,?)");
            link.integer(1, id);
            link.integer(2, tag_id);
            if (link.step() != SQLITE_DONE) return rollback(sqlite_errmsg());
        }
        if (auto st = reindex_locked(id); !st) return rollback(st.message);
        return commit();
    }

    Status get_tags(int64_t id, std::vector<std::string>& out) override {
        std::lock_guard lock(read_mu_);
        Stmt st(read_,
                "SELECT t.name FROM tags t JOIN document_tags dt ON dt.tag_id=t.id WHERE dt.document_id=? ORDER BY t.name");
        if (!st) return Status::error(Error::database, st.error());
        st.integer(1, id);
        while (st.step() == SQLITE_ROW) out.push_back(col_text(st.get(), 0));
        return {};
    }

    Status set_text(int64_t id, std::string_view body, bool has_text_layer) override {
        std::lock_guard lock(mu_);
        if (auto st = begin(); !st) return st;
        Stmt st(db_,
                "INSERT INTO doc_text(document_id,body,has_text_layer) VALUES(?,?,?) "
                "ON CONFLICT(document_id) DO UPDATE SET body=excluded.body, has_text_layer=excluded.has_text_layer");
        if (!st) return rollback(st.error());
        st.integer(1, id);
        st.text(2, body);
        st.integer(3, has_text_layer ? 1 : 0);
        if (st.step() != SQLITE_DONE) return rollback(sqlite_errmsg());
        if (auto s = reindex_locked(id); !s) return rollback(s.message);
        return commit();
    }

    Status set_page_count(int64_t id, int pages) override {
        std::lock_guard lock(mu_);
        Stmt st(db_, "UPDATE documents SET page_count=? WHERE id=?");
        st.integer(1, pages);
        st.integer(2, id);
        return st.step() == SQLITE_DONE ? Status{} : sqlite_status(db_, "set page count");
    }

    Status set_dimensions(int64_t id, int width, int height) override {
        std::lock_guard lock(mu_);
        Stmt st(db_, "UPDATE documents SET width=?, height=? WHERE id=?");
        st.integer(1, width);
        st.integer(2, height);
        st.integer(3, id);
        return st.step() == SQLITE_DONE ? Status{} : sqlite_status(db_, "set dimensions");
    }

    Status set_extra_json(int64_t id, std::string_view json) override {
        std::lock_guard lock(mu_);
        Stmt st(db_, "UPDATE documents SET extra_json=? WHERE id=?");
        st.text(1, json);
        st.integer(2, id);
        return st.step() == SQLITE_DONE ? Status{} : sqlite_status(db_, "set extra json");
    }

    Status set_edit(int64_t id, int64_t revision, std::string_view recipe, std::string_view sha256,
                    std::string_view mime) override {
        std::lock_guard lock(mu_);
        Stmt st(db_, "UPDATE documents SET edit_revision=?, edit_recipe=?, edit_sha256=?, edit_mime=?, "
                     "modified_at=? WHERE id=?");
        st.integer(1, revision);
        st.text(2, recipe);
        st.text(3, sha256);
        st.text(4, mime);
        st.text(5, now_iso8601());
        st.integer(6, id);
        return st.step() == SQLITE_DONE ? Status{} : sqlite_status(db_, "set edit");
    }

    Status clear_edit(int64_t id) override {
        std::lock_guard lock(mu_);
        Stmt st(db_, "UPDATE documents SET edit_revision=0, edit_recipe=NULL, edit_sha256=NULL, "
                     "edit_mime=NULL, modified_at=? WHERE id=?");
        st.text(1, now_iso8601());
        st.integer(2, id);
        return st.step() == SQLITE_DONE ? Status{} : sqlite_status(db_, "clear edit");
    }

    Status set_status(int64_t id, std::string_view status) override {
        std::lock_guard lock(mu_);
        Stmt st(db_, "UPDATE documents SET status=?, trashed_at=?, modified_at=? WHERE id=?");
        st.text(1, status);
        if (status == "trashed") st.text(2, now_iso8601());
        else st.null(2);
        st.text(3, now_iso8601());
        st.integer(4, id);
        return st.step() == SQLITE_DONE ? Status{} : sqlite_status(db_, "set status");
    }

    Status delete_document(int64_t id) override {
        std::lock_guard lock(mu_);
        Stmt st(db_, "DELETE FROM documents WHERE id=?");
        st.integer(1, id);
        if (st.step() != SQLITE_DONE) return sqlite_status(db_, "delete document");
        return {};
    }

    Status increment_duplicates_avoided() override {
        std::lock_guard lock(mu_);
        return exec_locked(
            "INSERT INTO meta(key,value) VALUES('duplicates_avoided','1') "
            "ON CONFLICT(key) DO UPDATE SET value=CAST(CAST(value AS INTEGER)+1 AS TEXT)");
    }

    Result<SearchPage> search(const ParsedQuery& q, int offset, int limit) override {
        // Search has its own warm connection: reusing the point-read reader
        // would stall metadata reads for the whole 45 ms query, and opening a
        // fresh connection per search costs more than the query itself.
        std::lock_guard lock(search_mu_);
        if (!search_) return Status::error(Error::database, "database is not open");
        return search_locked(q, offset, limit, search_);
    }

    Result<SearchPage> list(const ListSpec& spec) override {
        ParsedQuery q;
        q.sort = spec.sort;
        q.trash = spec.status == "trashed";
        q.inbox = spec.inbox_only;
        q.category_id = spec.category_id.value_or(0);
        q.tag_id = spec.tag_id.value_or(0);
        return search(q, spec.offset, spec.limit);
    }

    Result<SearchPage> name_fragment(std::string_view fragment, int limit) override {
        ParsedQuery q;
        q.name_fragment = std::string(fragment);
        auto page = name_fragment(q, 0, limit);
        if (page) {
            // The unfiltered form historically reported the returned rows.
            page->total = static_cast<int>(page->hits.size());
            page->total_capped = false;
        }
        return page;
    }

    Result<SearchPage> name_fragment(const ParsedQuery& q, int offset, int limit) override {
        std::lock_guard lock(search_mu_);
        if (!search_) return Status::error(Error::database, "database is not open");
        sqlite3* reader = search_;
        offset = std::max(0, offset);
        limit = std::clamp(limit, 1, 500);
        SearchPage page;
        page.offset = offset;
        page.limit = limit;
        page.query = q.raw;
        if (q.name_fragment.size() < 3) return page;

        std::string where = "WHERE d.status=? AND doc_tri MATCH ?";
        std::vector<Binding> filters;
        filters.push_back(bt(q.trash ? "trashed" : "active"));
        filters.push_back(bt(fts_quote(q.name_fragment)));
        append_search_filters(q, where, filters);
        // Trigram hits complement FTS. Skipping documents FTS already matches
        // keeps the merged total and later pages from double-counting them.
        if (!q.fts_expr.empty() && q.has_positive) {
            where += " AND NOT EXISTS (SELECT 1 FROM doc_fts WHERE doc_fts.rowid=d.id AND doc_fts MATCH ?)";
            filters.push_back(bt(q.fts_expr));
        }

        const std::string from = "FROM doc_tri JOIN documents d ON d.id=doc_tri.rowid "
                                 "LEFT JOIN categories c ON c.id=d.category_id " + where;

        std::string count_sql = "SELECT count(*) FROM (SELECT 1 " + from + " LIMIT " +
                                std::to_string(kTotalCap + 1) + ")";
        Stmt count(reader, count_sql);
        if (!count) return Status::error(Error::database, count.error());
        bind_all(count.get(), filters);
        int total = 0;
        if (count.step() == SQLITE_ROW) total = sqlite3_column_int(count.get(), 0);
        page.total_capped = total > kTotalCap;
        page.total = page.total_capped ? kTotalCap : total;

        std::string select =
            "SELECT d.id, d.title, d.mime, d.size_bytes, d.added_at, COALESCE(d.doc_date,''), "
            "COALESCE(c.name,''), "
            "COALESCE((SELECT group_concat(t.name, ', ') FROM document_tags dt JOIN tags t ON t.id=dt.tag_id "
            "WHERE dt.document_id=d.id),'') " + from + " ORDER BY d.id LIMIT ? OFFSET ?";
        Stmt st(reader, select);
        if (!st) return Status::error(Error::database, st.error());
        std::vector<Binding> binds = filters;
        binds.push_back(bi(limit));
        binds.push_back(bi(offset));
        bind_all(st.get(), binds);
        while (st.step() == SQLITE_ROW) {
            SearchHit h;
            h.id = sqlite3_column_int64(st.get(), 0);
            h.title = col_text(st.get(), 1);
            h.mime = col_text(st.get(), 2);
            h.size_bytes = sqlite3_column_int64(st.get(), 3);
            h.added_at = col_text(st.get(), 4);
            h.doc_date = col_text(st.get(), 5);
            h.category_name = col_text(st.get(), 6);
            h.tags_text = col_text(st.get(), 7);
            h.rank = 0;
            page.hits.push_back(std::move(h));
        }
        return page;
    }

    Result<std::vector<Category>> categories() override {
        std::lock_guard lock(read_mu_);
        Stmt st(read_,
                "SELECT c.id,c.parent_id,c.name,c.sort_order,"
                "(SELECT count(*) FROM documents d WHERE d.category_id=c.id AND d.status='active') "
                "FROM categories c ORDER BY c.sort_order, c.name COLLATE NOCASE");
        if (!st) return Status::error(Error::database, st.error());
        std::vector<Category> out;
        while (st.step() == SQLITE_ROW) {
            Category c;
            c.id = sqlite3_column_int64(st.get(), 0);
            if (sqlite3_column_type(st.get(), 1) != SQLITE_NULL) c.parent_id = sqlite3_column_int64(st.get(), 1);
            c.name = col_text(st.get(), 2);
            c.sort_order = sqlite3_column_int(st.get(), 3);
            c.document_count = sqlite3_column_int(st.get(), 4);
            out.push_back(std::move(c));
        }
        return out;
    }

    Result<int64_t> create_category(std::string_view name, std::optional<int64_t> parent) override {
        std::lock_guard lock(mu_);
        std::string clean = trim(name);
        if (clean.empty()) return Status::error(Error::invalid_argument, "category name is empty");
        if (is_reserved_category_name(clean))
            return Status::error(Error::invalid_argument, "category name is reserved");
        if (category_name_taken_locked(clean, parent, 0))
            return Status::error(Error::already_exists, "category already exists");
        Stmt st(db_, "INSERT INTO categories(parent_id,name) VALUES(?,?)");
        if (!st) return Status::error(Error::database, st.error());
        st.opt_int(1, parent);
        st.text(2, clean);
        if (st.step() != SQLITE_DONE) return sqlite_status(db_, "create category");
        return sqlite3_last_insert_rowid(db_);
    }

    Result<CategoryImpact> category_impact(int64_t id) override {
        std::lock_guard lock(read_mu_);
        CategoryImpact out;
        out.id = id;
        {
            Stmt cat(read_, "SELECT id,parent_id,name FROM categories WHERE id=?");
            cat.integer(1, id);
            if (cat.step() != SQLITE_ROW) return Status::error(Error::not_found, "category not found");
            if (sqlite3_column_type(cat.get(), 1) != SQLITE_NULL)
                out.parent_id = sqlite3_column_int64(cat.get(), 1);
            out.name = col_text(cat.get(), 2);
        }
        out.system = is_reserved_category_name(out.name);
        {
            Stmt docs(read_, "SELECT count(*) FROM documents WHERE category_id=?");
            docs.integer(1, id);
            if (docs.step() == SQLITE_ROW) out.document_count = sqlite3_column_int(docs.get(), 0);
        }
        {
            Stmt kids(read_, "SELECT count(*) FROM categories WHERE parent_id=?");
            kids.integer(1, id);
            if (kids.step() == SQLITE_ROW) out.child_count = sqlite3_column_int(kids.get(), 0);
        }
        if (out.parent_id) {
            Stmt dest(read_, "SELECT name FROM categories WHERE id=?");
            dest.integer(1, *out.parent_id);
            if (dest.step() == SQLITE_ROW) out.destination_name = col_text(dest.get(), 0);
        }
        return out;
    }

    Status rename_category(int64_t id, std::string_view name) override {
        std::lock_guard lock(mu_);
        std::string clean = trim(name);
        if (clean.empty()) return Status::error(Error::invalid_argument, "category name is empty");
        if (is_reserved_category_name(clean))
            return Status::error(Error::invalid_argument, "category name is reserved");
        std::optional<int64_t> parent;
        std::string current;
        {
            Stmt row(db_, "SELECT parent_id,name FROM categories WHERE id=?");
            row.integer(1, id);
            if (row.step() != SQLITE_ROW) return Status::error(Error::not_found, "category not found");
            if (sqlite3_column_type(row.get(), 0) != SQLITE_NULL)
                parent = sqlite3_column_int64(row.get(), 0);
            current = col_text(row.get(), 1);
        }
        if (is_reserved_category_name(current))
            return Status::error(Error::invalid_argument, "category name is reserved");
        if (category_name_taken_locked(clean, parent, id))
            return Status::error(Error::already_exists, "category already exists");
        Stmt st(db_, "UPDATE categories SET name=? WHERE id=?");
        st.text(1, clean);
        st.integer(2, id);
        return st.step() == SQLITE_DONE ? Status{} : sqlite_status(db_, "rename category");
    }

    // One transaction: documents move to the parent (NULL for a root category,
    // which the UI shows as Uncategorized), children move up one level with
    // sibling names kept unique, then the row goes. Any failure rolls back.
    Status delete_category(int64_t id) override {
        std::lock_guard lock(mu_);
        if (auto st = begin(); !st) return st;
        std::optional<int64_t> parent;
        std::string name;
        {
            Stmt row(db_, "SELECT parent_id,name FROM categories WHERE id=?");
            if (!row) return rollback(row.error());
            row.integer(1, id);
            if (row.step() != SQLITE_ROW) return rollback("category not found");
            if (sqlite3_column_type(row.get(), 0) != SQLITE_NULL)
                parent = sqlite3_column_int64(row.get(), 0);
            name = col_text(row.get(), 1);
        }
        if (is_reserved_category_name(name)) return rollback("category name is reserved");

        {
            Stmt move(db_, "UPDATE documents SET category_id=?,modified_at=? WHERE category_id=?");
            if (!move) return rollback(move.error());
            move.opt_int(1, parent);
            move.text(2, now_iso8601());
            move.integer(3, id);
            if (move.step() != SQLITE_DONE) return rollback(sqlite_errmsg());
        }

        // Sibling names under the destination, so moved children can be
        // renamed apart. Stays in memory because the delete is one write.
        std::set<std::string> taken;
        {
            Stmt sib(db_, "SELECT name FROM categories WHERE id<>? AND (parent_id IS ? OR parent_id = ?)");
            if (!sib) return rollback(sib.error());
            sib.integer(1, id);
            sib.opt_int(2, parent);
            sib.opt_int(3, parent);
            while (sib.step() == SQLITE_ROW) taken.insert(ascii_fold(col_text(sib.get(), 0)));
        }
        struct MovedChild { int64_t id; std::string name; };
        std::vector<MovedChild> children;
        {
            Stmt kids(db_, "SELECT id,name FROM categories WHERE parent_id=? ORDER BY sort_order, name COLLATE NOCASE");
            if (!kids) return rollback(kids.error());
            kids.integer(1, id);
            while (kids.step() == SQLITE_ROW) children.push_back({sqlite3_column_int64(kids.get(), 0), col_text(kids.get(), 1)});
        }
        for (const auto& child : children) {
            std::string final_name = child.name;
            std::string folded = ascii_fold(final_name);
            for (int n = 2; taken.count(folded); n++) {
                final_name = child.name + " (" + std::to_string(n) + ")";
                folded = ascii_fold(final_name);
            }
            taken.insert(folded);
            Stmt up(db_, "UPDATE categories SET parent_id=?,name=? WHERE id=?");
            if (!up) return rollback(up.error());
            up.opt_int(1, parent);
            up.text(2, final_name);
            up.integer(3, child.id);
            if (up.step() != SQLITE_DONE) return rollback(sqlite_errmsg());
        }

        Stmt del(db_, "DELETE FROM categories WHERE id=?");
        if (!del) return rollback(del.error());
        del.integer(1, id);
        if (del.step() != SQLITE_DONE) return rollback(sqlite_errmsg());
        return commit();
    }

    Status set_category(int64_t document_id, std::optional<int64_t> category_id) override {
        std::lock_guard lock(mu_);
        Stmt st(db_, "UPDATE documents SET category_id=?, modified_at=? WHERE id=?");
        st.opt_int(1, category_id);
        st.text(2, now_iso8601());
        st.integer(3, document_id);
        return st.step() == SQLITE_DONE ? Status{} : sqlite_status(db_, "set category");
    }

    Result<std::vector<Tag>> tags() override {
        std::lock_guard lock(read_mu_);
        Stmt st(read_,
                "SELECT t.id,t.name,COALESCE(t.normalized_name,''),COALESCE(t.created_at,''),"
                "COALESCE(t.updated_at,''),COALESCE(t.color,0),"
                "(SELECT count(*) FROM document_tags dt JOIN documents d ON d.id=dt.document_id "
                " WHERE dt.tag_id=t.id AND d.status='active') "
                "FROM tags t ORDER BY t.name COLLATE NOCASE");
        if (!st) return Status::error(Error::database, st.error());
        std::vector<Tag> out;
        while (st.step() == SQLITE_ROW) {
            Tag t;
            t.id = sqlite3_column_int64(st.get(), 0);
            t.name = col_text(st.get(), 1);
            t.normalized_name = col_text(st.get(), 2);
            t.created_at = col_text(st.get(), 3);
            t.updated_at = col_text(st.get(), 4);
            t.color = sqlite3_column_int(st.get(), 5);
            t.document_count = sqlite3_column_int(st.get(), 6);
            out.push_back(std::move(t));
        }
        return out;
    }

    Result<int64_t> ensure_tag(std::string_view name) override {
        std::lock_guard lock(mu_);
        int64_t id = 0;
        if (auto st = ensure_tag_locked(name, id); !st) return st;
        return id;
    }

    Status rename_tag(int64_t id, std::string_view name) override {
        std::lock_guard lock(mu_);
        std::string display = clean_tag_display(name);
        std::string normalized = normalize_tag(display);
        if (normalized.empty()) return Status::error(Error::invalid_argument, "tag name is empty");
        {
            Stmt taken(db_, "SELECT id FROM tags WHERE normalized_name=? AND id<>?");
            taken.text(1, normalized);
            taken.integer(2, id);
            if (taken.step() == SQLITE_ROW)
                return Status::error(Error::already_exists, "tag already exists");
        }
        if (auto st = begin(); !st) return st;
        Stmt st(db_, "UPDATE tags SET name=?,normalized_name=?,updated_at=? WHERE id=?");
        if (!st) return rollback(st.error());
        st.text(1, display);
        st.text(2, normalized);
        st.text(3, now_iso8601());
        st.integer(4, id);
        if (st.step() != SQLITE_DONE) return rollback(sqlite_errmsg());
        if (sqlite3_changes(db_) == 0) return rollback("tag not found");
        // Reindex documents carrying this tag so the FTS tags column is current.
        Stmt docs(db_, "SELECT document_id FROM document_tags WHERE tag_id=?");
        if (!docs) return rollback(docs.error());
        docs.integer(1, id);
        std::vector<int64_t> ids;
        while (docs.step() == SQLITE_ROW) ids.push_back(sqlite3_column_int64(docs.get(), 0));
        for (int64_t doc_id : ids)
            if (auto s = reindex_locked(doc_id); !s) return rollback(s.message);
        return commit();
    }

    Status delete_tag(int64_t id) override {
        std::lock_guard lock(mu_);
        if (auto st = begin(); !st) return st;
        Stmt docs(db_, "SELECT document_id FROM document_tags WHERE tag_id=?");
        docs.integer(1, id);
        std::vector<int64_t> ids;
        while (docs.step() == SQLITE_ROW) ids.push_back(sqlite3_column_int64(docs.get(), 0));
        Stmt del(db_, "DELETE FROM tags WHERE id=?");
        del.integer(1, id);
        if (del.step() != SQLITE_DONE) return rollback(sqlite_errmsg());
        for (int64_t doc_id : ids)
            if (auto s = reindex_locked(doc_id); !s) return rollback(s.message);
        return commit();
    }

    Result<std::vector<Rule>> rules() override {
        std::lock_guard lock(read_mu_);
        Stmt st(read_,
                "SELECT id,name,priority,match_field,match_type,pattern,set_category_id,add_tag_id,enabled "
                "FROM rules ORDER BY priority, id");
        if (!st) return Status::error(Error::database, st.error());
        std::vector<Rule> out;
        while (st.step() == SQLITE_ROW) {
            Rule r;
            r.id = sqlite3_column_int64(st.get(), 0);
            r.name = col_text(st.get(), 1);
            r.priority = sqlite3_column_int(st.get(), 2);
            r.match_field = col_text(st.get(), 3);
            r.match_type = col_text(st.get(), 4);
            r.pattern = col_text(st.get(), 5);
            if (sqlite3_column_type(st.get(), 6) != SQLITE_NULL) r.set_category_id = sqlite3_column_int64(st.get(), 6);
            if (sqlite3_column_type(st.get(), 7) != SQLITE_NULL) r.add_tag_id = sqlite3_column_int64(st.get(), 7);
            r.enabled = sqlite3_column_int(st.get(), 8) != 0;
            out.push_back(std::move(r));
        }
        return out;
    }

    Result<int64_t> save_rule(const Rule& r) override {
        std::lock_guard lock(mu_);
        if (r.id > 0) {
            Stmt st(db_,
                    "UPDATE rules SET name=?,priority=?,match_field=?,match_type=?,pattern=?,set_category_id=?,"
                    "add_tag_id=?,enabled=? WHERE id=?");
            st.text(1, r.name);
            st.integer(2, r.priority);
            st.text(3, r.match_field);
            st.text(4, r.match_type);
            st.text(5, r.pattern);
            st.opt_int(6, r.set_category_id);
            st.opt_int(7, r.add_tag_id);
            st.integer(8, r.enabled ? 1 : 0);
            st.integer(9, r.id);
            if (st.step() != SQLITE_DONE) return sqlite_status(db_, "update rule");
            return r.id;
        }
        Stmt st(db_,
                "INSERT INTO rules(name,priority,match_field,match_type,pattern,set_category_id,add_tag_id,enabled) "
                "VALUES(?,?,?,?,?,?,?,?)");
        st.text(1, r.name);
        st.integer(2, r.priority);
        st.text(3, r.match_field);
        st.text(4, r.match_type);
        st.text(5, r.pattern);
        st.opt_int(6, r.set_category_id);
        st.opt_int(7, r.add_tag_id);
        st.integer(8, r.enabled ? 1 : 0);
        if (st.step() != SQLITE_DONE) return sqlite_status(db_, "insert rule");
        return sqlite3_last_insert_rowid(db_);
    }

    Status delete_rule(int64_t id) override {
        std::lock_guard lock(mu_);
        Stmt st(db_, "DELETE FROM rules WHERE id=?");
        st.integer(1, id);
        return st.step() == SQLITE_DONE ? Status{} : sqlite_status(db_, "delete rule");
    }

    Status apply_classification(int64_t document_id, std::optional<int64_t> category_id,
                                const std::vector<int64_t>& add_tag_ids) override {
        std::lock_guard lock(mu_);
        if (auto st = begin(); !st) return st;
        if (category_id) {
            Stmt st(db_, "UPDATE documents SET category_id=?, modified_at=? WHERE id=?");
            st.opt_int(1, category_id);
            st.text(2, now_iso8601());
            st.integer(3, document_id);
            if (st.step() != SQLITE_DONE) return rollback(sqlite_errmsg());
        }
        for (int64_t tag_id : add_tag_ids) {
            Stmt st(db_, "INSERT OR IGNORE INTO document_tags(document_id,tag_id) VALUES(?,?)");
            st.integer(1, document_id);
            st.integer(2, tag_id);
            if (st.step() != SQLITE_DONE) return rollback(sqlite_errmsg());
        }
        if (!add_tag_ids.empty())
            if (auto s = reindex_locked(document_id); !s) return rollback(s.message);
        return commit();
    }

    Result<int64_t> enqueue_job(std::string_view kind, std::optional<int64_t> document_id,
                                std::string_view payload) override {
        std::lock_guard lock(mu_);
        Stmt st(db_, "INSERT INTO jobs(kind,document_id,payload,state,attempts,created_at) VALUES(?,?,?,'queued',0,?)");
        if (!st) return Status::error(Error::database, st.error());
        st.text(1, kind);
        st.opt_int(2, document_id);
        st.text(3, payload);
        st.text(4, now_iso8601());
        if (st.step() != SQLITE_DONE) return sqlite_status(db_, "enqueue job");
        return sqlite3_last_insert_rowid(db_);
    }

    Result<std::vector<JobRecord>> pending_jobs(int limit) override {
        std::lock_guard lock(read_mu_);
        Stmt st(read_,
                "SELECT id,kind,document_id,COALESCE(payload,''),state,attempts,COALESCE(error,''),created_at "
                "FROM jobs WHERE state='queued' ORDER BY id LIMIT ?");
        if (!st) return Status::error(Error::database, st.error());
        st.integer(1, limit);
        std::vector<JobRecord> out;
        while (st.step() == SQLITE_ROW) {
            JobRecord j;
            j.id = sqlite3_column_int64(st.get(), 0);
            j.kind = col_text(st.get(), 1);
            if (sqlite3_column_type(st.get(), 2) != SQLITE_NULL) j.document_id = sqlite3_column_int64(st.get(), 2);
            j.payload = col_text(st.get(), 3);
            j.state = col_text(st.get(), 4);
            j.attempts = sqlite3_column_int(st.get(), 5);
            j.error = col_text(st.get(), 6);
            j.created_at = col_text(st.get(), 7);
            out.push_back(std::move(j));
        }
        return out;
    }

    Status finish_job(int64_t id) override {
        std::lock_guard lock(mu_);
        Stmt st(db_, "UPDATE jobs SET state='done' WHERE id=?");
        st.integer(1, id);
        return st.step() == SQLITE_DONE ? Status{} : sqlite_status(db_, "finish job");
    }

    Status fail_job(int64_t id, std::string_view error) override {
        std::lock_guard lock(mu_);
        Stmt st(db_, "UPDATE jobs SET state='failed', error=?, attempts=attempts+1 WHERE id=?");
        st.text(1, error);
        st.integer(2, id);
        return st.step() == SQLITE_DONE ? Status{} : sqlite_status(db_, "fail job");
    }

    Status requeue_running_jobs() override {
        std::lock_guard lock(mu_);
        return exec_locked("UPDATE jobs SET state='queued' WHERE state IN ('running','queued') AND attempts < 3");
    }

    Status audit(std::string_view action, std::optional<int64_t> document_id, std::string_view detail) override {
        std::lock_guard lock(mu_);
        Stmt st(db_, "INSERT INTO audit_log(at,user_id,action,document_id,detail) VALUES(?,1,?,?,?)");
        st.text(1, now_iso8601());
        st.text(2, action);
        st.opt_int(3, document_id);
        st.text(4, detail);
        return st.step() == SQLITE_DONE ? Status{} : sqlite_status(db_, "audit");
    }

    Result<std::vector<AuditEntry>> audit_entries(int limit) override {
        std::lock_guard lock(read_mu_);
        Stmt st(read_, "SELECT id,at,action,document_id,COALESCE(detail,'') FROM audit_log ORDER BY id DESC LIMIT ?");
        if (!st) return Status::error(Error::database, st.error());
        st.integer(1, limit);
        std::vector<AuditEntry> out;
        while (st.step() == SQLITE_ROW) {
            AuditEntry a;
            a.id = sqlite3_column_int64(st.get(), 0);
            a.at = col_text(st.get(), 1);
            a.action = col_text(st.get(), 2);
            if (sqlite3_column_type(st.get(), 3) != SQLITE_NULL) a.document_id = sqlite3_column_int64(st.get(), 3);
            a.detail = col_text(st.get(), 4);
            out.push_back(std::move(a));
        }
        return out;
    }

    Result<LibraryStats> stats() override {
        std::lock_guard lock(read_mu_);
        LibraryStats s;
        {
            Stmt st(read_, "SELECT count(*), COALESCE(sum(size_bytes),0) FROM documents WHERE status='active'");
            if (st.step() == SQLITE_ROW) {
                s.total_documents = sqlite3_column_int64(st.get(), 0);
                s.total_bytes = sqlite3_column_int64(st.get(), 1);
            }
        }
        {
            Stmt st(read_, "SELECT count(*), COALESCE(sum(size_bytes),0) FROM documents WHERE status='trashed'");
            if (st.step() == SQLITE_ROW) {
                s.trashed_documents = sqlite3_column_int64(st.get(), 0);
                s.trashed_bytes = sqlite3_column_int64(st.get(), 1);
            }
        }
        {
            Stmt st(read_, "SELECT COALESCE(value,'0') FROM meta WHERE key='duplicates_avoided'");
            if (st.step() == SQLITE_ROW) {
                std::string value = col_text(st.get(), 0);
                int64_t parsed = 0;
                const char* begin = value.data();
                const char* end = begin + value.size();
                auto [ptr, ec] = std::from_chars(begin, end, parsed);
                if (ec == std::errc{} && ptr == end) s.duplicates_avoided = parsed;
            }
        }
        {
            Stmt st(read_, "SELECT count(*) FROM jobs WHERE state IN ('queued','running')");
            if (st.step() == SQLITE_ROW) s.pending_jobs = sqlite3_column_int64(st.get(), 0);
        }
        {
            Stmt st(read_,
                    "SELECT mime,count(*),COALESCE(sum(size_bytes),0) FROM documents WHERE status='active' "
                    "GROUP BY mime ORDER BY count(*) DESC");
            while (st.step() == SQLITE_ROW)
                s.by_type.push_back({col_text(st.get(), 0), sqlite3_column_int64(st.get(), 1),
                                     sqlite3_column_int64(st.get(), 2)});
        }
        {
            Stmt st(read_,
                    "SELECT COALESCE(c.name,'Uncategorized'),count(*),COALESCE(sum(d.size_bytes),0) "
                    "FROM documents d LEFT JOIN categories c ON c.id=d.category_id "
                    "WHERE d.status='active' GROUP BY d.category_id ORDER BY count(*) DESC");
            while (st.step() == SQLITE_ROW)
                s.by_category.push_back({col_text(st.get(), 0), sqlite3_column_int64(st.get(), 1),
                                         sqlite3_column_int64(st.get(), 2)});
        }
        {
            Stmt st(read_,
                    "SELECT t.name,count(*),COALESCE(sum(d.size_bytes),0) FROM tags t "
                    "JOIN document_tags dt ON dt.tag_id=t.id JOIN documents d ON d.id=dt.document_id "
                    "WHERE d.status='active' GROUP BY t.id ORDER BY count(*) DESC");
            while (st.step() == SQLITE_ROW)
                s.by_tag.push_back({col_text(st.get(), 0), sqlite3_column_int64(st.get(), 1),
                                    sqlite3_column_int64(st.get(), 2)});
        }
        {
            Stmt st(read_,
                    "SELECT substr(COALESCE(NULLIF(doc_date,''), added_at),1,4) y,count(*),COALESCE(sum(size_bytes),0) "
                    "FROM documents WHERE status='active' GROUP BY y ORDER BY y");
            while (st.step() == SQLITE_ROW)
                s.by_year.push_back({col_text(st.get(), 0), sqlite3_column_int64(st.get(), 1),
                                     sqlite3_column_int64(st.get(), 2)});
        }
        return s;
    }

    Result<std::vector<FileRecord>> document_files() override {
        std::lock_guard lock(read_mu_);
        Stmt st(read_, "SELECT id,sha256,rel_path,size_bytes,status FROM documents ORDER BY id");
        if (!st) return Status::error(Error::database, st.error());
        std::vector<FileRecord> out;
        while (st.step() == SQLITE_ROW) {
            FileRecord f;
            f.id = sqlite3_column_int64(st.get(), 0);
            f.sha256 = col_text(st.get(), 1);
            f.rel_path = col_text(st.get(), 2);
            if (!is_safe_rel_path(f.rel_path)) f.rel_path.clear();
            f.size_bytes = sqlite3_column_int64(st.get(), 3);
            f.status = col_text(st.get(), 4);
            out.push_back(std::move(f));
        }
        return out;
    }

    Status set_file_size(int64_t id, int64_t size) override {
        std::lock_guard lock(mu_);
        Stmt st(db_, "UPDATE documents SET size_bytes=? WHERE id=?");
        st.integer(1, size);
        st.integer(2, id);
        return st.step() == SQLITE_DONE ? Status{} : sqlite_status(db_, "set file size");
    }

    Status rebuild_search_index() override {
        std::lock_guard lock(mu_);
        if (auto st = begin(); !st) return st;
        if (sqlite3_exec(db_, "DELETE FROM doc_fts", nullptr, nullptr, nullptr) != SQLITE_OK)
            return rollback(sqlite_errmsg());
        if (sqlite3_exec(db_, "DELETE FROM doc_tri", nullptr, nullptr, nullptr) != SQLITE_OK)
            return rollback(sqlite_errmsg());
        Stmt ids(db_, "SELECT id FROM documents");
        std::vector<int64_t> all;
        while (ids.step() == SQLITE_ROW) all.push_back(sqlite3_column_int64(ids.get(), 0));
        for (int64_t id : all)
            if (auto st = reindex_locked(id); !st) return rollback(st.message);
        return commit();
    }

    Status checkpoint() override {
        std::scoped_lock lock(mu_, read_mu_, search_mu_);
        if (!db_) return Status::error(Error::database, "database is not open");
        // Close the readers first: an idle read-only connection can hold a WAL
        // read mark, which blocks the checkpoint and leaves later searches
        // walking a large WAL (measured 150 ms vs 9 ms at 10k documents).
        if (search_) { sqlite3_close(search_); search_ = nullptr; }
        if (read_) { sqlite3_close(read_); read_ = nullptr; }
        // Merge FTS segments after a batch; hundreds of small segments make a
        // short trigram lookup take 150 ms instead of under 40 ms.
        sqlite3_exec(db_, "INSERT INTO doc_fts(doc_fts) VALUES('optimize')", nullptr, nullptr, nullptr);
        sqlite3_exec(db_, "INSERT INTO doc_tri(doc_tri) VALUES('optimize')", nullptr, nullptr, nullptr);
        sqlite3_exec(db_, "ANALYZE", nullptr, nullptr, nullptr);
        sqlite3_exec(db_, "PRAGMA wal_checkpoint(TRUNCATE)", nullptr, nullptr, nullptr);
        if (auto st = open_reader(); !st) return st;
        return open_search_reader();
    }

    Status backup_to(const std::filesystem::path& path) override {
        std::lock_guard lock(mu_);
        std::error_code ec;
        if (std::filesystem::exists(path, ec))
            return Status::error(Error::already_exists, "backup file already exists");
        std::string sql = "VACUUM INTO '" + escape_sql_string(path.string()) + "'";
        char* err = nullptr;
        if (sqlite3_exec(db_, sql.c_str(), nullptr, nullptr, &err) != SQLITE_OK) {
            std::string msg = err ? err : "backup failed";
            sqlite3_free(err);
            return Status::error(Error::database, msg);
        }
        return {};
    }

private:
    Status open_search_reader() {
        if (search_) { sqlite3_close(search_); search_ = nullptr; }
        if (path_.empty()) return Status::error(Error::database, "no database path");
        const std::string path_utf8 = path_to_utf8(path_);
        int rc = sqlite3_open_v2(path_utf8.c_str(), &search_, SQLITE_OPEN_READONLY | SQLITE_OPEN_FULLMUTEX, nullptr);
        if (rc != SQLITE_OK) {
            std::string msg = search_ ? sqlite3_errmsg(search_) : "cannot open search connection";
            sqlite3_close(search_);
            search_ = nullptr;
            return Status::error(Error::database, msg);
        }
        sqlite3_busy_timeout(search_, 5000);
        sqlite3_exec(search_, "PRAGMA query_only=ON", nullptr, nullptr, nullptr);
        sqlite3_exec(search_, "PRAGMA temp_store=MEMORY", nullptr, nullptr, nullptr);
        sqlite3_exec(search_, "PRAGMA cache_size=-65536", nullptr, nullptr, nullptr);
        return {};
    }

    Status open_reader() {
        if (read_) { sqlite3_close(read_); read_ = nullptr; }
        if (path_.empty()) return Status::error(Error::database, "no database path");
        const std::string path_utf8 = path_to_utf8(path_);
        int rc = sqlite3_open_v2(path_utf8.c_str(), &read_, SQLITE_OPEN_READONLY | SQLITE_OPEN_FULLMUTEX, nullptr);
        if (rc != SQLITE_OK) {
            std::string msg = read_ ? sqlite3_errmsg(read_) : "cannot open reader";
            sqlite3_close(read_);
            read_ = nullptr;
            return Status::error(Error::database, msg);
        }
        sqlite3_busy_timeout(read_, 5000);
        sqlite3_exec(read_, "PRAGMA query_only=ON", nullptr, nullptr, nullptr);
        sqlite3_exec(read_, "PRAGMA temp_store=MEMORY", nullptr, nullptr, nullptr);
        // The default 2 MB page cache made FTS + document joins re-read pages
        // on every query (23 ms vs 11 ms at 100k documents).
        sqlite3_exec(read_, "PRAGMA cache_size=-65536", nullptr, nullptr, nullptr);
        return {};
    }

    Status begin() {
        return sqlite3_exec(db_, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) == SQLITE_OK
                   ? Status{}
                   : sqlite_status(db_, "begin");
    }
    Status commit() {
        if (sqlite3_exec(db_, "COMMIT", nullptr, nullptr, nullptr) == SQLITE_OK) return {};
        Status status = sqlite_status(db_, "commit");
        // A failed COMMIT leaves the transaction open; without this every
        // later BEGIN fails until the library is reopened.
        sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
        return status;
    }
    Status rollback(std::string message) {
        sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
        return Status::error(Error::database, std::move(message));
    }
    std::string sqlite_errmsg() const { return sqlite3_errmsg(db_); }
    Status exec(const char* sql) {
        char* err = nullptr;
        if (sqlite3_exec(db_, sql, nullptr, nullptr, &err) != SQLITE_OK) {
            std::string msg = err ? err : sql;
            sqlite3_free(err);
            return Status::error(Error::database, msg);
        }
        return {};
    }
    Status exec_locked(const char* sql) {
        char* err = nullptr;
        if (sqlite3_exec(db_, sql, nullptr, nullptr, &err) != SQLITE_OK) {
            std::string msg = err ? err : sql;
            sqlite3_free(err);
            return Status::error(Error::database, msg);
        }
        return {};
    }

    Status backfill_tags_locked() {
        // The tag identity migration leaves normalized_name empty. Fill it in
        // C++ because the mapping (Persian/Arabic variants, joiners) is not
        // expressible as portable SQL. Idempotent, so a crash between the
        // migration and this pass is harmless.
        if (!db_) return Status::error(Error::database, "database is not open");
        Stmt count(db_, "SELECT count(*) FROM tags WHERE normalized_name IS NULL OR normalized_name=''");
        if (count.step() == SQLITE_ROW && sqlite3_column_int(count.get(), 0) == 0) return {};
        if (auto st = begin(); !st) return st;
        const std::string now = now_iso8601();
        // Materialize the rows first: mutating tags while this SELECT is
        // stepping leaves SQLite's scan order undefined.
        std::vector<std::pair<int64_t, std::string>> rows;
        {
            Stmt all(db_, "SELECT id,name FROM tags ORDER BY id");
            if (!all) return rollback(all.error());
            while (all.step() == SQLITE_ROW)
                rows.emplace_back(sqlite3_column_int64(all.get(), 0), col_text(all.get(), 1));
        }
        std::map<std::string, int64_t> canonical;
        std::set<int64_t> touched;
        for (const auto& [id, raw_name] : rows) {
            std::string display = clean_tag_display(raw_name);
            std::string normalized = normalize_tag(display);
            if (normalized.empty()) {
                Stmt docs(db_, "SELECT document_id FROM document_tags WHERE tag_id=?");
                docs.integer(1, id);
                while (docs.step() == SQLITE_ROW) touched.insert(sqlite3_column_int64(docs.get(), 0));
                Stmt unlink(db_, "DELETE FROM document_tags WHERE tag_id=?");
                unlink.integer(1, id);
                if (unlink.step() != SQLITE_DONE) return rollback(sqlite_errmsg());
                Stmt detach(db_, "UPDATE rules SET add_tag_id=NULL WHERE add_tag_id=?");
                detach.integer(1, id);
                detach.step();
                Stmt drop(db_, "DELETE FROM tags WHERE id=?");
                drop.integer(1, id);
                if (drop.step() != SQLITE_DONE) return rollback(sqlite_errmsg());
                continue;
            }
            auto [it, inserted] = canonical.emplace(normalized, id);
            if (inserted) {
                Stmt update(db_,
                            "UPDATE tags SET name=?,normalized_name=?,"
                            "created_at=COALESCE(created_at,?),updated_at=COALESCE(updated_at,?) WHERE id=?");
                update.text(1, display);
                update.text(2, normalized);
                update.text(3, now);
                update.text(4, now);
                update.integer(5, id);
                if (update.step() != SQLITE_DONE) return rollback(sqlite_errmsg());
            } else {
                int64_t keep = it->second;
                Stmt docs(db_, "SELECT document_id FROM document_tags WHERE tag_id=?");
                docs.integer(1, id);
                while (docs.step() == SQLITE_ROW) touched.insert(sqlite3_column_int64(docs.get(), 0));
                Stmt move(db_,
                          "INSERT OR IGNORE INTO document_tags(document_id,tag_id) "
                          "SELECT document_id,? FROM document_tags WHERE tag_id=?");
                move.integer(1, keep);
                move.integer(2, id);
                if (move.step() != SQLITE_DONE) return rollback(sqlite_errmsg());
                Stmt unlink(db_, "DELETE FROM document_tags WHERE tag_id=?");
                unlink.integer(1, id);
                if (unlink.step() != SQLITE_DONE) return rollback(sqlite_errmsg());
                Stmt rules(db_, "UPDATE rules SET add_tag_id=? WHERE add_tag_id=?");
                rules.integer(1, keep);
                rules.integer(2, id);
                rules.step();
                Stmt drop(db_, "DELETE FROM tags WHERE id=?");
                drop.integer(1, id);
                if (drop.step() != SQLITE_DONE) return rollback(sqlite_errmsg());
            }
        }
        for (int64_t doc_id : touched)
            if (auto st = reindex_locked(doc_id); !st) return rollback(st.message);
        return commit();
    }

    Status ensure_tag_locked(std::string_view name, int64_t& id) {
        std::string display = clean_tag_display(name);
        std::string normalized = normalize_tag(display);
        if (normalized.empty()) return Status::error(Error::invalid_argument, "tag name is empty");
        // The unique index on normalized_name is the concurrency guarantee:
        // two processes may race here, and only one insert survives.
        Stmt ins(db_,
                 "INSERT INTO tags(name,normalized_name,color,created_at,updated_at) "
                 "VALUES(?,?,0,?,?) ON CONFLICT DO NOTHING");
        if (!ins) return Status::error(Error::database, ins.error());
        const std::string now = now_iso8601();
        ins.text(1, display);
        ins.text(2, normalized);
        ins.text(3, now);
        ins.text(4, now);
        if (ins.step() != SQLITE_DONE) return sqlite_status(db_, "create tag");
        Stmt sel(db_, "SELECT id FROM tags WHERE normalized_name=?");
        sel.text(1, normalized);
        if (sel.step() != SQLITE_ROW) return Status::error(Error::internal, "tag disappeared");
        id = sqlite3_column_int64(sel.get(), 0);
        return {};
    }

    // "Uncategorized" is the UI label for a NULL category_id, so a real
    // category may not take the name. ASCII fold matches SQLite NOCASE.
    static bool is_reserved_category_name(std::string_view name) {
        return ascii_fold(name) == "uncategorized";
    }

    static std::string ascii_fold(std::string_view text) {
        std::string out(text);
        for (char& c : out)
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        return out;
    }

    // Case-insensitive sibling check shared by create and rename. Root
    // categories (NULL parent) are compared with IS, not =.
    bool category_name_taken_locked(std::string_view name, const std::optional<int64_t>& parent,
                                    int64_t exclude_id) {
        Stmt st(db_, "SELECT id FROM categories WHERE id<>? AND name=? COLLATE NOCASE AND "
                     "(parent_id IS ? OR parent_id = ?)");
        st.integer(1, exclude_id);
        st.text(2, name);
        st.opt_int(3, parent);
        st.opt_int(4, parent);
        return st.step() == SQLITE_ROW;
    }

    // Writes the FTS rows for one document. Must run inside a transaction on
    // the writer connection.
    Status reindex_locked(int64_t id) {
        Stmt row(db_,
                 "SELECT d.title, COALESCE(d.notes,''), COALESCE(d.orig_name,''), COALESCE(d.rel_path,''), "
                 "COALESCE((SELECT body FROM doc_text WHERE document_id=d.id),''), "
                 "COALESCE((SELECT group_concat(t.name,' ') FROM document_tags dt JOIN tags t ON t.id=dt.tag_id "
                 "WHERE dt.document_id=d.id),'') "
                 "FROM documents d WHERE d.id=?");
        if (!row) return Status::error(Error::database, row.error());
        row.integer(1, id);
        if (row.step() != SQLITE_ROW) return Status::error(Error::not_found, "document not found for index");
        std::string title = fold(col_text(row.get(), 0));
        std::string notes = fold(col_text(row.get(), 1));
        std::string name = fold(col_text(row.get(), 2));
        std::string body = fold(col_text(row.get(), 4));
        std::string tags = fold(col_text(row.get(), 5));

        Stmt del_fts(db_, "DELETE FROM doc_fts WHERE rowid=?");
        del_fts.integer(1, id);
        if (del_fts.step() != SQLITE_DONE) return sqlite_status(db_, "clear fts");
        Stmt ins(db_, "INSERT INTO doc_fts(rowid,title,notes,body,tags) VALUES(?,?,?,?,?)");
        if (!ins) return Status::error(Error::database, ins.error());
        ins.integer(1, id);
        ins.text(2, title);
        ins.text(3, notes);
        ins.text(4, body);
        ins.text(5, tags);
        if (ins.step() != SQLITE_DONE) return sqlite_status(db_, "index fts");

        Stmt del_tri(db_, "DELETE FROM doc_tri WHERE rowid=?");
        del_tri.integer(1, id);
        if (del_tri.step() != SQLITE_DONE) return sqlite_status(db_, "clear trigram");
        Stmt ins_tri(db_, "INSERT INTO doc_tri(rowid,name) VALUES(?,?)");
        ins_tri.integer(1, id);
        ins_tri.text(2, name.empty() ? title : name);
        if (ins_tri.step() != SQLITE_DONE) return sqlite_status(db_, "index trigram");
        return {};
    }

    Result<SearchPage> search_locked(const ParsedQuery& q, int offset, int limit, sqlite3* db) {
        if (!db) return Status::error(Error::database, "database is not open");
        offset = std::max(0, offset);
        limit = std::clamp(limit, 1, 500);
        const bool fts = !q.fts_expr.empty() && q.has_positive;
        const bool exclusion_only = !q.has_positive && !q.excluded.empty();

        std::string from = fts ? "FROM doc_fts CROSS JOIN documents d ON d.id=doc_fts.rowid "
                                 "LEFT JOIN categories c ON c.id=d.category_id "
                               : "FROM documents d LEFT JOIN categories c ON c.id=d.category_id ";
        std::string where = "WHERE d.status=?";
        std::vector<Binding> filters;
        filters.push_back(bt(q.trash ? "trashed" : "active"));
        if (fts) {
            where += " AND doc_fts MATCH ?";
            filters.push_back(bt(q.fts_expr));
        } else if (exclusion_only) {
            std::string expr;
            for (const auto& e : q.excluded) {
                if (!expr.empty()) expr += " OR ";
                expr += fts_quote(e);
            }
            where += " AND NOT EXISTS (SELECT 1 FROM doc_fts WHERE doc_fts.rowid=d.id AND doc_fts MATCH ?)";
            filters.push_back(bt(expr));
        }

        append_search_filters(q, where, filters);

        // Counting every hit costs as much as the page itself on a common
        // word. Cap it: 10,000 hits is 200 pages, and the UI shows "10000+".
        std::string count_sql = "SELECT count(*) FROM (SELECT 1 " + from + where + " LIMIT " +
                                std::to_string(kTotalCap + 1) + ")";
        Stmt count(db, count_sql);
        if (!count) return Status::error(Error::database, count.error());
        bind_all(count.get(), filters);
        int total = 0;
        if (count.step() == SQLITE_ROW) total = sqlite3_column_int(count.get(), 0);
        const bool total_capped = total > kTotalCap;
        if (total_capped) total = kTotalCap;

        // A leading '-' flips the base direction of the named sort; relevance
        // keeps its rank-first order in either form.
        std::string sort = q.sort;
        bool descending = false;
        if (!sort.empty() && sort.front() == '-') {
            descending = true;
            sort.erase(0, 1);
        }
        if (sort.empty()) sort = "added";
        if (sort == "relevance") descending = false;

        const bool relevance = sort == "relevance" && fts;
        std::string sort_expr = "d.added_at";
        bool base_asc = false;
        if (relevance) {
            sort_expr = "d.added_at";
        } else if (sort == "title") {
            sort_expr = "d.title COLLATE NOCASE";
            base_asc = true;
        } else if (sort == "size") {
            sort_expr = "d.size_bytes";
        } else if (sort == "date") {
            sort_expr = "COALESCE(NULLIF(d.doc_date,''), d.added_at)";
        }
        const bool ascending = base_asc != descending;
        const std::string sort_dir = ascending ? " ASC" : " DESC";
        std::string inner_order;
        std::string outer_order;
        if (relevance) {
            inner_order = "rank ASC, " + sort_expr + " DESC, d.id DESC";
            outer_order = "matched.rank ASC, sort_key DESC, matched.id DESC";
        } else {
            // The id tiebreaker keeps equal keys in a stable order across pages.
            const std::string title_collate = sort == "title" ? " COLLATE NOCASE" : "";
            inner_order = sort_expr + sort_dir + ", d.id" + sort_dir;
            outer_order = "sort_key" + title_collate + sort_dir + ", matched.id" + sort_dir;
        }
        // Only the page's rows (50) are joined back for display columns: doing
        // the tag/body subqueries for every match made search linear in hits.
        std::string select =
            "WITH matched AS (SELECT d.id AS id, " + std::string(fts ? "bm25(doc_fts,10.0,3.0,1.0,5.0)" : "0.0") +
            " AS rank, " + sort_expr + " AS sort_key " + from + where + " ORDER BY " + inner_order +
            " LIMIT ? OFFSET ?) "
            "SELECT d.id, d.title, d.mime, d.size_bytes, d.added_at, COALESCE(d.doc_date,''), "
            "COALESCE(c.name,''), "
            "COALESCE((SELECT group_concat(t.name, ', ') FROM document_tags dt JOIN tags t ON t.id=dt.tag_id "
            "WHERE dt.document_id=d.id),''), matched.rank, "
            "COALESCE((SELECT substr(body,1,4000) FROM doc_text WHERE document_id=d.id),'') "
            "FROM matched JOIN documents d ON d.id=matched.id LEFT JOIN categories c ON c.id=d.category_id "
            "ORDER BY " + outer_order;
        Stmt st(db, select);
        if (!st) return Status::error(Error::database, st.error());
        std::vector<Binding> binds = filters;
        binds.push_back(bi(limit));
        binds.push_back(bi(offset));
        bind_all(st.get(), binds);

        SearchPage page;
        page.total = total;
        page.total_capped = total_capped;
        page.offset = offset;
        page.limit = limit;
        page.query = q.raw;
        while (st.step() == SQLITE_ROW) {
            SearchHit h;
            h.id = sqlite3_column_int64(st.get(), 0);
            h.title = col_text(st.get(), 1);
            h.mime = col_text(st.get(), 2);
            h.size_bytes = sqlite3_column_int64(st.get(), 3);
            h.added_at = col_text(st.get(), 4);
            h.doc_date = col_text(st.get(), 5);
            h.category_name = col_text(st.get(), 6);
            h.tags_text = col_text(st.get(), 7);
            h.rank = sqlite3_column_double(st.get(), 8);
            std::string body = col_text(st.get(), 9);
            h.snippet = make_snippet(h.title, body, q.terms);
            page.hits.push_back(std::move(h));
        }
        return page;
    }

    sqlite3* db_ = nullptr;
    sqlite3* read_ = nullptr;
    sqlite3* search_ = nullptr;
    std::filesystem::path path_;
    int version_ = 0;
    std::mutex mu_;
    std::mutex read_mu_;
    std::mutex search_mu_;
};

std::unique_ptr<IDocumentRepo> make_sqlite_repo() { return std::make_unique<SqliteRepo>(); }

}  // namespace jocasta
