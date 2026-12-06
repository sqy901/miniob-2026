/* Copyright (c) 2023 OceanBase and/or its affiliates. All rights reserved.
miniob is licensed under Mulan PSL v2.
You can use this software according to the terms and conditions of the Mulan PSL v2.
You may obtain a copy of Mulan PSL v2 at:
         http://license.coscl.org.cn/MulanPSL2
THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND,
EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
See the Mulan PSL v2 for more details. */

//
// Created by Wangyunlai on 2023/08/16.
//

#include "sql/optimizer/logical_plan_generator.h"

#include "common/log/log.h"

#include "sql/operator/calc_logical_operator.h"
#include "sql/operator/delete_logical_operator.h"
#include "sql/operator/explain_logical_operator.h"
#include "sql/operator/insert_logical_operator.h"
#include "sql/operator/join_logical_operator.h"
#include "sql/operator/logical_operator.h"
#include "sql/operator/order_by_logical_operator.h"
#include "sql/operator/predicate_logical_operator.h"
#include "sql/operator/project_logical_operator.h"
#include "sql/operator/table_get_logical_operator.h"
#include "sql/operator/group_by_logical_operator.h"

#include "sql/stmt/calc_stmt.h"
#include "sql/stmt/delete_stmt.h"
#include "sql/stmt/explain_stmt.h"
#include "sql/stmt/filter_stmt.h"
#include "sql/stmt/insert_stmt.h"
#include "sql/stmt/select_stmt.h"
#include "sql/stmt/stmt.h"
#include "sql/stmt/update_stmt.h"
#include "sql/operator/update_logical_operator.h"

#include "sql/expr/expression_iterator.h"
#include "sql/optimizer/optimizer_utils.h"

using namespace std;
using namespace common;

RC LogicalPlanGenerator::create(Stmt *stmt, unique_ptr<LogicalOperator> &logical_operator)
{
  RC rc = RC::SUCCESS;
  switch (stmt->type()) {
    case StmtType::CALC: {
      CalcStmt *calc_stmt = static_cast<CalcStmt *>(stmt);

      rc = create_plan(calc_stmt, logical_operator);
    } break;

    case StmtType::SELECT: {
      SelectStmt *select_stmt = static_cast<SelectStmt *>(stmt);

      rc = create_plan(select_stmt, logical_operator);
    } break;

    case StmtType::INSERT: {
      InsertStmt *insert_stmt = static_cast<InsertStmt *>(stmt);

      rc = create_plan(insert_stmt, logical_operator);
    } break;

    case StmtType::UPDATE: {
      rc = create_plan(static_cast<UpdateStmt *>(stmt), logical_operator);
    } break;

    case StmtType::DELETE: {
      DeleteStmt *delete_stmt = static_cast<DeleteStmt *>(stmt);

      rc = create_plan(delete_stmt, logical_operator);
    } break;

    case StmtType::EXPLAIN: {
      ExplainStmt *explain_stmt = static_cast<ExplainStmt *>(stmt);

      rc = create_plan(explain_stmt, logical_operator);
    } break;
    default: {
      rc = RC::UNIMPLEMENTED;
    }
  }
    if (OB_SUCC(rc) && logical_operator != nullptr) {
    rc = OptimizerUtils::iterate_sub_queries(*logical_operator, [&](SubQueryExpr &sub_query) -> RC {
      if (sub_query.select_stmt() != nullptr && sub_query.logical_operator() == nullptr) {
        return create(sub_query.select_stmt(), sub_query.logical_operator());
      }
      return RC::SUCCESS;
    }, true);
  }
  return rc;
}

RC LogicalPlanGenerator::create_plan(CalcStmt *calc_stmt, unique_ptr<LogicalOperator> &logical_operator)
{
  logical_operator.reset(new CalcLogicalOperator(std::move(calc_stmt->expressions())));
  return RC::SUCCESS;
}

