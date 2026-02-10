#pragma once

#include <cstdint>
#include <chrono>

namespace mwt::util {

inline int64_t unix_ms() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

}  // namespace mwt::util

