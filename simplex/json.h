#ifndef SIMPLEX_JSON_H_
#define SIMPLEX_JSON_H_

#include <optional>
#include <string>
#include <string_view>

#include "json/json.h"

namespace simplex {

std::optional<Json::Value> ParseJson(std::string_view text);

std::string WriteJson(const Json::Value& value);

}

#endif