RC LogicalPlanGenerator::create_plan(SelectStmt *select_stmt, unique_ptr<LogicalOperator> &logical_operator)
{
  unique_ptr<LogicalOperator> *last_oper = nullptr;

  unique_ptr<LogicalOperator> table_oper(nullptr);
  last_oper = &table_oper;
  unique_ptr<LogicalOperator> predicate_oper;

  RC rc = create_plan(select_stmt->filter_stmt(), predicate_oper);
  if (OB_FAIL(rc)) {
    LOG_WARN("failed to create predicate logical plan. rc=%s", strrc(rc));
    return rc;
  }

  // Each explicit INNER JOIN chain is left-deep; commas combine complete chains.
  auto append_chain = [&table_oper](unique_ptr<LogicalOperator> chain) {
    if (table_oper == nullptr) {
      table_oper = std::move(chain);
    } else {
      auto cross = make_unique<JoinLogicalOperator>();
      cross->add_child(std::move(table_oper));
      cross->add_child(std::move(chain));
      table_oper = std::move(cross);
    }
  };

  unique_ptr<LogicalOperator> chain;
  const auto &tables = select_stmt->tables();
  const auto &join_filters = select_stmt->join_filters();
  for (size_t i = 0; i < tables.size(); ++i) {
    auto scan = make_unique<TableGetLogicalOperator>(tables[i], ReadWriteMode::READ_ONLY);
    const auto &on = join_filters[i];
    if (on == nullptr) {
      if (chain != nullptr) {
        append_chain(std::move(chain));
      }
      chain = std::move(scan);
    } else {
      auto join = make_unique<JoinLogicalOperator>();
      rc = create_comparisons(*on, join->get_join_predicates());
      if (OB_FAIL(rc)) {
        return rc;
      }
      join->add_child(std::move(chain));
      join->add_child(std::move(scan));
      chain = std::move(join);
    }
  }
  if (chain != nullptr) {
    append_chain(std::move(chain));
  }

  if (predicate_oper) {
    if (*last_oper) {
      predicate_oper->add_child(std::move(*last_oper));
    }

    last_oper = &predicate_oper;
  }

  unique_ptr<LogicalOperator> group_by_oper;
  rc = create_group_by_plan(select_stmt, group_by_oper);
  if (OB_FAIL(rc)) {
    LOG_WARN("failed to create group by logical plan. rc=%s", strrc(rc));
    return rc;
  }

  if (group_by_oper) {
    if (*last_oper) {
      group_by_oper->add_child(std::move(*last_oper));
    }

    last_oper = &group_by_oper;
  }

  // Sort before projection so a key may refer to a column absent from SELECT.
  unique_ptr<LogicalOperator> order_oper;
  if (!select_stmt->order_by().empty()) {
    order_oper = make_unique<OrderByLogicalOperator>(std::move(select_stmt->order_by()));
    order_oper->add_child(std::move(*last_oper));
    last_oper = &order_oper;
  }

  unique_ptr<LogicalOperator> project_oper = make_unique<ProjectLogicalOperator>(std::move(select_stmt->query_expressions()));
  if (*last_oper) {
    project_oper->add_child(std::move(*last_oper));
  }

  last_oper = &project_oper;

  logical_operator = std::move(*last_oper);
  return RC::SUCCESS;
}

RC LogicalPlanGenerator::create_plan(FilterStmt *filter_stmt, unique_ptr<LogicalOperator> &logical_operator)
{
  if (filter_stmt == nullptr) {
    return RC::SUCCESS;
  }
  vector<unique_ptr<Expression>> comparisons;
  RC rc = create_comparisons(*filter_stmt, comparisons);
  if (OB_FAIL(rc)) {
    return rc;
  }

  if (!comparisons.empty()) {
    auto predicate = make_unique<ConjunctionExpr>(ConjunctionExpr::Type::AND, comparisons);
    logical_operator = make_unique<PredicateLogicalOperator>(std::move(predicate));
  }
  return RC::SUCCESS;
}

