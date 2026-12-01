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

#include "sql/operator/logical_operator.h"
#include "sql/parser/parse_defs.h"

class OrderByLogicalOperator : public LogicalOperator
{
public:
  explicit OrderByLogicalOperator(vector<OrderByItem> &&items) : items_(std::move(items)) {}

  LogicalOperatorType type() const override { return LogicalOperatorType::ORDER_BY; }
  OpType get_op_type() const override { return OpType::LOGICALORDERBY; }

  vector<OrderByItem> &items() { return items_; }

private:
  vector<OrderByItem> items_;
};
