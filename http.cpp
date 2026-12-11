#include "http.hpp"
#include "database.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <fstream>
#include <iostream>
#include <locale>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")
using socket_t = SOCKET;
static const socket_t invalid_socket = INVALID_SOCKET;
#define close_socket closesocket
#else
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
using socket_t = int;
static const socket_t invalid_socket = -1;
#define close_socket ::close
#endif

namespace {

std::string g_error;
std::thread g_thread;
socket_t g_listen = invalid_socket;
std::string g_web_dir;
std::atomic<bool>* g_running = nullptr;

void set_error(const std::string& msg)
{
  g_error = msg;
}

bool set_nonblocking(socket_t s)
{
#ifdef _WIN32
  u_long mode = 1;
  return ioctlsocket(s, FIONBIO, &mode) == 0;
#else
  int flags = fcntl(s, F_GETFL, 0);
  if (flags < 0)
    return false;
  return fcntl(s, F_SETFL, flags | O_NONBLOCK) == 0;
#endif
}

bool send_all(socket_t s, const char* data, size_t len,
              std::chrono::steady_clock::time_point deadline)
{
  size_t offset = 0;
  while (offset < len) {
    auto now = std::chrono::steady_clock::now();
    if (now >= deadline)
      return false;

#ifdef _WIN32
    int n = send(s, data + offset, (int)(len - offset), 0);
#else
    ssize_t n = send(s, data + offset, len - offset, MSG_NOSIGNAL);
#endif
    if (n > 0) {
      offset += (size_t)n;
      continue;
    }
#ifdef _WIN32
    int err = WSAGetLastError();
    if (err == WSAEWOULDBLOCK) {
#else
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
#endif
      fd_set wset;
      FD_ZERO(&wset);
      FD_SET(s, &wset);
      auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
        deadline - now);
      if (remaining.count() <= 0)
        return false;
      timeval tv{};
      tv.tv_sec = remaining.count() / 1000;
      tv.tv_usec = (remaining.count() % 1000) * 1000;
#ifdef _WIN32
      int sel = select(0, nullptr, &wset, nullptr, &tv);
#else
      int sel = select(s + 1, nullptr, &wset, nullptr, &tv);
#endif
      if (sel <= 0)
        return false;
      continue;
    }
    return false;
  }
  return true;
}

std::string json_escape(const std::string& s)
{
  std::string out;
  out.reserve(s.size());
  for (char c : s) {
    switch (c) {
    case '"':
      out += "\\\"";
      break;
    case '\\':
      out += "\\\\";
      break;
    case '\n':
      out += "\\n";
      break;
    case '\r':
      out += "\\r";
      break;
    case '\t':
      out += "\\t";
      break;
    default:
      if (static_cast<unsigned char>(c) < 0x20) {
        char buf[8];
        snprintf(buf, sizeof(buf), "\\u%04x", (unsigned)c);
        out += buf;
      } else {
        out += c;
      }
    }
  }
  return out;
}

std::string format_double(double v)
{
  std::ostringstream os;
  os.imbue(std::locale::classic());
  os << std::fixed;
  os.precision(10);
  os << v;
  std::string s = os.str();
  // trim trailing zeros
  auto pos = s.find('.');
  if (pos != std::string::npos) {
    while (!s.empty() && s.back() == '0')
      s.pop_back();
    if (!s.empty() && s.back() == '.')
      s.pop_back();
  }
  return s;
}

std::string make_current_json(int64_t now)
{
  CurrentResult cur = db_get_current(now, 10);
  std::ostringstream os;
  os.imbue(std::locale::classic());
  if (!cur.has_value) {
    os << "{\"temperature\":null,\"measured_at\":null,\"stale\":true}";
  } else {
    os << "{\"temperature\":" << format_double(cur.temperature)
       << ",\"measured_at\":" << cur.measured_at
       << ",\"stale\":" << (cur.stale ? "true" : "false") << "}";
  }
  return os.str();
}

std::string make_history_json(const HistoryResult& h)
{
  std::ostringstream os;
  os.imbue(std::locale::classic());
  os << "{\"from\":" << h.from << ",\"to\":" << h.to << ",\"step\":\""
     << h.step << "\",\"rows\":[";
  for (size_t i = 0; i < h.rows.size(); ++i) {
    if (i)
      os << ",";
    const auto& row = h.rows[i];
    os << "{\"time\":" << row.time
       << ",\"temperature\":" << format_double(row.temperature)
       << ",\"count\":" << row.count << "}";
  }
  os << "],\"summary\":{\"count\":" << h.summary_count << ",\"mean\":";
  if (h.has_mean)
    os << format_double(h.summary_mean);
  else
    os << "null";
  os << "}}";
  return os.str();
}

