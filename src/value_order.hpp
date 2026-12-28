#pragma once

#include "dtessl/dtessl.hpp"

namespace dtessl::internal {

bool is_exact_numeric(const Value& value);
Rational as_exact_rational(const Value& value);
bool equal_values(const Value& left, const Value& right);
int compare_values(const Value& left, const Value& right);
bool relation_row_less(const ValueTuple& left, const ValueTuple& right);

}  // namespace dtessl::internal
