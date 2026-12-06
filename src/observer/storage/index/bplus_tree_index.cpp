/* Copyright (c) 2021 OceanBase and/or its affiliates. All rights reserved.
miniob is licensed under Mulan PSL v2.
You can use this software according to the terms and conditions of the Mulan PSL v2.
You may obtain a copy of Mulan PSL v2 at:
         http://license.coscl.org.cn/MulanPSL2
THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND,
EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
See the Mulan PSL v2 for more details. */

//
// Created by wangyunlai.wyl on 2021/5/19.
//

#include "storage/index/bplus_tree_index.h"
#include "common/log/log.h"
#include "storage/table/table.h"
#include "storage/db/db.h"

BplusTreeIndex::~BplusTreeIndex() noexcept { close(); }

RC BplusTreeIndex::load_fields(Table *table, const IndexMeta &meta)
{
  fields_.clear();
  for (const string &name : meta.fields()) {
    const FieldMeta *field = table->table_meta().field(name.c_str());
    if (field == nullptr) {
      return RC::SCHEMA_FIELD_NOT_EXIST;
    }
    fields_.push_back(*field);
  }
  if (fields_.empty() || fields_.size() > IndexFileHeader::MAX_FIELDS) {
    return RC::INVALID_ARGUMENT;
  }
  return Index::init(meta, fields_.front());
}

RC BplusTreeIndex::create(Table *table, const char *file_name, const IndexMeta &index_meta, const FieldMeta &field_meta)
{
  if (inited_) {
    return RC::RECORD_OPENNED;
  }
  RC rc = load_fields(table, index_meta);
  if (OB_FAIL(rc)) {
    return rc;
  }
  vector<IndexKeyPart> parts;
  int length = field_meta.len();
  AttrType type = field_meta.type();
  if (fields_.size() > 1) {
    type = AttrType::UNDEFINED; // Composite keys are compared through their typed descriptors.
    length = 0;
    for (const FieldMeta &field : fields_) {
      parts.push_back({field.type(), field.len()});
      length += field.len() + 1; // Per-component NULL flag, followed by its fixed-size payload.
    }
  }
  if (calc_internal_page_capacity(length) < 3 || calc_leaf_page_capacity(length) < 3) {
    return RC::INVALID_ARGUMENT;
  }
  rc = index_handler_.create(table->db()->log_handler(), table->db()->buffer_pool_manager(),
      file_name, type, length, -1, -1, parts);
  if (OB_FAIL(rc)) {
    return rc;
  }
  inited_ = true;
  table_ = table;
  return RC::SUCCESS;
}

RC BplusTreeIndex::open(Table *table, const char *file_name, const IndexMeta &index_meta, const FieldMeta &field_meta)
{
  if (inited_) {
    return RC::RECORD_OPENNED;
  }
  RC rc = load_fields(table, index_meta);
  if (OB_FAIL(rc)) {
    return rc;
  }
  rc = index_handler_.open(table->db()->log_handler(), table->db()->buffer_pool_manager(), file_name);
  if (OB_FAIL(rc)) {
    return rc;
  }
  if ((fields_.size() > 1) != !index_handler_.file_header().key_parts().empty()) {
    index_handler_.close();
    return RC::INTERNAL;
  }
  inited_ = true;
  table_ = table;
  return RC::SUCCESS;
}

RC BplusTreeIndex::close()
{
  if (inited_) {
    LOG_INFO("Begin to close index, index:%s, field:%s", index_meta_.name(), index_meta_.field());
    index_handler_.close();
    inited_ = false;
  }
  LOG_INFO("Successfully close index.");
  return RC::SUCCESS;
}

string BplusTreeIndex::make_key(const char *record, bool &has_null) const
{
  has_null = false;
  string key;
  for (const FieldMeta &field : fields_) {
    const bool is_null = table_->table_meta().field_is_null(record, field);
    has_null |= is_null;
    if (fields_.size() > 1) {
      key.push_back(is_null ? 0 : 1);
    }
    key.append(is_null ? string(field.len(), '\0') : string(record + field.offset(), field.len()));
  }
  return key;
}

