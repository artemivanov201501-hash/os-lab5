#include "database.hpp"

#include "sqlite3.h"

#include <algorithm>
#include <cmath>
#include <ctime>
#include <limits>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>

namespace {

sqlite3* g_db = nullptr;
std::mutex g_mutex;
std::string g_error;
int64_t g_last_clock = std::numeric_limits<int64_t>::min();
int64_t g_last_ts = std::numeric_limits<int64_t>::min();

void set_error(const std::string& msg)
{
  g_error = msg;
}

auto check = [](int rc) {
  if (rc != SQLITE_OK && rc != SQLITE_DONE && rc != SQLITE_ROW) {
    throw std::runtime_error(sqlite3_errmsg(g_db));
  }
};

long long utc_month_cutoff(int64_t now)
{
  time_t timestamp = static_cast<time_t>(now);
  std::tm tm{};
#ifdef _WIN32
  gmtime_s(&tm, &timestamp);
#else
  gmtime_r(&timestamp, &tm);
#endif
  int year = tm.tm_year + 1900;
  int month = tm.tm_mon + 1;
  int day = tm.tm_mday;
  --month;
  if (month == 0) {
    month = 12;
    --year;
  }
  int month_days[] = {
    31,
    ((year % 4 == 0 && year % 100 != 0) || year % 400 == 0) ? 29 : 28,
    31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  day = std::min(day, month_days[month - 1]);
  tm = {};
  tm.tm_year = year - 1900;
  tm.tm_mon = month - 1;
  tm.tm_mday = day;
  tm.tm_hour = 0;
  tm.tm_min = 0;
  tm.tm_sec = 0;
#ifdef _WIN32
  return static_cast<long long>(_mkgmtime(&tm));
#else
  return static_cast<long long>(timegm(&tm));
#endif
}

long long utc_year_start(int64_t now)
{
  time_t timestamp = static_cast<time_t>(now);
  std::tm tm{};
#ifdef _WIN32
  gmtime_s(&tm, &timestamp);
#else
  gmtime_r(&timestamp, &tm);
#endif
  tm.tm_mon = 0;
  tm.tm_mday = 1;
  tm.tm_hour = tm.tm_min = tm.tm_sec = 0;
#ifdef _WIN32
  return static_cast<long long>(_mkgmtime(&tm));
#else
  return static_cast<long long>(timegm(&tm));
#endif
}

bool exec_sql(const char* sql)
{
  char* errmsg = nullptr;
  int rc = sqlite3_exec(g_db, sql, nullptr, nullptr, &errmsg);
  if (rc != SQLITE_OK) {
    set_error(errmsg ? errmsg : "sqlite_exec failed");
    if (errmsg)
      sqlite3_free(errmsg);
    return false;
  }
  return true;
}

} // namespace

std::string db_error()
{
  return g_error;
}

bool db_open(const std::string& path)
{
  std::lock_guard<std::mutex> lock(g_mutex);
  g_error.clear();
  if (g_db) {
    sqlite3_close(g_db);
    g_db = nullptr;
  }

  int rc = sqlite3_open(path.c_str(), &g_db);
  if (rc != SQLITE_OK) {
    set_error(std::string("sqlite3_open: ") +
              (g_db ? sqlite3_errmsg(g_db) : "unknown"));
    if (g_db) {
      sqlite3_close(g_db);
      g_db = nullptr;
    }
    return false;
  }

  sqlite3_busy_timeout(g_db, 1000);

  const char* schema = R"(
CREATE TABLE IF NOT EXISTS measurements (
  id INTEGER PRIMARY KEY,
  ts INTEGER NOT NULL,
  value REAL NOT NULL
);
CREATE INDEX IF NOT EXISTS measurements_ts ON measurements(ts);
CREATE TABLE IF NOT EXISTS hour_stats (
  start INTEGER PRIMARY KEY,
  sum REAL NOT NULL,
  count INTEGER NOT NULL CHECK(count > 0)
);
CREATE TABLE IF NOT EXISTS day_stats (
  start INTEGER PRIMARY KEY,
  sum REAL NOT NULL,
  count INTEGER NOT NULL CHECK(count > 0)
);
CREATE TABLE IF NOT EXISTS latest (
  id INTEGER PRIMARY KEY CHECK(id = 1),
  ts INTEGER NOT NULL,
  value REAL NOT NULL
);
)";

