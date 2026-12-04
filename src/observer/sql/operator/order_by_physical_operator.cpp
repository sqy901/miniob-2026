/* Copyright (c) 2021 OceanBase and/or its affiliates. All rights reserved.
miniob is licensed under Mulan PSL v2.
You can use this software according to the terms and conditions of the Mulan PSL v2.
You may obtain a copy of Mulan PSL v2 at:
         http://license.coscl.org.cn/MulanPSL2
THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND,
EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
See the Mulan PSL v2 for more details. */

#include "sql/operator/order_by_physical_operator.h"

#include <algorithm>

RC OrderByPhysicalOperator::open(Trx *trx)
{
  rows_.clear();
  next_row_ = 0;

  PhysicalOperator &child = *children_.front();
  RC rc = child.open(trx);
  if (OB_FAIL(rc)) {
    return rc;
  }

  while (OB_SUCC(rc = child.next())) {
    const Tuple *tuple = child.current_tuple();
    if (tuple == nullptr) {
      return RC::INTERNAL;
    }

    // Child tuples refer to the current record. Copy the values and their
    // specs before advancing so projection can still resolve qualified fields.
    SortRow row;
    rc = ValueListTuple::make(*tuple, row.tuple);
    if (OB_FAIL(rc)) {
      return rc;
    }
    row.keys.reserve(items_.size());
    for (const OrderByItem &item : items_) {
      Value value;
      rc = item.expression->get_value(*tuple, value);
      if (OB_FAIL(rc)) {
        return rc;
      }
      row.keys.push_back(std::move(value));
    }
    rows_.push_back(std::move(row));
  }
  if (rc != RC::RECORD_EOF) {
    return rc;
  }

  // NULL sorts before non-NULL in ASC and after it in DESC. Evaluate
  // expressions above so the comparator is pure and cannot lose an RC.
  std::stable_sort(rows_.begin(), rows_.end(), [this](const SortRow &left, const SortRow &right) {
    for (size_t i = 0; i < items_.size(); ++i) {
      const int comparison = left.keys[i].compare_for_ordering(right.keys[i]);
      if (comparison != 0) {
        return items_[i].ascending ? comparison < 0 : comparison > 0;
      }
    }
    return false;
  });

  return RC::SUCCESS;
}

RC OrderByPhysicalOperator::next()
{
  if (next_row_ >= rows_.size()) {
    return RC::RECORD_EOF;
  }
  ++next_row_;
  return RC::SUCCESS;
}

RC OrderByPhysicalOperator::close()
{
  rows_.clear();
  next_row_ = 0;
  return children_.front()->close();
}

Tuple *OrderByPhysicalOperator::current_tuple()
{
  return next_row_ == 0 ? nullptr : &rows_[next_row_ - 1].tuple;
}
