#pragma once

#include <string>

bool open_port(const std::string& name);
int read_port(char* buf, int capacity); // >0 bytes, 0 timeout, -1 error
bool write_all(const char* buf, int size);
void close_port();
std::string port_error();