RC LogicalPlanGenerator::create_comparisons(FilterStmt &filter, vector<unique_ptr<Expression>> &comparisons)
{
  RC rc = RC::SUCCESS;
  for (FilterUnit *filter_unit : filter.filter_units()) {
    unique_ptr<Expression> left  = std::move(filter_unit->left());
    unique_ptr<Expression> right = std::move(filter_unit->right());

    // NULL comparisons have a defined predicate result without changing the
    // SQL types of either operand, including future DATE columns.
    if (filter_unit->comp() != IN_OP &&
        filter_unit->comp() != NOT_IN_OP &&
        left->value_type() != right->value_type() &&
        left->value_type() != AttrType::NULLS && right->value_type() != AttrType::NULLS) {
      auto left_to_right_cost = implicit_cast_cost(left->value_type(), right->value_type());
      auto right_to_left_cost = implicit_cast_cost(right->value_type(), left->value_type());
      if (left_to_right_cost <= right_to_left_cost && left_to_right_cost != INT32_MAX) {
        ExprType left_type = left->type();
        auto cast_expr = make_unique<CastExpr>(std::move(left), right->value_type());
        if (left_type == ExprType::VALUE) {
          Value left_val;
          if (OB_FAIL(rc = cast_expr->try_get_value(left_val)))
          {
            LOG_WARN("failed to get value from left child", strrc(rc));
            return rc;
          }
          left = make_unique<ValueExpr>(left_val);
        } else {
          left = std::move(cast_expr);
        }
      } else if (right_to_left_cost < left_to_right_cost && right_to_left_cost != INT32_MAX) {
        ExprType right_type = right->type();
        auto cast_expr = make_unique<CastExpr>(std::move(right), left->value_type());
        if (right_type == ExprType::VALUE) {
          Value right_val;
          if (OB_FAIL(rc = cast_expr->try_get_value(right_val)))
          {
            LOG_WARN("failed to get value from right child", strrc(rc));
            return rc;
          }
          right = make_unique<ValueExpr>(right_val);
        } else {
          right = std::move(cast_expr);
        }

      } else {
        rc = RC::UNSUPPORTED;
        LOG_WARN("unsupported cast from %s to %s", attr_type_to_string(left->value_type()), attr_type_to_string(right->value_type()));
        return rc;
      }
    }

    comparisons.push_back(make_unique<ComparisonExpr>(filter_unit->comp(), std::move(left), std::move(right)));
  }
  return RC::SUCCESS;
}

int LogicalPlanGenerator::implicit_cast_cost(AttrType from, AttrType to)
{
  if (from == to) {
    return 0;
  }
  return DataType::type_instance(from)->cast_cost(to);
}

RC LogicalPlanGenerator::create_plan(InsertStmt *insert_stmt, unique_ptr<LogicalOperator> &logical_operator)
{
  Table        *table = insert_stmt->table();
  InsertLogicalOperator *insert_operator = new InsertLogicalOperator(table, insert_stmt->values());
  logical_operator.reset(insert_operator);
  return RC::SUCCESS;
}

RC LogicalPlanGenerator::create_plan(UpdateStmt *stmt, unique_ptr<LogicalOperator> &logical_operator)
{
  auto table_get = make_unique<TableGetLogicalOperator>(stmt->table(), ReadWriteMode::READ_WRITE);
  unique_ptr<LogicalOperator> predicate;
  RC rc = create_plan(stmt->filter_stmt(), predicate);
  if (OB_FAIL(rc)) {
    return rc;
  }
  auto update = make_unique<UpdateLogicalOperator>(stmt->table(), stmt->field(), stmt->value());
  if (predicate) {
    predicate->add_child(std::move(table_get));
    update->add_child(std::move(predicate));
  } else {
    update->add_child(std::move(table_get));
  }
  logical_operator = std::move(update);
  return RC::SUCCESS;
}