RC BplusTreeIndex::check_unique(const char *record, const string &key, const RID *ignore_rid)
{
  list<RID> matches;
  int key_len = fields_.size() == 1 && fields_.front().type() == AttrType::CHARS
      ? static_cast<int>(strnlen(key.c_str(), key.size())) : static_cast<int>(key.size());
  RC rc = index_handler_.get_entry(key.c_str(), key_len, matches);
  if (OB_FAIL(rc)) {
    return rc;
  }
  const auto trx_fields = table_->table_meta().trx_fields();
  for (const RID &rid : matches) {
    if (ignore_rid != nullptr && RID::compare(&rid, ignore_rid) == 0) {
      continue; // An MVCC UPDATE replaces this row with a new version.
    }
    Record existing;
    rc = table_->get_record(rid, existing);
    if (OB_FAIL(rc)) {
      return rc;
    }
    if (trx_fields.size() >= 2) {
      int32_t begin, end, current_begin;
      memcpy(&begin, existing.data() + trx_fields[0].offset(), sizeof(begin));
      memcpy(&end, existing.data() + trx_fields[1].offset(), sizeof(end));
      memcpy(&current_begin, record + trx_fields[0].offset(), sizeof(current_begin));
      // Committed historical versions and this transaction's deleted versions
      // do not reserve a unique key. Another transaction's pending write does.
      if ((end > 0 && end != INT32_MAX) || (current_begin < 0 && end == current_begin)) {
        continue;
      }
      if ((begin < 0 && begin != current_begin) || (end < 0 && end != current_begin)) {
        return RC::LOCKED_CONCURRENCY_CONFLICT;
      }
    }
    return RC::RECORD_DUPLICATE_KEY;
  }
  return RC::SUCCESS;
}

RC BplusTreeIndex::insert_entry(const char *record, const RID *rid, const RID *ignore_rid)
{
  bool has_null;
  string key = make_key(record, has_null);
  // Legacy single-field indexes omit NULL. Composite indexes retain NULL
  // components so a non-NULL leading field can still use a prefix scan.
  if (fields_.size() == 1 && has_null) {
    return RC::SUCCESS;
  }
  std::unique_lock<std::mutex> lock(unique_mutex_, std::defer_lock);
  if (index_meta_.unique() && !has_null) {
    lock.lock();
    RC rc = check_unique(record, key, ignore_rid);
    if (OB_FAIL(rc)) {
      return rc;
    }
  }
  return index_handler_.insert_entry(key.data(), rid);
}

RC BplusTreeIndex::delete_entry(const char *record, const RID *rid)
{
  bool has_null;
  string key = make_key(record, has_null);
  if (fields_.size() == 1 && has_null) {
    return RC::SUCCESS;
  }
  return index_handler_.delete_entry(key.data(), rid);
}

string BplusTreeIndex::prefix_bound(const char *key, int length, bool lower, bool &inclusive) const
{
  string result(index_handler_.file_header().attr_length, '\0');
  result[0] = 1;
  const FieldMeta &first = fields_.front();
  memcpy(&result[1], key, min(length, first.len()));
  if (first.type() == AttrType::CHARS && length > first.len()) {
    // A longer string sorts after its stored, fixed-size prefix.
    inclusive = !lower;
  }
  int offset = 1 + first.len();
  const char sentinel = (lower == inclusive) ? 0 : 2;
  for (size_t i = 1; i < fields_.size(); i++) {
    result[offset] = sentinel;
    offset += fields_[i].len() + 1;
  }
  return result;
}

namespace {
class EmptyIndexScanner : public IndexScanner
{
public:
  RC next_entry(RID *) override { return RC::RECORD_EOF; }
  RC destroy() override { delete this; return RC::SUCCESS; }
};
}

IndexScanner *BplusTreeIndex::create_scanner(
    const char *left_key, int left_len, bool left_inclusive, const char *right_key, int right_len, bool right_inclusive)
{
  string left, right;
  if (fields_.size() > 1) {
    if (left_key != nullptr) {
      left = prefix_bound(left_key, left_len, true, left_inclusive);
      left_key = left.data();
      left_len = left.size();
    }
    if (right_key != nullptr) {
      right = prefix_bound(right_key, right_len, false, right_inclusive);
      right_key = right.data();
      right_len = right.size();
    }
    if (left_key && right_key) {
      AttrComparator compare;
      compare.init(AttrType::UNDEFINED, left_len, index_handler_.file_header().key_parts());
      int result = compare(left_key, right_key);
      if (result > 0 || (result == 0 && (!left_inclusive || !right_inclusive))) {
        return new EmptyIndexScanner;
      }
    }
  }
  auto *scanner = new BplusTreeIndexScanner(index_handler_);
  RC rc = scanner->open(left_key, left_len, left_inclusive, right_key, right_len, right_inclusive);
  if (OB_FAIL(rc)) {
    delete scanner;
    return nullptr;
  }
  return scanner;
}

RC BplusTreeIndex::sync() { return index_handler_.sync(); }

////////////////////////////////////////////////////////////////////////////////
BplusTreeIndexScanner::BplusTreeIndexScanner(BplusTreeHandler &tree_handler) : tree_scanner_(tree_handler) {}

BplusTreeIndexScanner::~BplusTreeIndexScanner() noexcept { tree_scanner_.close(); }

RC BplusTreeIndexScanner::open(
    const char *left_key, int left_len, bool left_inclusive, const char *right_key, int right_len, bool right_inclusive)
{
  return tree_scanner_.open(left_key, left_len, left_inclusive, right_key, right_len, right_inclusive);
}

RC BplusTreeIndexScanner::next_entry(RID *rid) { return tree_scanner_.next_entry(*rid); }

RC BplusTreeIndexScanner::destroy()
{
  delete this;
  return RC::SUCCESS;
}
