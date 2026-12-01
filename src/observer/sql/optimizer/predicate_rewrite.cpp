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
// Created by Wangyunlai on 2022/12/29.
//

#include "sql/optimizer/predicate_rewrite.h"
#include "sql/operator/logical_operator.h"

RC PredicateRewriteRule::rewrite(unique_ptr<LogicalOperator> &oper, bool &change_made)
{
  vector<unique_ptr<LogicalOperator>> &child_opers = oper->children();
  if (child_opers.size() != 1) {
    return RC::SUCCESS;
  }

  auto &child_oper = child_opers.front();
  if (child_oper->type() != LogicalOperatorType::PREDICATE) {
    return RC::SUCCESS;
  }

  vector<unique_ptr<Expression>> &expressions = child_oper->expressions();
  if (expressions.size() != 1) {
    return RC::SUCCESS;
  }

  unique_ptr<Expression> &expr = expressions.front();
  if (expr->type() != ExprType::VALUE) {
    return RC::SUCCESS;
  }

  auto value_expr = static_cast<ValueExpr *>(expr.get());
  if (!value_expr->get_value().get_boolean()) {
    // Keep a real zero-row input for the parent. In particular, a scalar
    // aggregate over a false predicate must still emit one output row.
    return RC::SUCCESS;
  }

  vector<unique_ptr<LogicalOperator>> grand_child_opers;
  grand_child_opers.swap(child_oper->children());
  child_opers.clear();
  for (auto &grand_child_oper : grand_child_opers) {
    oper->add_child(std::move(grand_child_oper));
  }

  change_made = true;
  return RC::SUCCESS;
}
