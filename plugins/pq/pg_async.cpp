#include "pg_async.hpp"
#include <libpq-fe.h>
#include <cctype>
#include <charconv>
#include <cstdlib>
#include <exception>
#include <limits>

namespace radapter::sql {

namespace {

// pg_type OIDs, the column type PGresult reports through PQftype()
constexpr Oid OidBool = 16;
constexpr Oid OidBytea = 17;
constexpr Oid OidInt8 = 20;
constexpr Oid OidInt2 = 21;
constexpr Oid OidInt4 = 23;
constexpr Oid OidFloat4 = 700;
constexpr Oid OidFloat8 = 701;
constexpr Oid OidNumeric = 1700;

// PQsendQueryParams resultFormat: text is the format SqlValue is decoded from
constexpr int ResultFormatText = 0;

// PQflush: 0 all sent, 1 more to write, -1 error
constexpr int FlushDone = 0;
constexpr int FlushPending = 1;

// libpq returns 0 on success from PQsetClientEncoding / PQsetnonblocking
constexpr int PqOk = 0;
// PQsetnonblocking's flag is an int, not a bool
constexpr int PqNonBlocking = 1;

// decimal digits a double keeps on a round trip
constexpr size_t MaxDoubleDigits = size_t(std::numeric_limits<double>::digits10);

}

static string trimRight(string s)
{
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) {
        s.pop_back();
    }
    return s;
}

static string connQuote(string const& v)
{
    bool need = v.empty();
    for (char c: v) {
        if (std::isspace(static_cast<unsigned char>(c)) || c == '\'' || c == '\\' || c == '=') {
            need = true;
            break;
        }
    }
    if (!need) {
        return v;
    }
    string out = "'";
    for (char c: v) {
        if (c == '\'' || c == '\\') {
            out += '\\';
        }
        out += c;
    }
    out += '\'';
    return out;
}

static string connInfo(SqlConfig const& cfg)
{
    auto const& db = cfg.db;
    if (db.rfind("postgres://", 0) == 0 || db.rfind("postgresql://", 0) == 0
        || db.find('=') != string::npos) {
        return db;
    }
    string info = "dbname=" + connQuote(db) + " host=localhost";
    if (cfg.user) {
        info += " user=" + connQuote(*cfg.user);
    }
    if (cfg.pass) {
        info += " password=" + connQuote(*cfg.pass);
    }
    if (cfg.port) {
        info += " port=" + std::to_string(*cfg.port);
    }
    return info;
}

// libpq has no "?" placeholders; translate them outside literals and comments
static string translate(string const& sql)
{
    string out;
    out.reserve(sql.size());
    int params = 0;
    size_t i = 0;
    auto const n = sql.size();
    while (i < n) {
        char c = sql[i];
        if (c == '\'') {
            bool escape = i > 0 && (sql[i - 1] == 'E' || sql[i - 1] == 'e')
                && (i == 1 || !(std::isalnum(static_cast<unsigned char>(sql[i - 2])) || sql[i - 2] == '_'));
            out += c;
            ++i;
            while (i < n) {
                char d = sql[i++];
                out += d;
                if (d == '\\' && escape && i < n) {
                    out += sql[i++];
                    continue;
                }
                if (d == '\'') {
                    if (i < n && sql[i] == '\'') {
                        out += sql[i++];
                        continue;
                    }
                    break;
                }
            }
            continue;
        }
        if (c == '"') {
            out += c;
            ++i;
            while (i < n) {
                char d = sql[i++];
                out += d;
                if (d == '"') {
                    if (i < n && sql[i] == '"') {
                        out += sql[i++];
                        continue;
                    }
                    break;
                }
            }
            continue;
        }
        if (c == '-' && i + 1 < n && sql[i + 1] == '-') {
            while (i < n && sql[i] != '\n') {
                out += sql[i++];
            }
            continue;
        }
        if (c == '/' && i + 1 < n && sql[i + 1] == '*') {
            int depth = 1;
            out += sql[i++];
            out += sql[i++];
            while (i < n && depth > 0) {
                if (sql[i] == '/' && i + 1 < n && sql[i + 1] == '*') {
                    ++depth;
                    out += sql[i++];
                    out += sql[i++];
                } else if (sql[i] == '*' && i + 1 < n && sql[i + 1] == '/') {
                    --depth;
                    out += sql[i++];
                    out += sql[i++];
                } else {
                    out += sql[i++];
                }
            }
            continue;
        }
        if (c == '$') {
            size_t j = i + 1;
            while (j < n && (std::isalnum(static_cast<unsigned char>(sql[j])) || sql[j] == '_')) {
                ++j;
            }
            if (j < n && sql[j] == '$') {
                auto tag = sql.substr(i, j - i + 1);
                auto end = sql.find(tag, j + 1);
                if (end != string::npos) {
                    out.append(sql, i, end + tag.size() - i);
                    i = end + tag.size();
                    continue;
                }
            }
            out += c;
            ++i;
            continue;
        }
        if (c == '?') {
            out += '$';
            out += std::to_string(++params);
            ++i;
            continue;
        }
        out += c;
        ++i;
    }
    return out;
}

