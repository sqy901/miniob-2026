/* Copyright (c) 2021 OceanBase and/or its affiliates. All rights reserved.
miniob is licensed under Mulan PSL v2.
You can use this software according to the terms and conditions of the Mulan PSL v2.
You may obtain a copy of Mulan PSL v2 at:
         http://license.coscl.org.cn/MulanPSL2
THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND,
EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
See the Mulan PSL v2 for more details. */

#include "common/type/date_type.h"

#include <cstdio>

#include "common/value.h"
#include "storage/common/column.h"

int DateType::compare(const Value &left, const Value &right) const
{
  if (left.attr_type() != AttrType::DATES || right.attr_type() != AttrType::DATES) {
    return INT32_MAX;
  }
  const int a = left.get_int(), b = right.get_int();
  return (a > b) - (a < b);
}

int DateType::compare(const Column &left, const Column &right, int left_idx, int right_idx) const
{
  return compare(left.get_value(left_idx), right.get_value(right_idx));
}

RC DateType::set_value_from_str(Value &value, const string &text) const
{
  // Accept YYYY-M-D through YYYY-MM-DD, with no trailing text or whitespace.
  const size_t second_dash = text.find('-', 5);
  if (text.size() < 8 || text.size() > 10 || text[4] != '-' ||
      (second_dash != 6 && second_dash != 7) || text.size() - second_dash - 1 < 1 ||
      text.size() - second_dash - 1 > 2) {
    return RC::SCHEMA_FIELD_TYPE_MISMATCH;
  }
  auto number = [&](size_t begin, size_t end) {
    int result = 0;
    for (size_t i = begin; i < end; i++) {
      if (text[i] < '0' || text[i] > '9') {
        return -1;
      }
      result = result * 10 + text[i] - '0';
    }
    return result;
  };
  const int year = number(0, 4), month = number(5, second_dash), day = number(second_dash + 1, text.size());
  if (year < 1 || month < 1 || month > 12 || day < 1) {
    return RC::SCHEMA_FIELD_TYPE_MISMATCH;
  }
  static const int days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  const bool leap = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
  if (day > days[month - 1] + (month == 2 && leap ? 1 : 0)) {
    return RC::SCHEMA_FIELD_TYPE_MISMATCH;
  }
  value.set_date(year * 10000 + month * 100 + day);
  return RC::SUCCESS;
}

RC DateType::to_string(const Value &value, string &result) const
{
  const int date = value.get_int();
  char text[16];
  snprintf(text, sizeof(text), "%04d-%02d-%02d", date / 10000, date / 100 % 100, date % 100);
  result = text;
  return RC::SUCCESS;
}
