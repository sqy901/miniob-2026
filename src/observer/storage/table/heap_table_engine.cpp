/* Copyright (c) 2021 Xie Meiyi(xiemeiyi@hust.edu.cn) and OceanBase and/or its affiliates. All rights reserved.
miniob is licensed under Mulan PSL v2.
You can use this software according to the terms and conditions of the Mulan PSL v2.
You may obtain a copy of Mulan PSL v2 at:
         http://license.coscl.org.cn/MulanPSL2
THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND,
EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
See the Mulan PSL v2 for more details. */

#include "storage/table/heap_table_engine.h"
#include "storage/record/heap_record_scanner.h"
#include "common/log/log.h"
#include "storage/index/bplus_tree_index.h"
#include "storage/common/meta_util.h"
#include "storage/db/db.h"


HeapTableEngine::~HeapTableEngine()
{
  if (record_handler_ != nullptr) {
    delete record_handler_;
    record_handler_ = nullptr;
  }

  if (data_buffer_pool_ != nullptr) {
    data_buffer_pool_->close_file();
    data_buffer_pool_ = nullptr;
  }

  for (vector<Index *>::iterator it = indexes_.begin(); it != indexes_.end(); ++it) {
    Index *index = *it;
    delete index;
  }
  indexes_.clear();

  LOG_INFO("Table has been closed: %s", table_meta_->name());
}
RC HeapTableEngine::insert_record(Record &record, const RID *ignore_rid)
{
  RC rc = RC::SUCCESS;
  rc    = record_handler_->insert_record(record.data(), table_meta_->record_size(), &record.rid());
  if (rc != RC::SUCCESS) {
    LOG_ERROR("Insert record failed. table name=%s, rc=%s", table_meta_->name(), strrc(rc));
    return rc;
  }

  rc = insert_entry_of_indexes(record.data(), record.rid(), ignore_rid);
  if (rc != RC::SUCCESS) {  // 可能出现了键值重复
    RC rc2 = record_handler_->delete_record(&record.rid());
    if (rc2 != RC::SUCCESS) {
      LOG_PANIC("Failed to rollback record data when insert index entries failed. table name=%s, rc=%d:%s",
                table_meta_->name(), rc2, strrc(rc2));
    }
  }
  return rc;
}

RC HeapTableEngine::insert_chunk(const Chunk& chunk)
{
  RC rc = RC::SUCCESS;
  rc    = record_handler_->insert_chunk(chunk, table_meta_->record_size());
  if (rc != RC::SUCCESS) {
    LOG_ERROR("Insert chunk failed. table name=%s, rc=%s", table_meta_->name(), strrc(rc));
    return rc;
  }

  // TODO: insert chunk support update index
  return rc;
}

RC HeapTableEngine::visit_record(const RID &rid, function<bool(Record &)> visitor)
{
  return record_handler_->visit_record(rid, visitor);
}

RC HeapTableEngine::update_record_with_trx(const Record &old_record, const Record &new_record, Trx *)
{
  if (old_record.len() != table_meta_->record_size() || new_record.len() != old_record.len()) {
    return RC::INVALID_ARGUMENT;
  }
  const RID &rid = old_record.rid();
  vector<Index *> changed;
  for (Index *index : indexes_) {
    for (const string &name : index->index_meta().fields()) {
      const FieldMeta *field = table_meta_->field(name.c_str());
      if (field == nullptr) {
        return RC::INTERNAL;
      }
      const bool old_null = table_meta_->field_is_null(old_record.data(), *field);
      const bool new_null = table_meta_->field_is_null(new_record.data(), *field);
      if (old_null != new_null || (!old_null &&
          memcmp(old_record.data() + field->offset(), new_record.data() + field->offset(), field->len()) != 0)) {
        changed.push_back(index);
        break;
      }
    }
  }

  size_t removed = 0, inserted = 0;
  auto restore_indexes = [&]() {
    RC result = RC::SUCCESS;
    while (inserted > 0) {
      RC rc = changed[--inserted]->delete_entry(new_record.data(), &rid);
      if (OB_FAIL(rc)) {
        result = rc;
      }
    }
    while (removed > 0) {
      RC rc = changed[--removed]->insert_entry(old_record.data(), &rid);
      if (OB_FAIL(rc)) {
        result = rc;
      }
    }
    return result;
  };

  RC rc = RC::SUCCESS;
  for (; removed < changed.size(); removed++) {
    rc = changed[removed]->delete_entry(old_record.data(), &rid);
    if (OB_FAIL(rc)) {
      break;
    }
  }
  if (OB_SUCC(rc)) {
    for (; inserted < changed.size(); inserted++) {
      rc = changed[inserted]->insert_entry(new_record.data(), &rid);
      if (OB_FAIL(rc)) {
        break;
      }
    }
  }
  if (OB_SUCC(rc)) {
    // visit_record writes an owned copy through the page handler and WAL.
    rc = record_handler_->visit_record(rid, [&](Record &record) {
      memcpy(record.data(), new_record.data(), record.len());
      return true;
    });
  }
  if (OB_FAIL(rc)) {
    RC undo_rc = restore_indexes();
    if (OB_FAIL(undo_rc)) {
      LOG_PANIC("failed to restore indexes after update: %s", strrc(undo_rc));
      return undo_rc;
    }
  }
  return rc;
}