RC LogicalPlanGenerator::create_plan(DeleteStmt *delete_stmt, unique_ptr<LogicalOperator> &logical_operator)
{
  Table                      *table       = delete_stmt->table();
  FilterStmt                 *filter_stmt = delete_stmt->filter_stmt();
  unique_ptr<LogicalOperator> table_get_oper(new TableGetLogicalOperator(table, ReadWriteMode::READ_WRITE));

  unique_ptr<LogicalOperator> predicate_oper;

  RC rc = create_plan(filter_stmt, predicate_oper);
  if (rc != RC::SUCCESS) {
    return rc;
  }

  unique_ptr<LogicalOperator> delete_oper(new DeleteLogicalOperator(table));

  if (predicate_oper) {
    predicate_oper->add_child(std::move(table_get_oper));
    delete_oper->add_child(std::move(predicate_oper));
  } else {
    delete_oper->add_child(std::move(table_get_oper));
  }

  logical_operator = std::move(delete_oper);
  return rc;
}

RC LogicalPlanGenerator::create_plan(ExplainStmt *explain_stmt, unique_ptr<LogicalOperator> &logical_operator)
{
  unique_ptr<LogicalOperator> child_oper;

  Stmt *child_stmt = explain_stmt->child();

  RC rc = create(child_stmt, child_oper);
  if (rc != RC::SUCCESS) {
    LOG_WARN("failed to create explain's child operator. rc=%s", strrc(rc));
    return rc;
  }

  logical_operator = unique_ptr<LogicalOperator>(new ExplainLogicalOperator);
  logical_operator->add_child(std::move(child_oper));
  return rc;
}

RC LogicalPlanGenerator::create_group_by_plan(SelectStmt *select_stmt, unique_ptr<LogicalOperator> &logical_operator)
{
  vector<unique_ptr<Expression>> &group_by_expressions = select_stmt->group_by();
  vector<Expression *> aggregate_expressions;
  vector<unique_ptr<Expression>> &query_expressions = select_stmt->query_expressions();
  bool found_unbound_column = false;
  function<RC(unique_ptr<Expression> &)> bind_group_output = [&](unique_ptr<Expression> &expr) {
    if (expr->type() == ExprType::AGGREGATION) {
      expr->set_pos(aggregate_expressions.size() + group_by_expressions.size());
      aggregate_expressions.push_back(expr.get());
      return RC::SUCCESS;
    }
    for (size_t i = 0; i < group_by_expressions.size(); ++i) {
      if (expr->equal(*group_by_expressions[i])) {
        expr->set_pos(i);
        return RC::SUCCESS;
      }
    }
    if (expr->type() == ExprType::FIELD) {
      found_unbound_column = true;
    }
    return ExpressionIterator::iterate_child_expr(*expr, bind_group_output);
  };

  for (unique_ptr<Expression> &expression : query_expressions) {
    RC rc = bind_group_output(expression);
    if (OB_FAIL(rc)) {
      return rc;
    }
  }

  for (OrderByItem &item : select_stmt->order_by()) {
    RC rc = bind_group_output(item.expression);
    if (OB_FAIL(rc)) {
      return rc;
    }
  }

  if (group_by_expressions.empty() && aggregate_expressions.empty()) {
    // 既没有group by也没有聚合函数，不需要group by
    return RC::SUCCESS;
  }

  if (found_unbound_column) {
    LOG_WARN("column must appear in the GROUP BY clause or must be part of an aggregate function");
    return RC::INVALID_ARGUMENT;
  }

  // 如果只需要聚合，但是没有group by 语句，需要生成一个空的group by 语句

  auto group_by_oper = make_unique<GroupByLogicalOperator>(std::move(group_by_expressions),
                                                           std::move(aggregate_expressions));
  logical_operator = std::move(group_by_oper);
  return RC::SUCCESS;
}
