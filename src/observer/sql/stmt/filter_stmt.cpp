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
// Created by Wangyunlai on 2022/5/22.
//

#include "sql/stmt/filter_stmt.h"
#include "common/lang/string.h"
#include "common/log/log.h"
#include "common/sys/rc.h"
#include "storage/db/db.h"
#include "storage/table/table.h"
#include "sql/parser/expression_binder.h"
#include "sql/expr/expression_iterator.h"

FilterStmt::~FilterStmt()
{
  for (FilterUnit *unit : filter_units_) {
    delete unit;
  }
  filter_units_.clear();
}

RC FilterStmt::create(Db *db, Table *default_table, unordered_map<string, Table *> *tables,
    ConditionSqlNode *conditions, int condition_num, FilterStmt *&stmt,
    const BinderContext *outer_context)
{
  RC rc = RC::SUCCESS;
  stmt  = nullptr;

  FilterStmt *tmp_stmt = new FilterStmt();
  for (int i = 0; i < condition_num; i++) {
    FilterUnit *filter_unit = nullptr;

    rc = create_filter_unit(db, default_table, tables, conditions[i], filter_unit, outer_context);
    if (rc != RC::SUCCESS) {
      delete tmp_stmt;
      LOG_WARN("failed to create filter unit. condition index=%d", i);
      return rc;
    }
    if (filter_unit->has_outer_ref()) {
      tmp_stmt->has_outer_ref_ = true;
    }
    tmp_stmt->filter_units_.push_back(filter_unit);
  }

  stmt = tmp_stmt;
  return rc;
}

RC FilterStmt::create_filter_unit(Db *db, Table *default_table, unordered_map<string, Table *> *tables,
  ConditionSqlNode &condition, FilterUnit *&filter_unit, const BinderContext *outer_context)
{
  RC rc = RC::SUCCESS;

  CompOp comp = condition.comp;
  if (comp < EQUAL_TO || comp >= NO_OP) {
    LOG_WARN("invalid compare operator : %d", comp);
    return RC::INVALID_ARGUMENT;
  }

  if (condition.left_expr == nullptr || condition.right_expr == nullptr) {
    LOG_WARN("null expression in filter condition");
    return RC::INVALID_ARGUMENT;
  }
  if (condition.left_expr->type() == ExprType::STAR || condition.right_expr->type() == ExprType::STAR) {
    LOG_WARN("star expression is not allowed in filter condition");
    return RC::INVALID_ARGUMENT;
  }

  BinderContext binder_context(db, outer_context);
  if (tables != nullptr && !tables->empty()) {
    for (const auto &pair : *tables) {
      binder_context.add_table(pair.second);
    }
  } else if (default_table != nullptr) {
    binder_context.add_table(default_table);
  }

  ExpressionBinder binder(binder_context);

  vector<unique_ptr<Expression>> bound_left;
  rc = binder.bind_expression(condition.left_expr, bound_left);
  if (OB_FAIL(rc)) {
    LOG_WARN("failed to bind left expression in filter");
    return rc;
  }
  if (bound_left.size() != 1) {
    return RC::INVALID_ARGUMENT;
  }

  vector<unique_ptr<Expression>> bound_right;
  rc = binder.bind_expression(condition.right_expr, bound_right);
  if (OB_FAIL(rc)) {
    LOG_WARN("failed to bind right expression in filter");
    return rc;
  }
  if (bound_right.size() != 1) {
    return RC::INVALID_ARGUMENT;
  }

  function<RC(unique_ptr<Expression> &)> reject_aggregation = [&](unique_ptr<Expression> &expr) -> RC {
    if (expr->type() == ExprType::AGGREGATION) {
      LOG_WARN("aggregation is not allowed in filter condition");
      return RC::INVALID_ARGUMENT;
    }
    return ExpressionIterator::iterate_child_expr(*expr, reject_aggregation);
  };
  if (OB_FAIL(rc = reject_aggregation(bound_left[0])) || OB_FAIL(rc = reject_aggregation(bound_right[0]))) {
    return rc;
  }

  if ((comp == IN_OP || comp == NOT_IN_OP) && bound_right[0]->type() != ExprType::SUB_QUERY) {
    LOG_WARN("right operand of IN/NOT IN must be a subquery");
    return RC::INVALID_ARGUMENT;
  }

  auto unit = make_unique<FilterUnit>();
  unit->set_comp(comp);
  unit->set_left(std::move(bound_left[0]));
  unit->set_right(std::move(bound_right[0]));
  unit->set_has_outer_ref(binder_context.has_outer_reference());
  filter_unit = unit.release();
  return RC::SUCCESS;
}