RC HeapTableEngine::get_record(const RID &rid, Record &record)
{
  RC rc = record_handler_->get_record(rid, record);
  if (rc != RC::SUCCESS) {
    LOG_WARN("failed to visit record. rid=%s, table=%s, rc=%s", rid.to_string().c_str(), table_meta_->name(), strrc(rc));
    return rc;
  }

  return rc;
}

RC HeapTableEngine::delete_record(const Record &record)
{
  RC rc = RC::SUCCESS;
  for (Index *index : indexes_) {
    rc = index->delete_entry(record.data(), &record.rid());
    ASSERT(RC::SUCCESS == rc, 
           "failed to delete entry from index. table name=%s, index name=%s, rid=%s, rc=%s",
           table_meta_->name(), index->index_meta().name(), record.rid().to_string().c_str(), strrc(rc));
  }
  rc = record_handler_->delete_record(&record.rid());
  return rc;
}

RC HeapTableEngine::get_record_scanner(RecordScanner *&scanner, Trx *trx, ReadWriteMode mode)
{
  scanner = new HeapRecordScanner(table_, *data_buffer_pool_, trx, db_->log_handler(), mode, nullptr);
  RC rc = scanner->open_scan();
  if (rc != RC::SUCCESS) {
    LOG_ERROR("failed to open scanner. rc=%s", strrc(rc));
  }
  return rc;
}

RC HeapTableEngine::get_chunk_scanner(ChunkFileScanner &scanner, Trx *trx, ReadWriteMode mode)
{
  RC rc = scanner.open_scan_chunk(table_, *data_buffer_pool_, db_->log_handler(), mode);
  if (rc != RC::SUCCESS) {
    LOG_ERROR("failed to open scanner. rc=%s", strrc(rc));
  }
  return rc;
}

RC HeapTableEngine::create_index(
    Trx *trx, const vector<const FieldMeta *> &fields, const char *index_name, bool unique)
{
  if (common::is_blank(index_name) || fields.empty()) {
    return RC::INVALID_ARGUMENT;
  }
  if (find_index(index_name) != nullptr) {
    return RC::SCHEMA_INDEX_NAME_REPEAT;
  }
  IndexMeta meta;
  RC rc = meta.init(index_name, fields, unique);
  if (OB_FAIL(rc)) {
    return rc;
  }

  auto index = make_unique<BplusTreeIndex>();
  const string index_file = table_index_file(db_->path().c_str(), table_meta_->name(), index_name);
  rc = index->create(table_, index_file.c_str(), meta, *fields.front());
  if (OB_FAIL(rc)) {
    return rc;
  }
  const string meta_file = table_meta_file(db_->path().c_str(), table_meta_->name());
  const string tmp_file = meta_file + ".tmp";
  auto populate_and_publish = [&]() -> RC {
    RecordScanner *raw_scanner = nullptr;
    RC result = get_record_scanner(raw_scanner, trx, ReadWriteMode::READ_ONLY);
    unique_ptr<RecordScanner> scanner(raw_scanner);
    if (OB_FAIL(result)) {
      return result;
    }
    Record record;
    while (OB_SUCC(result = scanner->next(record))) {
      result = index->insert_entry(record.data(), &record.rid());
      if (OB_FAIL(result)) {
        break;
      }
    }
    scanner->close_scan();
    scanner.reset();
    if (result != RC::RECORD_EOF) {
      return result;
    }
    result = index->sync();
    if (OB_FAIL(result)) {
      return result;
    }

    TableMeta new_meta(*table_meta_);
    result = new_meta.add_index(meta);
    if (OB_FAIL(result)) {
      return result;
    }
    fstream fs(tmp_file, ios_base::out | ios_base::binary | ios_base::trunc);
    if (!fs.is_open()) {
      return RC::IOERR_OPEN;
    }
    if (new_meta.serialize(fs) < 0) {
      return RC::IOERR_WRITE;
    }
    fs.flush();
    if (!fs.good()) {
      return RC::IOERR_WRITE;
    }
    fs.close();
    if (rename(tmp_file.c_str(), meta_file.c_str()) != 0) {
      return RC::IOERR_WRITE;
    }
    table_meta_->swap(new_meta);
    indexes_.push_back(index.release());
    return RC::SUCCESS;
  };
  rc = populate_and_publish();
  if (OB_FAIL(rc)) {
    // Duplicate existing data must leave neither an active index nor an
    // orphan file that prevents retrying CREATE INDEX with the same name.
    index.reset();
    remove(index_file.c_str());
    remove(tmp_file.c_str());
    // The failed build may already have emitted physical WAL. Advance the
    // checkpoint after flushing live tables so recovery never replays entries
    // for the discarded index file.
    RC cleanup_rc = db_->sync();
    if (OB_FAIL(cleanup_rc)) {
      return cleanup_rc;
    }
  }
  return rc;
}

