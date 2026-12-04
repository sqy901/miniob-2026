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
// Created by Wangyunlai on 2022/12/08.
//

#include "sql/operator/logical_operator.h"

LogicalOperator::~LogicalOperator() {}

void LogicalOperator::add_child(unique_ptr<LogicalOperator> oper) {
  children_.emplace_back(std::move(oper));
}
void LogicalOperator::add_expressions(unique_ptr<Expression> expr) { expressions_.emplace_back(std::move(expr)); }
bool LogicalOperator::supports_chunk() const
{
  switch (type()) {
    case LogicalOperatorType::TABLE_GET:
    case LogicalOperatorType::PROJECTION:
    case LogicalOperatorType::GROUP_BY:
    case LogicalOperatorType::EXPLAIN:
      for (const auto &child : children_) {
        if (!child->supports_chunk()) {
          return false;
        }
      }
      return true;
    default:
      return false;
  }
}

void LogicalOperator::generate_general_child()
{
  for (auto &child : children_) {
    general_children_.push_back(child.get());
    child->generate_general_child();
  }
}