static SqlValue cell(PGresult* res, int row, int col)
{
    SqlValue cell;
    if (PQgetisnull(res, row, col)) {
        cell.kind = SqlValue::Kind::Null;
        return cell;
    }
    auto* ptr = PQgetvalue(res, row, col);
    auto len = size_t(PQgetlength(res, row, col));
    string text(ptr, len);
    switch (PQftype(res, col)) {
    case OidBool:
        cell.kind = SqlValue::Kind::Bool;
        cell.i = text == "t" ? 1 : 0;
        return cell;
    case OidInt8:
    case OidInt2:
    case OidInt4:
    {
        int64_t v = 0;
        auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), v);
        if (ec == std::errc{} && end == text.data() + text.size()) {
            cell.kind = SqlValue::Kind::Int;
            cell.i = v;
            return cell;
        }
        break;
    }
    case OidFloat4:
    case OidFloat8:
    {
        char* end = nullptr;
        auto d = std::strtod(text.c_str(), &end);
        if (end == text.c_str() + text.size()) {
            cell.kind = SqlValue::Kind::Double;
            cell.d = d;
            return cell;
        }
        break;
    }
    case OidNumeric:
    {
        size_t digits = 0;
        size_t trailingZeros = 0;
        for (char c: text) {
            if (c == 'e' || c == 'E') {
                break;
            }
            if (c < '0' || c > '9') {
                continue;
            }
            if (c == '0' && digits == 0) {
                continue;
            }
            digits++;
            if (c == '0') {
                trailingZeros++;
            } else {
                trailingZeros = 0;
            }
        }
        if (digits - trailingZeros <= MaxDoubleDigits) {
            char* end = nullptr;
            auto d = std::strtod(text.c_str(), &end);
            if (end == text.c_str() + text.size()) {
                cell.kind = SqlValue::Kind::Double;
                cell.d = d;
                return cell;
            }
        }
        break;
    }
    case OidBytea:
    {
        string bytes;
        if (text.size() >= 2 && text[0] == '\\' && text[1] == 'x') {
            auto hex = [](char c) -> int {
                if (c >= '0' && c <= '9') return c - '0';
                if (c >= 'a' && c <= 'f') return c - 'a' + 10;
                if (c >= 'A' && c <= 'F') return c - 'A' + 10;
                return -1;
            };
            if ((text.size() - 2) % 2 != 0) {
                Raise("invalid bytea hex value");
            }
            for (size_t k = 2; k < text.size(); k += 2) {
                int hi = hex(text[k]);
                int lo = hex(text[k + 1]);
                if (hi < 0 || lo < 0) {
                    Raise("invalid bytea hex value");
                }
                bytes += char((hi << 4) | lo);
            }
        } else {
            for (size_t k = 0; k < text.size(); ++k) {
                char c = text[k];
                if (c != '\\') {
                    bytes += c;
                    continue;
                }
                if (k + 1 < text.size() && text[k + 1] == '\\') {
                    bytes += '\\';
                    ++k;
                    continue;
                }
                if (k + 3 >= text.size()) {
                    Raise("invalid bytea escape value");
                }
                auto octal = [&](size_t at) -> int {
                    char d = text[at];
                    if (d < '0' || d > '7') {
                        Raise("invalid bytea escape value");
                    }
                    return d - '0';
                };
                bytes += char(octal(k + 1) * 64 + octal(k + 2) * 8 + octal(k + 3));
                k += 3;
            }
        }
        cell.kind = SqlValue::Kind::Blob;
        cell.s = std::move(bytes);
        return cell;
    }
    default:
        break;
    }
    cell.kind = SqlValue::Kind::Text;
    cell.s = std::move(text);
    return cell;
}

