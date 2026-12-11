#pragma once

#include <cstdint>
#include <string>
#include <vector>

struct MeasurementRow {
  int64_t time = 0;
  double temperature = 0;
  int64_t count = 1;
};

struct HistoryResult {
  int64_t from = 0;
  int64_t to = 0;
  std::string step;
  std::vector<MeasurementRow> rows;
  int64_t summary_count = 0;
  double summary_mean = 0; // only valid if summary_count > 0
  bool has_mean = false;
  std::string error; // non-empty on failure
  int http_code = 200;
};

struct CurrentResult {
  bool has_value = false;
  double temperature = 0;
  int64_t measured_at = 0;
  bool stale = true;
};

bool db_open(const std::string& path);
void db_close();
std::string db_error();

bool db_save_measurement(int64_t t, double value);
bool db_cleanup(int64_t now);
bool db_service(int64_t now); // clock check + optional cleanup trigger

CurrentResult db_get_current(int64_t now, int stale_seconds);
HistoryResult db_get_history(int64_t from, int64_t to, const std::string& step,
                             int64_t now);