  if (!exec_sql(schema)) {
    sqlite3_close(g_db);
    g_db = nullptr;
    return false;
  }

  // Read latest.ts for clock check
  sqlite3_stmt* st = nullptr;
  rc = sqlite3_prepare_v2(g_db, "SELECT ts FROM latest WHERE id = 1", -1, &st,
                          nullptr);
  if (rc == SQLITE_OK) {
    if (sqlite3_step(st) == SQLITE_ROW) {
      g_last_ts = sqlite3_column_int64(st, 0);
    }
    sqlite3_finalize(st);
  }

  return true;
}

void db_close()
{
  std::lock_guard<std::mutex> lock(g_mutex);
  if (g_db) {
    sqlite3_close(g_db);
    g_db = nullptr;
  }
}

bool db_save_measurement(int64_t t, double value)
{
  std::lock_guard<std::mutex> lock(g_mutex);
  g_error.clear();
  if (!g_db) {
    set_error("database not open");
    return false;
  }
  if (!std::isfinite(value) || value < -100.0 || value > 200.0) {
    set_error("measurement out of range or non-finite");
    return false;
  }
  if (t < g_last_ts) {
    set_error("system time moved backwards; recording stopped");
    return false;
  }

  const int64_t hour_start = (t / 3600) * 3600;
  const int64_t day_start = (t / 86400) * 86400;

  try {
    check(sqlite3_exec(g_db, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr));

    // measurements
    {
      sqlite3_stmt* raw = nullptr;
      check(sqlite3_prepare_v2(
        g_db, "INSERT INTO measurements(ts,value) VALUES(?1,?2)", -1, &raw,
        nullptr));
      std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> st(
        raw, sqlite3_finalize);
      check(sqlite3_bind_int64(st.get(), 1, t));
      check(sqlite3_bind_double(st.get(), 2, value));
      check(sqlite3_step(st.get()));
    }

    // hour_stats
    {
      sqlite3_stmt* raw = nullptr;
      check(sqlite3_prepare_v2(
        g_db,
        "INSERT INTO hour_stats(start,sum,count) VALUES(?1,?2,1) "
        "ON CONFLICT(start) DO UPDATE SET "
        "sum = hour_stats.sum + excluded.sum, "
        "count = hour_stats.count + 1",
        -1, &raw, nullptr));
      std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> st(
        raw, sqlite3_finalize);
      check(sqlite3_bind_int64(st.get(), 1, hour_start));
      check(sqlite3_bind_double(st.get(), 2, value));
      check(sqlite3_step(st.get()));
    }

    // day_stats
    {
      sqlite3_stmt* raw = nullptr;
      check(sqlite3_prepare_v2(
        g_db,
        "INSERT INTO day_stats(start,sum,count) VALUES(?1,?2,1) "
        "ON CONFLICT(start) DO UPDATE SET "
        "sum = day_stats.sum + excluded.sum, "
        "count = day_stats.count + 1",
        -1, &raw, nullptr));
      std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> st(
        raw, sqlite3_finalize);
      check(sqlite3_bind_int64(st.get(), 1, day_start));
      check(sqlite3_bind_double(st.get(), 2, value));
      check(sqlite3_step(st.get()));
    }

    // latest
    {
      sqlite3_stmt* raw = nullptr;
      check(sqlite3_prepare_v2(
        g_db,
        "INSERT INTO latest(id,ts,value) VALUES(1,?1,?2) "
        "ON CONFLICT(id) DO UPDATE SET "
        "ts = excluded.ts, value = excluded.value",
        -1, &raw, nullptr));
      std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> st(
        raw, sqlite3_finalize);
      check(sqlite3_bind_int64(st.get(), 1, t));
      check(sqlite3_bind_double(st.get(), 2, value));
      check(sqlite3_step(st.get()));
    }

    // Verify finiteness of sums before commit (simplified: just commit)
    check(sqlite3_exec(g_db, "COMMIT", nullptr, nullptr, nullptr));
    g_last_ts = t;
    return true;
  } catch (const std::exception& e) {
    if (sqlite3_get_autocommit(g_db) == 0) {
      sqlite3_exec(g_db, "ROLLBACK", nullptr, nullptr, nullptr);
    }
    set_error(e.what());
    return false;
  }
}