static string connError(PGconn* pg)
{
    return trimRight(PQerrorMessage(pg));
}

PgAsync::PgAsync(Loop* loop, SqlConfig const& cfg) : loop(loop)
{
    auto info = connInfo(cfg);
    // the worker must be open when Lua gets it; a conninfo/URI connect_timeout bounds the wait
    pg = PQconnectdb(info.c_str());
    if (!pg || PQstatus(pg) != CONNECTION_OK) {
        string err = pg ? connError(pg) : "out of memory";
        if (pg) {
            PQfinish(pg);
            pg = nullptr;
        }
        Raise("Could not open db '{}:{}' => '{}'", cfg.type, cfg.db, err);
    }
    if (PQsetClientEncoding(pg, "UTF8") != PqOk) {
        string err = connError(pg);
        PQfinish(pg);
        pg = nullptr;
        Raise("Could not open db '{}:{}' => could not set client_encoding to UTF8: '{}'",
              cfg.type, cfg.db, err);
    }
    if (PQsetnonblocking(pg, PqNonBlocking) != PqOk) {
        string err = connError(pg);
        PQfinish(pg);
        pg = nullptr;
        Raise("Could not open db '{}:{}' => '{}'", cfg.type, cfg.db, err);
    }
}

PgAsync::~PgAsync()
{
    Close();
}

fut::Future<Rows> PgAsync::Exec(string sql, vector<SqlValue> params)
{
    if (closed) {
        Raise("Sql: database is closed");
    }
    fut::Promise<Rows> promise;
    auto future = promise.GetFuture();
    queue.push_back(Job{std::move(sql), std::move(params), std::move(promise), {}, {}});
    startNext();
    return future;
}

void PgAsync::startNext()
{
    if (current || closed || queue.empty()) {
        return;
    }
    current.emplace(std::move(queue.front()));
    queue.pop_front();
    try {
        start(*current);
    } catch (...) {
        abort(std::current_exception());
    }
}

void PgAsync::start(Job& job)
{
    string query = translate(job.sql);
    std::deque<string> storage;
    vector<char const*> values;
    values.reserve(job.params.size());
    for (auto const& p: job.params) {
        switch (p.kind) {
        case SqlValue::Kind::Null:
            values.push_back(nullptr);
            break;
        case SqlValue::Kind::Int:
            storage.emplace_back(std::to_string(p.i));
            values.push_back(storage.back().c_str());
            break;
        case SqlValue::Kind::Double:
            storage.emplace_back(fmt::format("{}", p.d));
            values.push_back(storage.back().c_str());
            break;
        case SqlValue::Kind::Bool:
            storage.emplace_back(p.i ? "t" : "f");
            values.push_back(storage.back().c_str());
            break;
        case SqlValue::Kind::Text:
            storage.push_back(p.s);
            values.push_back(storage.back().c_str());
            break;
        case SqlValue::Kind::Blob: {
            string hex = "\\x";
            static char const digits[] = "0123456789abcdef";
            for (char sc: p.s) {
                auto c = static_cast<unsigned char>(sc);
                hex += digits[c >> 4];
                hex += digits[c & 15];
            }
            storage.emplace_back(std::move(hex));
            values.push_back(storage.back().c_str());
            break;
        }
        }
    }
    if (!PQsendQueryParams(pg, query.c_str(), int(job.params.size()), nullptr,
                           values.data(), nullptr, nullptr, ResultFormatText)) {
        Raise("Could not execute '{}' => '{}'", job.sql, connError(pg));
    }
    int fd = PQsocket(pg);
    if (fd < 0) {
        Raise("Could not execute '{}' => '{}'", job.sql, connError(pg));
    }
    int rc = PQflush(pg);
    if (rc < 0) {
        Raise("Could not execute '{}' => '{}'", job.sql, connError(pg));
    }
    int events = Loop::Read | (rc == FlushPending ? Loop::Write : 0);
    poll = loop->StartPoll(fd, events, [this](int, int status, int revents) {
        onEvents(status, revents);
    });
}

