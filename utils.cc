/*
 * utils.cc
 * Copyright (C) 2022 youfa.song <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

#include "utils.h"

#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <array>
#include <cstdio>
#include <string>

namespace ave {
namespace base {

std::string nameForFd(int fd) {
  constexpr size_t kSize = 256;
  std::array<char, kSize> buffer{};
  std::string result;
  snprintf(buffer.data(), buffer.size(), "/proc/%d/fd/%d", getpid(), fd);
  struct stat s{};
  if (lstat(buffer.data(), &s) == 0) {
    if ((s.st_mode & S_IFMT) == S_IFLNK) {
      std::array<char, kSize> linkto{};
      const ssize_t len = readlink(buffer.data(), linkto.data(), linkto.size());
      if (len > 0) {
        if (len > 255) {
          linkto[252] = '.';
          linkto[253] = '.';
          linkto[254] = '.';
          linkto[255] = 0;
        } else {
          linkto[static_cast<size_t>(len)] = 0;
        }
        result.append(linkto.data());
      }
    } else {
      result.append("unexpected type for ");
      result.append(buffer.data());
    }
  } else {
    result.append("couldn't open ");
    result.append(buffer.data());
  }
  return result;
}

}  // namespace base
} /* namespace ave */
