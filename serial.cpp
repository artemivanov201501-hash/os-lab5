#include "serial.hpp"

#include <cerrno>
#include <cstring>
#include <sstream>
#include <string>

#ifdef _WIN32
#define NOMINMAX
#include <windows.h>

static HANDLE g_port = INVALID_HANDLE_VALUE;
static std::string g_error;

static void winerr(const char* what)
{
  DWORD error = GetLastError();
  g_error =
    std::string(what) + " (Windows error " + std::to_string(error) + ")";
}

bool open_port(const std::string& name)
{
  close_port();
  g_error.clear();

  std::string path =
    name.rfind("\\\\.\\", 0) == 0 ? name : "\\\\.\\" + name;
  g_port = CreateFileA(
    path.c_str(),
    GENERIC_READ | GENERIC_WRITE,
    0,
    nullptr,
    OPEN_EXISTING,
    0,
    nullptr);

  if (g_port == INVALID_HANDLE_VALUE) {
    winerr("CreateFileA failed");
    return false;
  }

  DCB settings{};
  settings.DCBlength = sizeof(settings);
  if (!GetCommState(g_port, &settings)) {
    winerr("GetCommState failed");
    close_port();
    return false;
  }

  settings.BaudRate = CBR_9600;
  settings.ByteSize = 8;
  settings.Parity = NOPARITY;
  settings.StopBits = ONESTOPBIT;
  settings.fBinary = TRUE;
  settings.fParity = FALSE;
  settings.fOutxCtsFlow = FALSE;
  settings.fOutxDsrFlow = FALSE;
  settings.fDsrSensitivity = FALSE;
  settings.fOutX = FALSE;
  settings.fInX = FALSE;
  settings.fRtsControl = RTS_CONTROL_DISABLE;
  settings.fDtrControl = DTR_CONTROL_DISABLE;
  settings.fNull = FALSE;
  settings.fAbortOnError = FALSE;

  if (!SetCommState(g_port, &settings)) {
    winerr("SetCommState failed");
    close_port();
    return false;
  }

  COMMTIMEOUTS timeouts{};
  timeouts.ReadIntervalTimeout = MAXDWORD;
  timeouts.ReadTotalTimeoutConstant = 200;
  timeouts.WriteTotalTimeoutConstant = 1000;

  if (!SetCommTimeouts(g_port, &timeouts)) {
    winerr("SetCommTimeouts failed");
    close_port();
    return false;
  }

  return true;
}

int read_port(char* buffer, int capacity)
{
  if (g_port == INVALID_HANDLE_VALUE || capacity <= 0) {
    return -1;
  }

  DWORD bytes_read = 0;
  if (!ReadFile(g_port, buffer, (DWORD)capacity, &bytes_read, nullptr)) {
    winerr("ReadFile failed");
    return -1;
  }

  return (int)bytes_read;
}

bool write_all(const char* buffer, int size)
{
  if (g_port == INVALID_HANDLE_VALUE || size < 0) {
    return false;
  }

  int offset = 0;
  while (offset < size) {
    DWORD bytes_written = 0;
    if (!WriteFile(
          g_port,
          buffer + offset,
          (DWORD)(size - offset),
          &bytes_written,
          nullptr)) {
      winerr("WriteFile failed");
      return false;
    }

    if (bytes_written == 0) {
      g_error = "WriteFile returned zero bytes";
      return false;
    }

    offset += (int)bytes_written;
  }

  return true;
}

void close_port()
{
  if (g_port != INVALID_HANDLE_VALUE) {
    CloseHandle(g_port);
    g_port = INVALID_HANDLE_VALUE;
  }
}

std::string port_error()
{
  return g_error;
}

#else

#include <fcntl.h>
#include <poll.h>
#include <termios.h>
#include <unistd.h>

static int g_fd = -1;
static std::string g_error;

static void syserr(const char* what)
{
  g_error = std::string(what) + ": " + std::strerror(errno);
}

bool open_port(const std::string& name)
{
  close_port();
  g_error.clear();

  g_fd = ::open(name.c_str(), O_RDWR | O_NOCTTY | O_NONBLOCK);
  if (g_fd < 0) {
    syserr("open failed");
    return false;
  }

  termios tty{};
  if (tcgetattr(g_fd, &tty) != 0) {
    syserr("tcgetattr failed");
    close_port();
    return false;
  }

  cfmakeraw(&tty);
  cfsetispeed(&tty, B9600);
  cfsetospeed(&tty, B9600);
  tty.c_cflag &= ~(CSIZE | PARENB | CSTOPB);
  tty.c_cflag |= CS8 | CLOCAL | CREAD;

#ifdef CRTSCTS
  tty.c_cflag &= ~CRTSCTS;
#endif

  tty.c_iflag &= ~(IXON | IXOFF | IXANY);
  tty.c_cc[VMIN] = 0;
  tty.c_cc[VTIME] = 0;

  if (tcsetattr(g_fd, TCSANOW, &tty) != 0) {
    syserr("tcsetattr failed");
    close_port();
    return false;
  }

  return true;
}

int read_port(char* buffer, int capacity)
{
  if (g_fd < 0 || capacity <= 0) {
    return -1;
  }

  pollfd descriptor{g_fd, POLLIN, 0};
  int result;
  do {
    result = poll(&descriptor, 1, 200);
  } while (result < 0 && errno == EINTR);

  if (result < 0) {
    syserr("poll failed");
    return -1;
  }
  if (result == 0) {
    return 0;
  }
  if (descriptor.revents & (POLLERR | POLLHUP | POLLNVAL)) {
    g_error = "serial port disconnected or poll error";
    return -1;
  }
  if (!(descriptor.revents & POLLIN)) {
    return 0;
  }

  ssize_t bytes_read = ::read(g_fd, buffer, (size_t)capacity);
  if (bytes_read < 0 && (errno == EAGAIN || errno == EINTR)) {
    return 0;
  }
  if (bytes_read < 0) {
    syserr("read failed");
    return -1;
  }

  return (int)bytes_read;
}

bool write_all(const char* buffer, int size)
{
  if (g_fd < 0 || size < 0) {
    return false;
  }

  int offset = 0;
  while (offset < size) {
    ssize_t bytes_written =
      ::write(g_fd, buffer + offset, (size_t)(size - offset));
    if (bytes_written > 0) {
      offset += (int)bytes_written;
      continue;
    }
    if (bytes_written == 0) {
      g_error = "write returned zero bytes";
      return false;
    }
    if (errno == EINTR) {
      continue;
    }
    if (errno == EAGAIN || errno == EWOULDBLOCK) {
      pollfd descriptor{g_fd, POLLOUT, 0};
      int result;
      do {
        result = poll(&descriptor, 1, 1000);
      } while (result < 0 && errno == EINTR);

      if (result > 0 && (descriptor.revents & POLLOUT)) {
        continue;
      }

      g_error = "serial write timeout";
      return false;
    }

    syserr("write failed");
    return false;
  }

  return true;
}

void close_port()
{
  if (g_fd >= 0) {
    ::close(g_fd);
    g_fd = -1;
  }
}

std::string port_error()
{
  return g_error;
}

#endif
