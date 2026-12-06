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
// Created by Wangyunlai.wyl on 2021/5/18.
//

#include "storage/index/index_meta.h"
#include "common/lang/string.h"
#include "common/log/log.h"
#include "storage/field/field_meta.h"
#include "storage/table/table_meta.h"
#include "json/json.h"

RC IndexMeta::init(const char *name, const FieldMeta &field)
{
  return init(name, {&field}, false);
}

RC IndexMeta::init(const char *name, const vector<const FieldMeta *> &fields, bool unique)
{
  if (common::is_blank(name) || fields.empty()) {
    return RC::INVALID_ARGUMENT;
  }
  vector<string> names;
  for (const FieldMeta *field : fields) {
    if (field == nullptr) {
      return RC::INVALID_ARGUMENT;
    }
    for (const string &previous : names) {
      if (previous == field->name()) {
        return RC::INVALID_ARGUMENT;
      }
    }
    names.emplace_back(field->name());
  }
  name_ = name;
  fields_.swap(names);
  unique_ = unique;
  return RC::SUCCESS;
}

void IndexMeta::to_json(Json::Value &json_value) const
{
  json_value["name"] = name_;
  json_value["field_name"] = fields_.front(); // Preserve the legacy single-field metadata.
  json_value["field_names"] = Json::Value(Json::arrayValue);
  for (const string &field : fields_) {
    json_value["field_names"].append(field);
  }
  json_value["unique"] = unique_;
}

RC IndexMeta::from_json(const TableMeta &table, const Json::Value &json_value, IndexMeta &index)
{
  if (!json_value["name"].isString() ||
      (json_value.isMember("unique") && !json_value["unique"].isBool())) {
    return RC::INTERNAL;
  }
  Json::Value names = json_value["field_names"];
  if (!json_value.isMember("field_names")) {
    names = Json::Value(Json::arrayValue);
    names.append(json_value["field_name"]);
  }
  if (!names.isArray() || names.empty()) {
    return RC::INTERNAL;
  }
  vector<const FieldMeta *> fields;
  for (const Json::Value &name : names) {
    if (!name.isString()) {
      return RC::INTERNAL;
    }
    const FieldMeta *field = table.field(name.asCString());
    if (field == nullptr) {
      return RC::SCHEMA_FIELD_MISSING;
    }
    fields.push_back(field);
  }
  return index.init(json_value["name"].asCString(), fields, json_value.get("unique", false).asBool());
}

const char *IndexMeta::name() const { return name_.c_str(); }
const char *IndexMeta::field() const { return fields_.front().c_str(); }

void IndexMeta::desc(ostream &os) const
{
  os << "index name=" << name_ << ", unique=" << unique_ << ", fields=";
  for (const string &field : fields_) {
    os << field << " ";
  }
}
