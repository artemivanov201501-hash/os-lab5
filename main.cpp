#include "serial.hpp"
#include "decoder.hpp"
#include "database.hpp"
#include "http.hpp"

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstring>
#include <iostream>
#include <string>
#include <thread>

static std::atomic<bool> running{true};

static void stop_handler(int)
{
  running = false;
}

static int64_t unix_now()
{
  return std::chrono::duration_cast<std::chrono::seconds>(
           std::chrono::system_clock::now().time_since_epoch())
    .count();
}

static void print_usage(const char* prog)
{
  std::cerr
    << "Usage: " << prog
    << " --port <serial> --db <file> --http-port <port> --web <dir>\n"
    << "Example Linux:  " << prog
    << " --port /dev/pts/5 --db temperature.db --http-port 8080 --web web\n"
    << "Example Windows: " << prog
    << " --port COM5 --db temperature.db --http-port 8080 --web web\n";
}

int main(int argc, char** argv)
{
  std::string serial_port;
  std::string db_path = "temperature.db";
  int http_port = 8080;
  std::string web_dir = "web";

  for (int i = 1; i < argc; ++i) {
    std::string arg = argv[i];
    if (arg == "--port" && i + 1 < argc) {
      serial_port = argv[++i];
    } else if (arg == "--db" && i + 1 < argc) {
      db_path = argv[++i];
    } else if (arg == "--http-port" && i + 1 < argc) {
      http_port = std::atoi(argv[++i]);
    } else if (arg == "--web" && i + 1 < argc) {
      web_dir = argv[++i];
    } else {
      print_usage(argv[0]);
      return 1;
    }
  }

  if (serial_port.empty() || http_port <= 0 || http_port > 65535) {
    print_usage(argv[0]);
    return 1;
  }

  std::signal(SIGINT, stop_handler);
#ifndef _WIN32
  std::signal(SIGTERM, stop_handler);
  std::signal(SIGPIPE, SIG_IGN);
#endif

  if (!db_open(db_path)) {
    std::cerr << "DB error: " << db_error() << "\n";
    return 1;
  }

  // Initial clock / latest check via cleanup
  if (!db_cleanup(unix_now())) {
    std::cerr << "DB error: " << db_error() << "\n";
    db_close();
    return 1;
  }

  if (!open_port(serial_port)) {
    std::cerr << "Cannot open port: " << port_error() << "\n";
    db_close();
    return 1;
  }

  if (!http_start(http_port, web_dir, running)) {
    std::cerr << "HTTP error: " << http_error() << "\n";
    close_port();
    db_close();
    return 1;
  }

  std::cout << "Temperature logger started\n"
            << "  Serial: " << serial_port << "\n"
            << "  DB:     " << db_path << "\n"
            << "  HTTP:   http://127.0.0.1:" << http_port << "/\n"
            << "  Web:    " << web_dir << "\n"
            << "(Ctrl+C to stop)\n";

  LineDecoder decoder;
  char buf[256];
  auto last_cleanup = std::chrono::steady_clock::now();
  bool ok = true;

  while (running) {
    int n = read_port(buf, sizeof(buf));
    if (n < 0) {
      std::cerr << "Port read error: " << port_error() << "\n";
      ok = false;
      break;
    }

    if (n > 0) {
      decoder.feed(buf, n, [&](double value) {
        int64_t timestamp = unix_now();
        if (!db_save_measurement(timestamp, value)) {
          std::cerr << "DB error: " << db_error() << "\n";
          ok = false;
          running = false;
        } else {
          std::cout << "Received " << value << " C at " << timestamp << "\n";
        }
      });
    }

    if (!db_service(unix_now())) {
      std::cerr << "DB error: " << db_error() << "\n";
      ok = false;
      break;
    }

    auto now = std::chrono::steady_clock::now();
    if (now - last_cleanup >= std::chrono::minutes(1)) {
      if (!db_cleanup(unix_now())) {
        std::cerr << "DB error: " << db_error() << "\n";
        ok = false;
        break;
      }
      last_cleanup = now;
    }
  }

  running = false;
  http_join();
  close_port();
  db_close();

  std::cout << "Logger stopped.\n";
  return ok ? 0 : 1;
}