std::string make_error_json(const std::string& msg)
{
  return std::string("{\"error\":\"") + json_escape(msg) + "\"}";
}

bool parse_int64(const std::string& s, int64_t& out)
{
  if (s.empty())
    return false;
  try {
    size_t idx = 0;
    long long v = std::stoll(s, &idx, 10);
    if (idx != s.size())
      return false;
    out = static_cast<int64_t>(v);
    return true;
  } catch (...) {
    return false;
  }
}

struct Request {
  std::string method;
  std::string path;
  std::string query;
  bool ok = false;
};

Request parse_request_line(const std::string& headers)
{
  Request r;
  size_t line_end = headers.find("\r\n");
  if (line_end == std::string::npos)
    return r;
  std::string line = headers.substr(0, line_end);
  // METHOD SP path[?query] SP HTTP/1.1
  size_t sp1 = line.find(' ');
  if (sp1 == std::string::npos)
    return r;
  r.method = line.substr(0, sp1);
  size_t sp2 = line.find(' ', sp1 + 1);
  if (sp2 == std::string::npos)
    return r;
  std::string target = line.substr(sp1 + 1, sp2 - sp1 - 1);
  size_t q = target.find('?');
  if (q != std::string::npos) {
    r.path = target.substr(0, q);
    r.query = target.substr(q + 1);
  } else {
    r.path = target;
  }
  r.ok = true;
  return r;
}

bool has_header(const std::string& headers, const std::string& name)
{
  std::string lower = headers;
  std::string nlower = name;
  std::transform(lower.begin(), lower.end(), lower.begin(),
                 [](unsigned char c) { return std::tolower(c); });
  std::transform(nlower.begin(), nlower.end(), nlower.begin(),
                 [](unsigned char c) { return std::tolower(c); });
  return lower.find("\r\n" + nlower + ":") != std::string::npos ||
         lower.find(nlower + ":") == 0;
}

std::string get_header_value(const std::string& headers, const std::string& name)
{
  std::string lower = headers;
  std::string nlower = name;
  std::transform(lower.begin(), lower.end(), lower.begin(),
                 [](unsigned char c) { return std::tolower(c); });
  std::transform(nlower.begin(), nlower.end(), nlower.begin(),
                 [](unsigned char c) { return std::tolower(c); });

  size_t pos = 0;
  while (true) {
    size_t found = lower.find(nlower + ":", pos);
    if (found == std::string::npos)
      return "";
    // ensure start of line
    if (found != 0 && !(found >= 2 && lower[found - 2] == '\r' &&
                        lower[found - 1] == '\n')) {
      pos = found + 1;
      continue;
    }
    size_t val_start = found + nlower.size() + 1;
    while (val_start < headers.size() &&
           (headers[val_start] == ' ' || headers[val_start] == '\t'))
      ++val_start;
    size_t val_end = headers.find("\r\n", val_start);
    if (val_end == std::string::npos)
      val_end = headers.size();
    return headers.substr(val_start, val_end - val_start);
  }
}

std::string load_file(const std::string& path)
{
  std::ifstream f(path, std::ios::binary);
  if (!f)
    return "";
  return std::string((std::istreambuf_iterator<char>(f)),
                     std::istreambuf_iterator<char>());
}

void send_response(socket_t client, int code, const std::string& status,
                   const std::string& content_type, const std::string& body,
                   const std::string& extra_headers = "")
{
  std::ostringstream hdr;
  hdr << "HTTP/1.1 " << code << " " << status << "\r\n"
      << "Content-Type: " << content_type << "\r\n"
      << "Content-Length: " << body.size() << "\r\n"
      << "Connection: close\r\n"
      << "Cache-Control: no-store\r\n";
  if (!extra_headers.empty())
    hdr << extra_headers;
  hdr << "\r\n";
  std::string head = hdr.str();
  auto deadline =
    std::chrono::steady_clock::now() + std::chrono::seconds(5);
  send_all(client, head.data(), head.size(), deadline);
  send_all(client, body.data(), body.size(), deadline);
}