bool db_cleanup(int64_t now)
{
  std::lock_guard<std::mutex> lock(g_mutex);
  g_error.clear();
  if (!g_db) {
    set_error("database not open");
    return false;
  }
  if (now < g_last_clock) {
    set_error("system clock moved backwards; stop logger until corrected");
    return false;
  }
  g_last_clock = now;

  // Check latest.ts vs now
  if (g_last_ts > now) {
    set_error("stored timestamp is in the future; recording stopped");
    return false;
  }

  const int64_t raw_cutoff = now - 86400;
  const int64_t hour_cutoff = utc_month_cutoff(now);
  const int64_t day_cutoff = utc_year_start(now);

  try {
    check(sqlite3_exec(g_db, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr));

    {
      sqlite3_stmt* raw = nullptr;
      check(sqlite3_prepare_v2(
        g_db, "DELETE FROM measurements WHERE ts < ?1", -1, &raw, nullptr));
      std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> st(
        raw, sqlite3_finalize);
      check(sqlite3_bind_int64(st.get(), 1, raw_cutoff));
      check(sqlite3_step(st.get()));
    }
    {
      sqlite3_stmt* raw = nullptr;
      check(sqlite3_prepare_v2(
        g_db, "DELETE FROM hour_stats WHERE start < ?1", -1, &raw, nullptr));
      std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> st(
        raw, sqlite3_finalize);
      check(sqlite3_bind_int64(st.get(), 1, hour_cutoff));
      check(sqlite3_step(st.get()));
    }
    {
      sqlite3_stmt* raw = nullptr;
      check(sqlite3_prepare_v2(
        g_db, "DELETE FROM day_stats WHERE start < ?1", -1, &raw, nullptr));
      std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> st(
        raw, sqlite3_finalize);
      check(sqlite3_bind_int64(st.get(), 1, day_cutoff));
      check(sqlite3_step(st.get()));
    }

    check(sqlite3_exec(g_db, "COMMIT", nullptr, nullptr, nullptr));
    return true;
  } catch (const std::exception& e) {
    if (sqlite3_get_autocommit(g_db) == 0) {
      sqlite3_exec(g_db, "ROLLBACK", nullptr, nullptr, nullptr);
    }
    set_error(e.what());
    return false;
  }
}

bool db_service(int64_t now)
{
  std::lock_guard<std::mutex> lock(g_mutex);
  if (now < g_last_clock) {
    set_error("system clock moved backwards; stop logger until corrected");
    return false;
  }
  g_last_clock = now;
  return true;
}

CurrentResult db_get_current(int64_t now, int stale_seconds)
{
  CurrentResult r;
  std::lock_guard<std::mutex> lock(g_mutex);
  if (!g_db)
    return r;

  sqlite3_stmt* st = nullptr;
  int rc = sqlite3_prepare_v2(
    g_db, "SELECT ts, value FROM latest WHERE id = 1", -1, &st, nullptr);
  if (rc != SQLITE_OK)
    return r;

  if (sqlite3_step(st) == SQLITE_ROW) {
    r.has_value = true;
    r.measured_at = sqlite3_column_int64(st, 0);
    r.temperature = sqlite3_column_double(st, 1);
    r.stale = (now - r.measured_at) > stale_seconds;
  } else {
    r.stale = true;
  }
  sqlite3_finalize(st);
  return r;
}

