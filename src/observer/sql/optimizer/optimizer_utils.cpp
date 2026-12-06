/* Copyright (c) 2021 OceanBase and/or its affiliates. All rights reserved.
miniob is licensed under Mulan PSL v2.
You can use this software according to the terms and conditions of the Mulan PSL v2.
You may obtain a copy of Mulan PSL v2 at:
         http://license.coscl.org.cn/MulanPSL2
THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND,
EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
See the Mulan PSL v2 for more details. */

#include "sql/optimizer/optimizer_utils.h"
#include "sql/expr/expression_iterator.h"
#include "sql/operator/join_logical_operator.h"
#include "sql/operator/logical_operator.h"
#include "sql/operator/order_by_logical_operator.h"
#include "sql/operator/table_get_logical_operator.h"

string OptimizerUtils::dump_physical_plan(const unique_ptr<PhysicalOperator>& children)
{
  std::function<void(ostream &, PhysicalOperator *, int, bool, vector<uint8_t> &)> to_string = [&](
    ostream &os, PhysicalOperator *oper, int level, bool last_child, vector<uint8_t> &ends)
  {
    for (int i = 0; i < level - 1; i++) {
      if (ends[i]) {
        os << "  ";
      } else {
        os << "│ ";
      }
    }
    if (level > 0) {
      if (last_child) {
        os << "└─";
        ends[level - 1] = 1;
      } else {
        os << "├─";
      }
    }

    os << oper->name();
    string param = oper->param();
    if (!param.empty()) {
      os << "(" << param << ")";
    }
    os << '\n';

    if (static_cast<int>(ends.size()) < level + 2) {
      ends.resize(level + 2);
    }
    ends[level + 1] = 0;

    vector<unique_ptr<PhysicalOperator>> &children = oper->children();
    const auto                                 size     = static_cast<int>(children.size());
    for (auto i = 0; i < size - 1; i++) {
      to_string(os, children[i].get(), level + 1, false /*last_child*/, ends);
    }
    if (size > 0) {
      to_string(os, children[size - 1].get(), level + 1, true /*last_child*/, ends);
    }
  };
  stringstream ss;
  ss << "OPERATOR(NAME)\n";

  int               level = 0;
  vector<uint8_t> ends;
  ends.push_back(true);
  to_string(ss, children.get(), level, true /*last_child*/, ends);

  return ss.str();
}

RC OptimizerUtils::iterate_sub_queries(
    LogicalOperator &oper, const function<RC(SubQueryExpr &)> &callback, bool recursive)
{
  auto scan_expr = [&](Expression *expr) -> RC {
    if (expr == nullptr) {
      return RC::SUCCESS;
    }
    return ExpressionIterator::iterate_sub_queries(*expr, callback);
  };
  for (unique_ptr<Expression> &expr : oper.expressions()) {
    RC rc = scan_expr(expr.get());
    if (OB_FAIL(rc)) {
      return rc;
    }
  }
  if (oper.type() == LogicalOperatorType::TABLE_GET) {
    for (unique_ptr<Expression> &expr : static_cast<TableGetLogicalOperator &>(oper).predicates()) {
      RC rc = scan_expr(expr.get());
      if (OB_FAIL(rc)) {
        return rc;
      }
    }
  } else if (oper.type() == LogicalOperatorType::JOIN) {
    for (unique_ptr<Expression> &expr : static_cast<JoinLogicalOperator &>(oper).get_join_predicates()) {
      RC rc = scan_expr(expr.get());
      if (OB_FAIL(rc)) {
        return rc;
      }
    }
  } else if (oper.type() == LogicalOperatorType::ORDER_BY) {
    for (OrderByItem &item : static_cast<OrderByLogicalOperator &>(oper).items()) {
      RC rc = scan_expr(item.expression.get());
      if (OB_FAIL(rc)) {
        return rc;
      }
    }
  }

  if (recursive) {
    for (unique_ptr<LogicalOperator> &child : oper.children()) {
      if (child != nullptr) {
        RC rc = iterate_sub_queries(*child, callback, true);
        if (OB_FAIL(rc)) {
          return rc;
        }
      }
    }
  }
  return RC::SUCCESS;
}