void handle_client(socket_t client)
{
  auto deadline =
    std::chrono::steady_clock::now() + std::chrono::seconds(2);
  std::string buf;
  buf.reserve(8192);
  char tmp[1024];

  while (buf.find("\r\n\r\n") == std::string::npos) {
    auto now = std::chrono::steady_clock::now();
    if (now >= deadline) {
      send_response(client, 408, "Request Timeout",
                    "application/json; charset=utf-8",
                    make_error_json("Request timeout"));
      return;
    }
    if (buf.size() >= 8192) {
      send_response(client, 431, "Request Header Fields Too Large",
                    "application/json; charset=utf-8",
                    make_error_json("Headers too large"));
      return;
    }

    fd_set rset;
    FD_ZERO(&rset);
    FD_SET(client, &rset);
    auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
      deadline - now);
    timeval tv{};
    tv.tv_sec = remaining.count() / 1000;
    tv.tv_usec = (remaining.count() % 1000) * 1000;

#ifdef _WIN32
    int sel = select(0, &rset, nullptr, nullptr, &tv);
#else
    int sel = select(client + 1, &rset, nullptr, nullptr, &tv);
#endif
    if (sel <= 0)
      continue;

#ifdef _WIN32
    int n = recv(client, tmp, (int)sizeof(tmp), 0);
#else
    ssize_t n = recv(client, tmp, sizeof(tmp), 0);
#endif
    if (n == 0)
      return; // client closed
    if (n < 0) {
#ifdef _WIN32
      if (WSAGetLastError() == WSAEWOULDBLOCK)
        continue;
#else
      if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
        continue;
#endif
      return;
    }
    buf.append(tmp, (size_t)n);
  }

  size_t header_end = buf.find("\r\n\r\n");
  std::string headers = buf.substr(0, header_end + 4);

  Request req = parse_request_line(headers);
  if (!req.ok) {
    send_response(client, 400, "Bad Request",
                  "application/json; charset=utf-8",
                  make_error_json("Malformed request line"));
    return;
  }

  if (req.method != "GET") {
    send_response(client, 405, "Method Not Allowed",
                  "application/json; charset=utf-8",
                  make_error_json("Only GET is allowed"),
                  "Allow: GET\r\n");
    return;
  }

  // Check Host
  std::string host = get_header_value(headers, "Host");
  if (host.empty()) {
    send_response(client, 400, "Bad Request",
                  "application/json; charset=utf-8",
                  make_error_json("Missing Host header"));
    return;
  }

  // Reject Transfer-Encoding / non-zero Content-Length
  if (has_header(headers, "Transfer-Encoding")) {
    send_response(client, 400, "Bad Request",
                  "application/json; charset=utf-8",
                  make_error_json("Transfer-Encoding not allowed"));
    return;
  }
  std::string cl = get_header_value(headers, "Content-Length");
  if (!cl.empty() && cl != "0") {
    send_response(client, 400, "Bad Request",
                  "application/json; charset=utf-8",
                  make_error_json("Request body not allowed"));
    return;
  }

  int64_t now = std::chrono::duration_cast<std::chrono::seconds>(
                  std::chrono::system_clock::now().time_since_epoch())
                  .count();

  // Routes
  if (req.path == "/") {
    std::string body = load_file(g_web_dir + "/index.html");
    if (body.empty()) {
      send_response(client, 500, "Internal Server Error",
                    "application/json; charset=utf-8",
                    make_error_json("index.html not found"));
      return;
    }
    send_response(client, 200, "OK", "text/html; charset=utf-8", body);
    return;
  }
  if (req.path == "/app.js") {
    std::string body = load_file(g_web_dir + "/app.js");
    if (body.empty()) {
      send_response(client, 500, "Internal Server Error",
                    "application/json; charset=utf-8",
                    make_error_json("app.js not found"));
      return;
    }
    send_response(client, 200, "OK", "text/javascript; charset=utf-8", body);
    return;
  }
  if (req.path == "/api/current") {
    std::string body = make_current_json(now);
    send_response(client, 200, "OK", "application/json; charset=utf-8", body);
    return;
  }
  if (req.path == "/api/history") {
    // Parse query: from, to, step
    int64_t from = 0, to = 0;
    std::string step;
    bool has_from = false, has_to = false, has_step = false;
    bool bad = false;

    std::string q = req.query;
    size_t pos = 0;
    while (pos < q.size()) {
      size_t amp = q.find('&', pos);
      if (amp == std::string::npos)
        amp = q.size();
      std::string pair = q.substr(pos, amp - pos);
      size_t eq = pair.find('=');
      if (eq == std::string::npos) {
        bad = true;
        break;
      }
      std::string key = pair.substr(0, eq);
      std::string val = pair.substr(eq + 1);
      if (key == "from") {
        if (has_from) {
          bad = true;
          break;
        }
        has_from = true;
        if (!parse_int64(val, from)) {
          bad = true;
          break;
        }
      } else if (key == "to") {
        if (has_to) {
          bad = true;
          break;
        }
        has_to = true;
        if (!parse_int64(val, to)) {
          bad = true;
          break;
        }
      } else if (key == "step") {
        if (has_step) {
          bad = true;
          break;
        }
        has_step = true;
        step = val;
      } else {
        bad = true;
        break;
      }
      pos = amp + 1;
    }

    if (bad || !has_from || !has_to || !has_step) {
      send_response(client, 400, "Bad Request",
                    "application/json; charset=utf-8",
                    make_error_json("Missing or invalid query parameters"));
      return;
    }

    HistoryResult h = db_get_history(from, to, step, now);
    if (!h.error.empty()) {
      send_response(client, h.http_code,
                    h.http_code == 400   ? "Bad Request"
                    : h.http_code == 422 ? "Unprocessable Entity"
                                         : "Internal Server Error",
                    "application/json; charset=utf-8",
                    make_error_json(h.error));
      return;
    }
    std::string body = make_history_json(h);
    send_response(client, 200, "OK", "application/json; charset=utf-8", body);
    return;
  }

  send_response(client, 404, "Not Found", "application/json; charset=utf-8",
                make_error_json("Not found"));
}

