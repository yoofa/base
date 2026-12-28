/*
 * data_source.h
 * Copyright (C) 2022 youfa.song <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

#ifndef DATA_SOURCE_H
#define DATA_SOURCE_H

#include <string>
#include <utility>

#include "data_source_base.h"

namespace ave {
namespace base {
class DataSource : public DataSourceBase {
 public:
  virtual std::string GetUri() { return {}; }

  bool GetUri(char* uri, size_t size) override {
    int ret = snprintf(uri, size, "%s", GetUri().c_str());
    return ret >= 0 && std::cmp_less(ret, size);
  }

  virtual std::string GetMimeType() { return {"application/octet-stream"}; }

  // Suppress speculative reads only. Explicit reads must still complete.
  virtual void SetPrefetchEnabled(bool /*enabled*/) {}
};
}  // namespace base
}  // namespace ave

#endif /* !DATA_SOURCE_H */
