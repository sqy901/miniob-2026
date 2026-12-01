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
// Created by WangYunlai on 2024/05/29.
//

#pragma once

#include "sql/operator/group_by_physical_operator.h"
#include "common/lang/unordered_map.h"
#include "sql/expr/composite_tuple.h"

/** Row-mode hash aggregation over one or more grouping expressions. */
class HashGroupByPhysicalOperator : public GroupByPhysicalOperator
{
public:
  HashGroupByPhysicalOperator(vector<unique_ptr<Expression>> &&group_by_exprs, vector<Expression *> &&expressions);

  PhysicalOperatorType type() const override { return PhysicalOperatorType::HASH_GROUP_BY; }
  OpType               get_op_type() const override { return OpType::HASHGROUPBY; }

  RC open(Trx *trx) override;
  RC next() override;
  RC close() override;
  Tuple *current_tuple() override;

private:
  using GroupKey = vector<Value>;

  struct KeyHash
  {
    size_t operator()(const GroupKey &key) const;
  };

  struct KeyEqual
  {
    bool operator()(const GroupKey &left, const GroupKey &right) const;
  };

  RC find_or_create_group(const Tuple &tuple, size_t &group_index);

  vector<unique_ptr<Expression>>                      group_by_exprs_;
  unordered_map<GroupKey, size_t, KeyHash, KeyEqual> group_indexes_;
  // Keep groups in first-seen order for repeatable output without ORDER BY.
  vector<GroupValueType> groups_;
  size_t                 next_group_ = 0;
};
