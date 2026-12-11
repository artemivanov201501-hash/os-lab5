#pragma once

#include <atomic>
#include <string>
#include <thread>

bool http_start(int port, const std::string& web_dir,
                std::atomic<bool>& running);
void http_join();
std::string http_error();
