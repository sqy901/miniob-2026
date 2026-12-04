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
// Created by WangYunlai on 2022/12/30.
//

#include "sql/operator/nested_loop_join_physical_operator.h"

NestedLoopJoinPhysicalOperator::NestedLoopJoinPhysicalOperator(vector<unique_ptr<Expression>> predicates)
    : predicates_(std::move(predicates))
{}

RC NestedLoopJoinPhysicalOperator::open(Trx *trx)
{
  if (children_.size() != 2) {
    return RC::INTERNAL;
  }

  left_ = children_[0].get();
  right_ = children_[1].get();
  right_open_ = false;
  trx_ = trx;
  return left_->open(trx);
}

RC NestedLoopJoinPhysicalOperator::next()
{
  while (true) {
    if (!right_open_) {
      RC rc = left_->next();
      if (OB_FAIL(rc)) {
        return rc;
      }

      Tuple *left_tuple = left_->current_tuple();
      if (left_tuple == nullptr) {
        return RC::INTERNAL;
      }
      joined_tuple_.set_left(left_tuple);

      right_open_ = true;
      rc = right_->open(trx_);
      if (OB_FAIL(rc)) {
        return rc;
      }
    }

    RC rc = right_->next();
    if (rc == RC::RECORD_EOF) {
      rc = right_->close();
      right_open_ = false;
      if (OB_FAIL(rc)) {
        return rc;
      }
      continue;
    }
    if (OB_FAIL(rc)) {
      return rc;
    }

    Tuple *right_tuple = right_->current_tuple();
    if (right_tuple == nullptr) {
      return RC::INTERNAL;
    }
    joined_tuple_.set_right(right_tuple);

    // Evaluate ON on this pair before passing it to later joins or WHERE.
    bool matched = true;
    for (const auto &predicate : predicates_) {
      Value value;
      rc = predicate->get_value(joined_tuple_, value);
      if (OB_FAIL(rc)) {
        return rc;
      }
      if (!value.get_boolean()) {
        matched = false;
        break;
      }
    }
    if (matched) {
      return RC::SUCCESS;
    }
  }
}

RC NestedLoopJoinPhysicalOperator::close()
{
  RC rc = left_->close();
  if (right_open_) {
    RC right_rc = right_->close();
    right_open_ = false;
    if (OB_SUCC(rc)) {
      rc = right_rc;
    }
  }
  return rc;
}

Tuple *NestedLoopJoinPhysicalOperator::current_tuple() { return &joined_tuple_; }
