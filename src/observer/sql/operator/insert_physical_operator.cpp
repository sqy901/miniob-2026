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
// Created by WangYunlai on 2021/6/9.
//

#include "sql/operator/insert_physical_operator.h"
#include "sql/stmt/insert_stmt.h"
#include "storage/table/table.h"
#include "storage/trx/trx.h"

using namespace std;

InsertPhysicalOperator::InsertPhysicalOperator(Table *table, vector<vector<Value> > &&values)
    : table_(table), values_(std::move(values))
{}

RC InsertPhysicalOperator::open(Trx *trx)
{
  //stage 1: to Records
  vector<Record> records;
  records.reserve(values_.size());
  for(const vector<Value> &row : values_) {
    Record record;
    RC rc = table_->make_record(static_cast<int>(row.size()), row.data(), record);
    if(rc != RC::SUCCESS) {
      LOG_WARN("failed to make record. rc=%s", strrc(rc));
      return rc;
    }
    records.emplace_back(std::move(record));
  }

  //stage 2: try to insert
  for(unsigned i=0;i<records.size();i++) {
    RC rc = trx->insert_record(table_, records[i]);
    if(rc != RC::SUCCESS) {
      LOG_WARN("failed to insert record by transaction. rc=%s", strrc(rc));
      for(int j=int(i)-1;j>=0;j--) {
        RC rc2 = trx->delete_record(table_, records[j]);
        if(rc2 != RC::SUCCESS) {
          LOG_WARN("failed to rollback inserted record. rc=%s", strrc(rc2));
        }
      }
      return rc;
    }
  }

  return RC::SUCCESS;
}

RC InsertPhysicalOperator::next() { return RC::RECORD_EOF; }

RC InsertPhysicalOperator::close() { return RC::SUCCESS; }
