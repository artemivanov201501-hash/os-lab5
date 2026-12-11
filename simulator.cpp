#include "serial.hpp"

#include <chrono>
#include <iomanip>
#include <iostream>
#include <locale>
#include <sstream>
#include <string>
#include <thread>

int main(int argc, char** argv)
{
  if (argc != 2) {
    std::cerr << "Usage: simulator <serial-port>\n";
    return 1;
  }

  if (!open_port(argv[1])) {
    std::cerr << "Cannot open port: " << port_error() << "\n";
    return 1;
  }

  for (int i = 0; i < 20; ++i) {
    double value = 20.0 + (i % 5) * 0.5;
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::fixed << std::setprecision(2) << value << "\n";

    std::string message = out.str();
    if (!write_all(message.data(), static_cast<int>(message.size()))) {
      std::cerr << "Write error: " << port_error() << "\n";
      close_port();
      return 1;
    }

    std::cout << "Sent " << message;
    std::this_thread::sleep_for(std::chrono::seconds(1));
  }

  close_port();
  std::cout << "Simulator finished (20 messages).\n";
  return 0;
}
