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
// Created by WangYunlai on 2024/05/30.
//

#include "sql/operator/hash_group_by_physical_operator.h"

#include <cmath>
#include <functional>
#include <string_view>

#include "sql/expr/expression_tuple.h"

HashGroupByPhysicalOperator::HashGroupByPhysicalOperator(
    vector<unique_ptr<Expression>> &&group_by_exprs, vector<Expression *> &&expressions)
    : GroupByPhysicalOperator(std::move(expressions)), group_by_exprs_(std::move(group_by_exprs))
{}

size_t HashGroupByPhysicalOperator::KeyHash::operator()(const GroupKey &key) const
{
  size_t result = 0;
  for (const Value &value : key) {
    size_t component = static_cast<size_t>(value.attr_type());
    switch (value.attr_type()) {
      case AttrType::DATES:
      case AttrType::INTS: component = std::hash<int>{}(value.get_int()); break;
      case AttrType::FLOATS: {
        const float number = value.get_float();
        component = std::isnan(number) ? 0 : std::hash<float>{}(number == 0 ? 0.0f : number);
      } break;
      case AttrType::CHARS:
      case AttrType::TEXTS:
        component = std::hash<std::string_view>{}(std::string_view(value.data(), value.length()));
        break;
      default:
        // NULL and future comparable types use a type-level
        // hash. The equality check still compares their original values.
        break;
    }
    result ^= component + 0x9e3779b9U + (result << 6) + (result >> 2);
  }
  return result;
}

bool HashGroupByPhysicalOperator::KeyEqual::operator()(const GroupKey &left, const GroupKey &right) const
{
  if (left.size() != right.size()) {
    return false;
  }
  for (size_t i = 0; i < left.size(); ++i) {
    if (left[i].attr_type() != right[i].attr_type() || left[i].compare_for_ordering(right[i]) != 0) {
      return false;
    }
  }
  return true;
}

RC HashGroupByPhysicalOperator::open(Trx *trx)
{
  ASSERT(children_.size() == 1, "hash group by requires one child");
  group_indexes_.clear();
  groups_.clear();
  next_group_ = 0;

  PhysicalOperator &child = *children_.front();
  RC rc = child.open(trx);
  if (OB_FAIL(rc)) {
    return rc;
  }

  ExpressionTuple<Expression *> aggregate_inputs(value_expressions_);
  while (OB_SUCC(rc = child.next())) {
    Tuple *tuple = child.current_tuple();
    if (tuple == nullptr) {
      return RC::INTERNAL;
    }

    size_t index;
    rc = find_or_create_group(*tuple, index);
    if (OB_FAIL(rc)) {
      return rc;
    }

    aggregate_inputs.set_tuple(tuple);
    rc = aggregate(get<0>(groups_[index]), aggregate_inputs);
    if (OB_FAIL(rc)) {
      return rc;
    }
  }
  if (rc != RC::RECORD_EOF) {
    return rc;
  }

  for (GroupValueType &group : groups_) {
    rc = evaluate(group);
    if (OB_FAIL(rc)) {
      return rc;
    }
  }
  return RC::SUCCESS;
}

RC HashGroupByPhysicalOperator::next()
{
  if (next_group_ >= groups_.size()) {
    return RC::RECORD_EOF;
  }
  ++next_group_;
  return RC::SUCCESS;
}

RC HashGroupByPhysicalOperator::close()
{
  group_indexes_.clear();
  groups_.clear();
  next_group_ = 0;
  return children_.front()->close();
}

Tuple *HashGroupByPhysicalOperator::current_tuple()
{
  return next_group_ == 0 ? nullptr : &get<1>(groups_[next_group_ - 1]);
}

RC HashGroupByPhysicalOperator::find_or_create_group(const Tuple &tuple, size_t &group_index)
{
  GroupKey key;
  key.reserve(group_by_exprs_.size());
  for (const auto &expr : group_by_exprs_) {
    Value value;
    RC rc = expr->get_value(tuple, value);
    if (OB_FAIL(rc)) {
      return rc;
    }
    key.push_back(std::move(value));
  }

  auto [entry, inserted] = group_indexes_.try_emplace(std::move(key), groups_.size());
  group_index = entry->second;
  if (!inserted) {
    return RC::SUCCESS;
  }

  // Row expressions find columns by TupleCellSpec (table + field). Save
  // one owned input row so qualified fields and expressions over them still
  // work after the child advances. The plan has checked that they are grouped.
  auto representative = make_unique<ValueListTuple>();
  RC rc = ValueListTuple::make(tuple, *representative);
  if (OB_FAIL(rc)) {
    group_indexes_.erase(entry);
    return rc;
  }

  AggregatorList aggregators;
  create_aggregator_list(aggregators);
  CompositeTuple result;
  result.add_tuple(std::move(representative));
  groups_.emplace_back(std::move(aggregators), std::move(result));
  return RC::SUCCESS;
}
