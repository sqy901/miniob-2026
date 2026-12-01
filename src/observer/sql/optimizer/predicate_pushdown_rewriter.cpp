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
// Created by Wangyunlai on 2022/12/30.
//

#include "sql/optimizer/predicate_pushdown_rewriter.h"
#include "sql/expr/expression_iterator.h"
#include "sql/operator/table_get_logical_operator.h"

namespace {

TableGetLogicalOperator *find_scan(LogicalOperator &source, const Table *table)
{
  if (source.type() == LogicalOperatorType::TABLE_GET) {
    auto &scan = static_cast<TableGetLogicalOperator &>(source);
    return scan.table() == table ? &scan : nullptr;
  }
  if (source.type() == LogicalOperatorType::JOIN) {
    for (const auto &child : source.children()) {
      if (auto *scan = find_scan(*child, table)) {
        return scan;
      }
    }
  }
  return nullptr;
}

void push_comparison(unique_ptr<Expression> &expression, LogicalOperator &source)
{
  if (expression->type() != ExprType::COMPARISON) {
    return;
  }

  const Table *table = nullptr;
  function<RC(unique_ptr<Expression> &)> collect_table = [&](unique_ptr<Expression> &operand) {
    if (operand->type() == ExprType::FIELD) {
      const Table *field_table = static_cast<const FieldExpr &>(*operand).field().table();
      if (table != nullptr && table != field_table) {
        return RC::INVALID_ARGUMENT;
      }
      table = field_table;
    }
    return ExpressionIterator::iterate_child_expr(*operand, collect_table);
  };
  if (OB_FAIL(collect_table(expression)) || table == nullptr) {
    return;
  }
  if (auto *scan = find_scan(source, table)) {
    scan->predicates().push_back(std::move(expression));
  }
}

}  // namespace

RC PredicatePushdownRewriter::rewrite(unique_ptr<LogicalOperator> &oper, bool &change_made)
{
  if (oper->type() != LogicalOperatorType::PREDICATE || oper->children().size() != 1 ||
      oper->expressions().size() != 1) {
    return RC::SUCCESS;
  }

  LogicalOperator &source = *oper->children().front();
  auto &predicate = oper->expressions().front();

  // Pushing down single-table WHERE conditions is safe through the inner
  // and comma joins supported here. Keep outer joins as a barrier if added.
  if (predicate->type() == ExprType::CONJUNCTION) {
    auto &conjunction = static_cast<ConjunctionExpr &>(*predicate);
    if (conjunction.conjunction_type() != ConjunctionExpr::Type::AND) {
      return RC::SUCCESS;
    }
    auto &terms = conjunction.children();
    for (auto term = terms.begin(); term != terms.end();) {
      push_comparison(*term, source);
      if (!*term) {
        term = terms.erase(term);
        change_made = true;
      } else {
        ++term;
      }
    }
    if (terms.empty()) {
      predicate = make_unique<ValueExpr>(Value(true));
      change_made = true;
    }
  } else {
    push_comparison(predicate, source);
    if (!predicate) {
      predicate = make_unique<ValueExpr>(Value(true));
      change_made = true;
    }
  }

  return RC::SUCCESS;
}