void server_loop()
{
  while (g_running && g_running->load()) {
    fd_set rset;
    FD_ZERO(&rset);
    FD_SET(g_listen, &rset);
    timeval tv{};
    tv.tv_sec = 0;
    tv.tv_usec = 200000; // 200 ms

#ifdef _WIN32
    int sel = select(0, &rset, nullptr, nullptr, &tv);
#else
    int sel = select(g_listen + 1, &rset, nullptr, nullptr, &tv);
#endif
    if (sel < 0) {
#ifdef _WIN32
      // ignore
#else
      if (errno == EINTR)
        continue;
#endif
      continue;
    }
    if (sel == 0)
      continue;

    sockaddr_in addr{};
    socklen_t alen = sizeof(addr);
    socket_t client = accept(g_listen, (sockaddr*)&addr, &alen);
    if (client == invalid_socket) {
#ifdef _WIN32
      if (WSAGetLastError() == WSAEWOULDBLOCK)
        continue;
#else
      if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
        continue;
#endif
      continue;
    }
    set_nonblocking(client);
    handle_client(client);
    close_socket(client);
  }
}

} // namespace

std::string http_error()
{
  return g_error;
}

bool http_start(int port, const std::string& web_dir,
                std::atomic<bool>& running)
{
  g_error.clear();
  g_web_dir = web_dir;
  g_running = &running;

#ifdef _WIN32
  WSADATA wsa;
  if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
    set_error("WSAStartup failed");
    return false;
  }
#endif

  g_listen = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (g_listen == invalid_socket) {
    set_error("socket() failed");
    return false;
  }

  int yes = 1;
  setsockopt(g_listen, SOL_SOCKET, SO_REUSEADDR, (const char*)&yes,
             sizeof(yes));

  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(static_cast<uint16_t>(port));
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK); // 127.0.0.1

  if (bind(g_listen, (sockaddr*)&addr, sizeof(addr)) != 0) {
    set_error("bind() failed — port may be in use");
    close_socket(g_listen);
    g_listen = invalid_socket;
    return false;
  }

  if (listen(g_listen, 8) != 0) {
    set_error("listen() failed");
    close_socket(g_listen);
    g_listen = invalid_socket;
    return false;
  }

  set_nonblocking(g_listen);

  g_thread = std::thread(server_loop);
  return true;
}

void http_join()
{
  if (g_thread.joinable())
    g_thread.join();
  if (g_listen != invalid_socket) {
    close_socket(g_listen);
    g_listen = invalid_socket;
  }
#ifdef _WIN32
  WSACleanup();
#endif
}
