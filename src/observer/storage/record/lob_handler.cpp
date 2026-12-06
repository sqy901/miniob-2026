/* Copyright (c) 2021 OceanBase and/or its affiliates. All rights reserved.
miniob is licensed under Mulan PSL v2.
You can use this software according to the terms and conditions of the Mulan PSL v2.
You may obtain a copy of Mulan PSL v2 at:
         http://license.coscl.org.cn/MulanPSL2
THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND,
EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
See the Mulan PSL v2 for more details. */

#include "storage/record/lob_handler.h"

RC LobFileHandler::create_file(const char *file_name)
{
  return file_.create_file(file_name);
}

RC LobFileHandler::open_file(const char *file_name)
{
  std::ifstream file(file_name);
  if (file.good()) {
    return file_.open_file(file_name);
  } else {
    return RC::FILE_NOT_EXIST;
  }
  return RC::INTERNAL;
}

RC LobFileHandler::close_file()
{
  std::lock_guard<std::mutex> lock(mutex_);
  return file_.close_file();
}

RC LobFileHandler::sync()
{
  std::lock_guard<std::mutex> lock(mutex_);
  return file_.sync();
}

RC LobFileHandler::insert_data(int64_t &offset, int64_t length, const char *data)
{
  if (length < 0 || length > MAX_TEXT_LENGTH || (length > 0 && data == nullptr)) {
    return RC::INVALID_ARGUMENT;
  }
  offset = 0;
  if (length == 0) {
    return RC::SUCCESS;
  }
  // PersistHandler uses seek + write/read; serialize these operations per file.
  std::lock_guard<std::mutex> lock(mutex_);
  int64_t written = 0;
  RC rc = file_.append(static_cast<int>(length), data, &written, &offset);
  if (OB_FAIL(rc)) {
    return rc;
  }
  if (written != length) {
    return RC::IOERR_WRITE;
  }
  // A row's WAL can reach disk immediately after this call. Its immutable
  // external payload must be durable first, including across MVCC rollback.
  return file_.sync();
}

RC LobFileHandler::get_data(int64_t offset, int64_t length, char *data)
{
  if (offset < 0 || length < 0 || length > MAX_TEXT_LENGTH || (length > 0 && data == nullptr)) {
    return RC::INVALID_ARGUMENT;
  }
  if (length == 0) {
    return RC::SUCCESS;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  int64_t read = 0;
  RC rc = file_.read_at(offset, static_cast<int>(length), data, &read);
  if (OB_FAIL(rc)) {
    return rc;
  }
  return read == length ? RC::SUCCESS : RC::IOERR_READ;
}
