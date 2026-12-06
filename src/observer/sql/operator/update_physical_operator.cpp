/* Copyright (c) 2021 OceanBase and/or its affiliates. All rights reserved.
miniob is licensed under Mulan PSL v2.
You can use this software according to the terms and conditions of the Mulan PSL v2.
You may obtain a copy of Mulan PSL v2 at:
         http://license.coscl.org.cn/MulanPSL2
THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND,
EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
See the Mulan PSL v2 for more details. */

#include "sql/operator/update_physical_operator.h"

#include "sql/expr/tuple.h"
#include "storage/table/table.h"
#include "storage/trx/trx.h"

RC UpdatePhysicalOperator::open(Trx *trx)
{
  result_ = execute(trx);
  return result_;
}

RC UpdatePhysicalOperator::execute(Trx *trx)
{
  if (children_.size() != 1 || trx == nullptr) {
    return RC::INTERNAL;
  }
  auto &child = *children_.front();
  RC rc = child.open(trx);
  if (OB_FAIL(rc)) {
    child.close();
    return rc;
  }

  // Own every row image and finish scanning before changing any index key.
  // Otherwise an index scan may encounter newly updated rows a second time.
  vector<Record> old_rows, new_rows;
  while (OB_SUCC(rc = child.next())) {
    auto *tuple = dynamic_cast<RowTuple *>(child.current_tuple());
    if (tuple == nullptr) {
      rc = RC::INTERNAL;
      break;
    }
    Record old_row;
    rc = old_row.copy_data(tuple->record().data(), tuple->record().len());
    if (OB_FAIL(rc)) {
      break;
    }
    old_row.set_rid(tuple->record().rid());
    Record new_row;
    rc = table_->make_updated_record(old_row, field_, value_, new_row);
    if (OB_FAIL(rc)) {
      break;
    }
    old_rows.emplace_back(std::move(old_row));
    new_rows.emplace_back(std::move(new_row));
  }
  const RC close_rc = child.close();
  if (rc != RC::RECORD_EOF) {
    return rc;
  }
  if (OB_FAIL(close_rc)) {
    return close_rc;
  }

  for (size_t i = 0; i < old_rows.size(); i++) {
    rc = trx->update_record(table_, old_rows[i], new_rows[i]);
    if (OB_FAIL(rc)) {
      // VacuousTrx has no transaction undo log. Restore completed row updates.
      // MVCC uses its DELETE/INSERT log; SqlResult rolls back autocommit on error.
      if (trx->type() == TrxKit::Type::VACUOUS) {
        while (i > 0) {
          --i;
          RC undo_rc = trx->update_record(table_, new_rows[i], old_rows[i]);
          if (OB_FAIL(undo_rc)) {
            LOG_PANIC("failed to undo update: %s", strrc(undo_rc));
            return undo_rc;
          }
        }
      }
      return rc;
    }
  }
  return RC::SUCCESS;
}
