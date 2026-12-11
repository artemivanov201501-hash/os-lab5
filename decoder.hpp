#pragma once

#include <cmath>
#include <locale>
#include <sstream>
#include <string>

class LineDecoder {
  std::string tail_;
  bool dropping_ = false;

public:
  static bool parse_number(const std::string& line, double& value)
  {
    std::istringstream in(line);
    in.imbue(std::locale::classic());

    if (!(in >> value) || !std::isfinite(value)) {
      return false;
    }

    in >> std::ws;
    return in.eof();
  }

  template <class Callback>
  void feed(const char* data, int n, Callback callback)
  {
    for (int i = 0; i < n; ++i) {
      char c = data[i];

      if (c == '\n') {
        if (!dropping_) {
          if (!tail_.empty() && tail_.back() == '\r') {
            tail_.pop_back();
          }

          double value = 0;
          if (!tail_.empty() && parse_number(tail_, value)) {
            callback(value);
          }
        }

        tail_.clear();
        dropping_ = false;
      } else if (!dropping_) {
        if (tail_.size() < 64) {
          tail_ += c;
        } else {
          tail_.clear();
          dropping_ = true;
        }
      }
    }
  }
};