void PgAsync::onEvents(int status, int revents)
{
    if (!current || closed) {
        return;
    }
    if (status < 0) {
        abort(std::make_exception_ptr(
            Err("Could not execute '{}' => poll failed ({})", current->sql, status)));
        return;
    }
    try {
        if ((revents & Loop::Write) && current) {
            onWritable();
        }
        if ((revents & Loop::Read) && current) {
            onReadable();
        }
    } catch (...) {
        abort(std::current_exception());
    }
}

void PgAsync::onWritable()
{
    int rc = PQflush(pg);
    if (rc < 0) {
        Raise("Could not execute '{}' => '{}'", current->sql, connError(pg));
    }
    if (rc == FlushDone) {
        loop->UpdatePoll(poll, Loop::Read);
    }
}

void PgAsync::onReadable()
{
    if (!PQconsumeInput(pg)) {
        Raise("Could not execute '{}' => '{}'", current->sql, connError(pg));
    }
    while (!PQisBusy(pg)) {
        PGresult* res = PQgetResult(pg);
        if (!res) {
            finish();
            return;
        }
        struct Clearer {
            PGresult* r;
            ~Clearer() { PQclear(r); }
        } clearer{res};
        auto status = PQresultStatus(res);
        if (status != PGRES_TUPLES_OK && status != PGRES_COMMAND_OK) {
            if (status == PGRES_COPY_IN || status == PGRES_COPY_OUT || status == PGRES_COPY_BOTH) {
                Raise("Could not execute '{}' => COPY is not supported ({})",
                      current->sql, PQresStatus(status));
            }
            if (current->error.empty()) {
                current->error = trimRight(PQresultErrorMessage(res));
                if (current->error.empty()) {
                    current->error = PQresStatus(status);
                }
            }
            continue;
        }
        if (!current->error.empty()) {
            continue;
        }
        try {
            int rowsCount = PQntuples(res);
            int cols = PQnfields(res);
            current->rows.reserve(current->rows.size() + size_t(rowsCount));
            for (int r = 0; r < rowsCount; ++r) {
                vector<SqlValue> row;
                row.reserve(size_t(cols));
                for (int c = 0; c < cols; ++c) {
                    row.push_back(cell(res, r, c));
                }
                current->rows.push_back(std::move(row));
            }
        } catch (std::exception& e) {
            if (current->error.empty()) {
                current->error = e.what();
            }
        }
    }
}

void PgAsync::finish()
{
    stopPoll();
    auto job = std::move(*current);
    current.reset();
    bool ok = PQstatus(pg) == CONNECTION_OK;
    string lost = ok ? string{} : connError(pg);
    if (job.error.empty()) {
        job.promise(std::move(job.rows));
    } else {
        job.promise(Err("Could not execute '{}' => '{}'", job.sql, job.error));
    }
    if (closed) {
        return;
    }
    if (!ok) {
        abort(std::make_exception_ptr(Err("Sql connection lost: {}", lost)));
        return;
    }
    startNext();
}

void PgAsync::abort(std::exception_ptr exc)
{
    stopPoll();
    if (pg) {
        PQfinish(pg);
        pg = nullptr;
    }
    closed = true;
    if (current) {
        current->promise(exc);
        current.reset();
    }
    while (!queue.empty()) {
        queue.front().promise(exc);
        queue.pop_front();
    }
}

void PgAsync::stopPoll()
{
    if (poll) {
        loop->StopPoll(poll);
        poll = 0;
    }
}

void PgAsync::Close()
{
    if (closed) {
        return;
    }
    abort(std::make_exception_ptr(Err("database is closed")));
}

}
