/* Copyright (c) 2021 OceanBase and/or its affiliates. All rights reserved.
miniob is licensed under Mulan PSL v2.
You can use this software according to the terms and conditions of the Mulan PSL v2.
You may obtain a copy of Mulan PSL v2 at:
         http://license.coscl.org.cn/MulanPSL2
THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND,
EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
See the Mulan PSL v2 for more details. */

#pragma once

#include "common/lang/mutex.h"
#include "common/lang/sstream.h"
#include "common/types.h"
#include "storage/persist/persist.h"
#include "common/type/attr_type.h"
#include <mutex>

// Fixed-size, pointer-free row payload; numeric members may be unaligned in a row.
struct TextReference
{
  int64_t offset = 0;
  int64_t length = 0;
};
static_assert(sizeof(TextReference) == 16, "TEXT reference must have a stable disk layout");

/**
 * @brief 管理LOB文件中的 LOB 对象
 * @ingroup RecordManager
 */
class LobFileHandler
{
public:
  LobFileHandler() {}

  ~LobFileHandler() { close_file(); }

  RC create_file(const char *file_name);

  RC open_file(const char *file_name);

  RC close_file();
  RC sync();

  RC insert_data(int64_t &offset, int64_t length, const char *data);

  RC get_data(int64_t offset, int64_t length, char *data);

private:
  PersistHandler file_;
  std::mutex mutex_;
};