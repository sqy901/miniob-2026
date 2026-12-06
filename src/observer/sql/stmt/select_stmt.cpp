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
// Created by Wangyunlai on 2022/6/6.
//

#include "sql/stmt/select_stmt.h"
#include "sql/expr/expression_iterator.h"
#include "common/lang/string.h"
#include "common/log/log.h"
#include "sql/stmt/filter_stmt.h"
#include "storage/db/db.h"
#include "storage/table/table.h"
#include "sql/parser/expression_binder.h"

using namespace std;
using namespace common;

SelectStmt::~SelectStmt()
{
  if (nullptr != filter_stmt_) {
    delete filter_stmt_;
    filter_stmt_ = nullptr;
  }
}

RC SelectStmt::create(Db *db, SelectSqlNode &select_sql, Stmt *&stmt, const BinderContext *outer_context)
{
  if (nullptr == db) {
    LOG_WARN("invalid argument. db is null");
    return RC::INVALID_ARGUMENT;
  }

  BinderContext binder_context(db, outer_context);

  vector<Table *> tables;
  vector<unique_ptr<FilterStmt>> join_filters;
  unordered_map<string, Table *> table_map;
  unordered_map<string, Table *> join_scope;

  for (FromRelationSqlNode &relation : select_sql.relations) {
    Table *table = db->find_table(relation.name.c_str());
    if (table == nullptr) {
      LOG_WARN("no such table. db=%s, table_name=%s", db->name(), relation.name.c_str());
      return RC::SCHEMA_TABLE_NOT_EXIST;
    }
    if (!table_map.emplace(relation.name, table).second) {
      LOG_WARN("duplicate table in FROM: %s", relation.name.c_str());
      return RC::INVALID_ARGUMENT;
    }

    if (relation.on.empty()) {
      // A comma starts a new chain. Its left-hand tables are visible to
      // WHERE and SELECT, but not in the new chain's ON clauses.
      join_scope.clear();
    }
    join_scope.emplace(relation.name, table);
    FilterStmt *filter = nullptr;
    if (!relation.on.empty()) {
      RC rc = FilterStmt::create(db, nullptr, &join_scope, relation.on.data(),
          static_cast<int>(relation.on.size()), filter, outer_context);
      if (OB_FAIL(rc)) {
        return rc;
      }
    }

    binder_context.add_table(table);
    tables.push_back(table);
    join_filters.emplace_back(filter);
  }

  // collect query fields in `select` statement
  vector<unique_ptr<Expression>> bound_expressions;
  ExpressionBinder expression_binder(binder_context);
  
  for (unique_ptr<Expression> &expression : select_sql.expressions) {
    RC rc = expression_binder.bind_expression(expression, bound_expressions);
    if (OB_FAIL(rc)) {
      LOG_INFO("bind expression failed. rc=%s", strrc(rc));
      return rc;
    }
  }

  function<RC(unique_ptr<Expression> &)> validate_group_key = [&](unique_ptr<Expression> &expression) {
    if (expression->type() == ExprType::AGGREGATION) {
      return RC::INVALID_ARGUMENT;
    }
    return ExpressionIterator::iterate_child_expr(*expression, validate_group_key);
  };

  vector<unique_ptr<Expression>> group_by_expressions;
  for (unique_ptr<Expression> &expression : select_sql.group_by) {
    if (expression->type() == ExprType::STAR) {
      return RC::INVALID_ARGUMENT;
    }
    const size_t previous_size = group_by_expressions.size();
    RC rc = expression_binder.bind_expression(expression, group_by_expressions);
    if (OB_FAIL(rc)) {
      LOG_INFO("bind expression failed. rc=%s", strrc(rc));
      return rc;
    }
    if (group_by_expressions.size() != previous_size + 1) {
      return RC::INVALID_ARGUMENT;
    }
    rc = validate_group_key(group_by_expressions.back());
    if (OB_FAIL(rc)) {
      return rc;
    }
  }

  vector<OrderByItem> order_by;
  for (OrderByItem &item : select_sql.order_by) {
    if (item.expression->type() == ExprType::STAR ||
        (item.expression->type() == ExprType::VALUE && is_numerical_type(item.expression->value_type()))) {
      return RC::INVALID_ARGUMENT;
    }

    vector<unique_ptr<Expression>> bound_key;
    RC rc = expression_binder.bind_expression(item.expression, bound_key);
    if (OB_FAIL(rc)) {
      return rc;
    }
    if (bound_key.size() != 1) {
      return RC::INVALID_ARGUMENT;
    }
    order_by.push_back({std::move(bound_key.front()), item.ascending});
  }

  Table *default_table = nullptr;
  if (tables.size() == 1) {
    default_table = tables[0];
  }

  // create filter statement in `where` statement
  FilterStmt *filter_stmt = nullptr;
  RC          rc          = FilterStmt::create(db,
      default_table,
      &table_map,
      select_sql.conditions.data(),
      static_cast<int>(select_sql.conditions.size()),
      filter_stmt,
      outer_context);
  if (rc != RC::SUCCESS) {
    LOG_WARN("cannot construct filter stmt");
    return rc;
  }

  // everything alright
  SelectStmt *select_stmt = new SelectStmt();

  bool correlated = binder_context.has_outer_reference() || (filter_stmt != nullptr && filter_stmt->has_outer_ref());
  for (const unique_ptr<FilterStmt> &jf : join_filters) {
    if (jf != nullptr && jf->has_outer_ref()) {
      correlated = true;
      break;
    }
  }

  select_stmt->tables_.swap(tables);
  select_stmt->join_filters_ = std::move(join_filters);
  select_stmt->query_expressions_.swap(bound_expressions);
  select_stmt->filter_stmt_ = filter_stmt;
  select_stmt->group_by_.swap(group_by_expressions);
  select_stmt->order_by_ = std::move(order_by);
  select_stmt->correlated_ = correlated;
  stmt = select_stmt;
  return RC::SUCCESS;
}