HistoryResult db_get_history(int64_t from, int64_t to, const std::string& step,
                             int64_t now)
{
  HistoryResult r;
  r.from = from;
  r.to = to;
  r.step = step;
  r.http_code = 200;

  // Validate parameters
  if (from < 0 || to < 0 || from >= to ||
      from > 253402300799LL || to > 253402300799LL) {
    r.error = "Invalid from/to range";
    r.http_code = 400;
    return r;
  }
  if (step != "raw" && step != "hour" && step != "day") {
    r.error = "step must be raw, hour or day";
    r.http_code = 400;
    return r;
  }

  std::lock_guard<std::mutex> lock(g_mutex);
  if (!g_db) {
    r.error = "database not open";
    r.http_code = 500;
    return r;
  }

  // Storage windows
  const int64_t raw_cutoff = now - 86400;
  const int64_t hour_cutoff = utc_month_cutoff(now);
  const int64_t day_cutoff = utc_year_start(now);
  const int64_t current_hour = (now / 3600) * 3600;
  const int64_t current_day = (now / 86400) * 86400;

  if (step == "raw") {
    if (!(raw_cutoff <= from && from < to && to <= now)) {
      r.error = "raw period outside last 24 hours";
      r.http_code = 400;
      return r;
    }
  } else if (step == "hour") {
    if (from % 3600 != 0 || to % 3600 != 0) {
      r.error = "hour boundaries must be multiples of 3600";
      r.http_code = 400;
      return r;
    }
    if (from < hour_cutoff || to > current_hour) {
      r.error = "hour period outside retention or includes incomplete hour";
      r.http_code = 400;
      return r;
    }
  } else { // day
    if (from % 86400 != 0 || to % 86400 != 0) {
      r.error = "day boundaries must be multiples of 86400";
      r.http_code = 400;
      return r;
    }
    if (from < day_cutoff || to > current_day) {
      r.error = "day period outside retention or includes incomplete day";
      r.http_code = 400;
      return r;
    }
  }

  try {
    check(sqlite3_exec(g_db, "BEGIN", nullptr, nullptr, nullptr));

    const char* sql = nullptr;
    if (step == "raw") {
      sql = "SELECT ts, value FROM measurements "
            "WHERE ts >= ?1 AND ts < ?2 ORDER BY ts, id LIMIT 5001";
    } else if (step == "hour") {
      sql = "SELECT start, sum, count FROM hour_stats "
            "WHERE start >= ?1 AND start < ?2 ORDER BY start LIMIT 5001";
    } else {
      sql = "SELECT start, sum, count FROM day_stats "
            "WHERE start >= ?1 AND start < ?2 ORDER BY start LIMIT 5001";
    }

    sqlite3_stmt* raw = nullptr;
    check(sqlite3_prepare_v2(g_db, sql, -1, &raw, nullptr));
    std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> st(
      raw, sqlite3_finalize);
    check(sqlite3_bind_int64(st.get(), 1, from));
    check(sqlite3_bind_int64(st.get(), 2, to));

    double total_sum = 0;
    int64_t total_count = 0;
    int row_count = 0;

    while (true) {
      int step_rc = sqlite3_step(st.get());
      if (step_rc == SQLITE_DONE)
        break;
      if (step_rc != SQLITE_ROW) {
        throw std::runtime_error(sqlite3_errmsg(g_db));
      }
      ++row_count;
      if (row_count > 5000) {
        r.error = "Too many rows; narrow the interval";
        r.http_code = 422;
        sqlite3_exec(g_db, "ROLLBACK", nullptr, nullptr, nullptr);
        return r;
      }

      MeasurementRow row;
      if (step == "raw") {
        row.time = sqlite3_column_int64(st.get(), 0);
        row.temperature = sqlite3_column_double(st.get(), 1);
        row.count = 1;
        total_sum += row.temperature;
        total_count += 1;
      } else {
        row.time = sqlite3_column_int64(st.get(), 0);
        double sum = sqlite3_column_double(st.get(), 1);
        int64_t cnt = sqlite3_column_int64(st.get(), 2);
        row.count = cnt;
        row.temperature = (cnt > 0) ? (sum / cnt) : 0;
        total_sum += sum;
        total_count += cnt;
      }
      r.rows.push_back(row);
    }

    check(sqlite3_exec(g_db, "COMMIT", nullptr, nullptr, nullptr));

    r.summary_count = total_count;
    if (total_count > 0) {
      r.summary_mean = total_sum / total_count;
      r.has_mean = true;
    } else {
      r.has_mean = false;
    }
  } catch (const std::exception& e) {
    if (sqlite3_get_autocommit(g_db) == 0) {
      sqlite3_exec(g_db, "ROLLBACK", nullptr, nullptr, nullptr);
    }
    r.error = e.what();
    r.http_code = 500;
  }
  return r;
}
