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
#include "common/value.h"
#include "gtest/gtest.h"

TEST(DateTypeTest, calendar_validation_and_normalization)
{
  DateType type;
  Value value;
  for (const char *text : {"2000-2-29", "2024-02-29", "1970-1-1", "2038-1-19", "0001-1-1", "9999-12-31"}) {
    ASSERT_EQ(RC::SUCCESS, type.set_value_from_str(value, text)) << text;
    ASSERT_EQ(AttrType::DATES, value.attr_type());
    ASSERT_EQ(4, value.length());
  }
  ASSERT_EQ(RC::SUCCESS, type.set_value_from_str(value, "2020-1-2"));
  ASSERT_EQ("2020-01-02", value.to_string());
  ASSERT_EQ(20200102, value.get_int());
  for (const char *text : {"", "2020", "2020-", "0000-1-1", "1900-2-29", "2100-2-29", "2019-2-29",
           "2020-0-1", "2020-13-1", "2020-1-0", "2020-1-32", "2020-4-31", "2020-001-1",
           "2020-1-001", "2020-1-1x", " 2020-1-1", "2020-1-1 ", "2020/1/1", "2020-a-1", "2020-1--1"}) {
    ASSERT_EQ(RC::SCHEMA_FIELD_TYPE_MISMATCH, type.set_value_from_str(value, text)) << text;
  }
}

TEST(DateTypeTest, copy_storage_and_order)
{
  Value first, second;
  DateType type;
  ASSERT_EQ(RC::SUCCESS, type.set_value_from_str(first, "2019-12-31"));
  ASSERT_EQ(RC::SUCCESS, type.set_value_from_str(second, "2020-1-1"));
  ASSERT_LT(first.compare(second), 0);
  Value stored(AttrType::DATES, second.data(), second.length());
  Value copied;
  copied.set_value(stored);
  ASSERT_EQ("2020-01-01", copied.to_string());
  ASSERT_EQ(0, second.compare(copied));
  Value converted;
  ASSERT_EQ(RC::SUCCESS, Value::cast_to(Value("2020-1-1"), AttrType::DATES, converted));
  ASSERT_EQ(0, converted.compare(second));
  ASSERT_NE(RC::SUCCESS, Value::cast_to(Value(20200101), AttrType::DATES, converted));
  ASSERT_FALSE(is_numerical_type(AttrType::DATES));
  ASSERT_EQ(AttrType::DATES, attr_type_from_string(attr_type_to_string(AttrType::DATES)));
}