RC HeapTableEngine::insert_entry_of_indexes(const char *record, const RID &rid, const RID *ignore_rid)
{
  for (size_t i = 0; i < indexes_.size(); i++) {
    RC rc = indexes_[i]->insert_entry(record, &rid, ignore_rid);
    if (OB_FAIL(rc)) {
      // Undo only indexes that were actually inserted. A missing entry in a
      // later index must not interrupt cleanup of an earlier successful one.
      while (i > 0) {
        RC undo_rc = indexes_[--i]->delete_entry(record, &rid);
        if (OB_FAIL(undo_rc)) {
          LOG_PANIC("failed to undo index insert: %s", strrc(undo_rc));
          return undo_rc;
        }
      }
      return rc;
    }
  }
  return RC::SUCCESS;
}

RC HeapTableEngine::sync()
{
  RC rc = RC::SUCCESS;
  for (Index *index : indexes_) {
    rc = index->sync();
    if (rc != RC::SUCCESS) {
      LOG_ERROR("Failed to flush index's pages. table=%s, index=%s, rc=%d:%s",
          table_meta_->name(),
          index->index_meta().name(),
          rc,
          strrc(rc));
      return rc;
    }
  }

  rc = data_buffer_pool_->flush_all_pages();
  LOG_INFO("Sync table over. table=%s", table_meta_->name());
  return rc;
}

Index *HeapTableEngine::find_index(const char *index_name) const
{
  for (Index *index : indexes_) {
    if (0 == strcmp(index->index_meta().name(), index_name)) {
      return index;
    }
  }
  return nullptr;
}
Index *HeapTableEngine::find_index_by_field(const char *field_name) const
{
  const IndexMeta *index_meta = table_meta_->find_index_by_field(field_name);
  if (index_meta != nullptr) {
    return this->find_index(index_meta->name());
  }
  return nullptr;
}

RC HeapTableEngine::init()
{
  string data_file = table_data_file(db_->path().c_str(), table_meta_->name());

  BufferPoolManager &bpm = db_->buffer_pool_manager();
  RC                 rc  = bpm.open_file(db_->log_handler(), data_file.c_str(), data_buffer_pool_);
  if (rc != RC::SUCCESS) {
    LOG_ERROR("Failed to open disk buffer pool for file:%s. rc=%d:%s", data_file.c_str(), rc, strrc(rc));
    return rc;
  }

  record_handler_ = new RecordFileHandler(table_meta_->storage_format());

  rc = record_handler_->init(*data_buffer_pool_, db_->log_handler(), table_meta_, table_->lob_handler_);
  if (rc != RC::SUCCESS) {
    LOG_ERROR("Failed to init record handler. rc=%s", strrc(rc));
    delete record_handler_;
    record_handler_ = nullptr;
    return rc;
  }

  return rc;
}

RC HeapTableEngine::open()
{
  RC rc = RC::SUCCESS;
  init();
  const int index_num = table_meta_->index_num();
  for (int i = 0; i < index_num; i++) {
    const IndexMeta *index_meta = table_meta_->index(i);
    const FieldMeta *field_meta = table_meta_->field(index_meta->field());
    if (field_meta == nullptr) {
      LOG_ERROR("Found invalid index meta info which has a non-exists field. table=%s, index=%s, field=%s",
                table_meta_->name(), index_meta->name(), index_meta->field());
      // skip cleanup
      //  do all cleanup action in destructive Table function
      return RC::INTERNAL;
    }

    BplusTreeIndex *index      = new BplusTreeIndex();
    string          index_file = table_index_file(db_->path().c_str(), table_meta_->name(), index_meta->name());

    rc = index->open(table_, index_file.c_str(), *index_meta, *field_meta);
    if (rc != RC::SUCCESS) {
      delete index;
      LOG_ERROR("Failed to open index. table=%s, index=%s, file=%s, rc=%s",
                table_meta_->name(), index_meta->name(), index_file.c_str(), strrc(rc));
      // skip cleanup
      //  do all cleanup action in destructive Table function.
      return rc;
    }
    indexes_.push_back(index);
  }
  return rc;
}
