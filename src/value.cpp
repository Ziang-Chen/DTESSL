#include "value_order.hpp"

#include <algorithm>
#include <limits>
#include <sstream>

// Value construction, canonical ordering and text rendering need no AST.
namespace dtessl {
using namespace internal;
namespace internal {

bool is_exact_numeric(const Value& value) {
  return value.kind() == Value::Kind::Int || value.kind() == Value::Kind::Rational;
}

Rational as_exact_rational(const Value& value) {
  if (value.kind() == Value::Kind::Rational) return value.as_rational();
  if (value.kind() == Value::Kind::Int) {
    return Rational(value.as_exact_int(), ExactInt(1));
  }
  throw Error("expected exact numeric value");
}

bool equal_values(const Value& left, const Value& right) {
  if (left.kind() == right.kind()) return left == right;
  if (is_exact_numeric(left) && is_exact_numeric(right)) {
    return compare(as_exact_rational(left), as_exact_rational(right)) == 0;
  }
  return false;
}

int compare_values(const Value& left, const Value& right) {
  if (left.kind() != right.kind()) {
    if (is_exact_numeric(left) && is_exact_numeric(right)) {
      return compare(as_exact_rational(left), as_exact_rational(right));
    }
    throw Error("comparison operands have different types");
  }
  switch (left.kind()) {
    case Value::Kind::Bool:
      return static_cast<int>(left.as_bool()) - static_cast<int>(right.as_bool());
    case Value::Kind::Int:
      return compare(left.as_exact_int(), right.as_exact_int());
    case Value::Kind::Rational:
      return compare(left.as_rational(), right.as_rational());
    case Value::Kind::String:
      return left.as_string() < right.as_string() ? -1
             : left.as_string() > right.as_string() ? 1 : 0;
    case Value::Kind::Name:
      if (left.as_name().type_id != right.as_name().type_id) {
        throw Error("comparison operands have different name types");
      }
      return left.as_name().atom < right.as_name().atom ? -1
             : left.as_name().atom > right.as_name().atom ? 1 : 0;
    case Value::Kind::StringSet:
    case Value::Kind::List:
    case Value::Kind::Set:
    case Value::Kind::Map:
    case Value::Kind::Bag:
    case Value::Kind::Record:
    case Value::Kind::Variant:
    case Value::Kind::Newtype:
    case Value::Kind::Tuple:
    case Value::Kind::Relation:
      throw Error("composite values only support equality in ordered expressions");
  }
  throw Error("invalid comparison");
}

template <class LeftIterator, class RightIterator, class CompareItem>
int lexicographic_order(LeftIterator left, LeftIterator left_end,
                        RightIterator right, RightIterator right_end,
                        CompareItem compare_item) {
  while (left != left_end && right != right_end) {
    const int order = compare_item(*left, *right);
    if (order != 0) return order;
    ++left;
    ++right;
  }
  if (left == left_end && right == right_end) return 0;
  return left == left_end ? -1 : 1;
}

bool relation_row_less(const ValueTuple& left, const ValueTuple& right) {
  return lexicographic_order(left.fields.begin(), left.fields.end(),
                             right.fields.begin(), right.fields.end(),
                             canonical_compare) < 0;
}

}  // namespace internal

int canonical_compare(const Value& left, const Value& right) {
  if (left.kind() != right.kind()) {
    return static_cast<int>(left.kind()) < static_cast<int>(right.kind()) ? -1 : 1;
  }
  if (left.kind() == Value::Kind::StringSet) {
    const auto& lhs = left.as_string_set().values;
    const auto& rhs = right.as_string_set().values;
    return lexicographic_order(lhs.begin(), lhs.end(), rhs.begin(), rhs.end(),
                               [](const std::string& a, const std::string& b) {
                                 return a < b ? -1 : a > b ? 1 : 0;
                               });
  }
  if (left.kind() == Value::Kind::List) {
    const auto& lhs = left.as_list().values;
    const auto& rhs = right.as_list().values;
    return lexicographic_order(lhs.begin(), lhs.end(), rhs.begin(), rhs.end(),
                               canonical_compare);
  }
  if (left.kind() == Value::Kind::Set) {
    const auto& lhs = left.as_set().values;
    const auto& rhs = right.as_set().values;
    return lexicographic_order(lhs.begin(), lhs.end(), rhs.begin(), rhs.end(),
                               canonical_compare);
  }
  if (left.kind() == Value::Kind::Map) {
    const auto& lhs = left.as_map().entries;
    const auto& rhs = right.as_map().entries;
    return lexicographic_order(lhs.begin(), lhs.end(), rhs.begin(), rhs.end(),
                               [](const auto& a, const auto& b) {
                                 const int key = canonical_compare(a.first, b.first);
                                 return key != 0 ? key : canonical_compare(a.second, b.second);
                               });
  }
  if (left.kind() == Value::Kind::Bag) {
    const auto& lhs = left.as_bag().entries;
    const auto& rhs = right.as_bag().entries;
    return lexicographic_order(lhs.begin(), lhs.end(), rhs.begin(), rhs.end(),
                               [](const auto& a, const auto& b) {
                                 const int key = canonical_compare(a.first, b.first);
                                 if (key != 0) return key;
                                 return a.second < b.second ? -1 : a.second > b.second ? 1 : 0;
                               });
  }
  if (left.kind() == Value::Kind::Record) {
    const auto& lhs = left.as_record();
    const auto& rhs = right.as_record();
    if (lhs.type_id != rhs.type_id) return lhs.type_id < rhs.type_id ? -1 : 1;
    return lexicographic_order(lhs.fields.begin(), lhs.fields.end(),
                               rhs.fields.begin(), rhs.fields.end(),
                               [](const auto& a, const auto& b) {
                                 if (a.first != b.first) return a.first < b.first ? -1 : 1;
                                 return canonical_compare(a.second, b.second);
                               });
  }
  if (left.kind() == Value::Kind::Variant) {
    const auto& lhs = left.as_variant();
    const auto& rhs = right.as_variant();
    if (lhs.type_id != rhs.type_id) return lhs.type_id < rhs.type_id ? -1 : 1;
    if (lhs.constructor != rhs.constructor) return lhs.constructor < rhs.constructor ? -1 : 1;
    return lexicographic_order(lhs.payload.begin(), lhs.payload.end(),
                               rhs.payload.begin(), rhs.payload.end(), canonical_compare);
  }
  if (left.kind() == Value::Kind::Newtype) {
    const auto& lhs = left.as_newtype();
    const auto& rhs = right.as_newtype();
    if (lhs.type_id != rhs.type_id) return lhs.type_id < rhs.type_id ? -1 : 1;
    return canonical_compare(lhs.payload.front(), rhs.payload.front());
  }
  if (left.kind() == Value::Kind::Name) {
    const auto& lhs = left.as_name();
    const auto& rhs = right.as_name();
    if (lhs.type_id != rhs.type_id) return lhs.type_id < rhs.type_id ? -1 : 1;
    return lhs.atom < rhs.atom ? -1 : lhs.atom > rhs.atom ? 1 : 0;
  }
  if (left.kind() == Value::Kind::Tuple) {
    const auto& lhs = left.as_tuple().fields;
    const auto& rhs = right.as_tuple().fields;
    return lexicographic_order(lhs.begin(), lhs.end(), rhs.begin(), rhs.end(),
                               canonical_compare);
  }
  if (left.kind() == Value::Kind::Relation) {
    const auto& lhs = left.as_relation();
    const auto& rhs = right.as_relation();
    if (lhs.arity != rhs.arity) return lhs.arity < rhs.arity ? -1 : 1;
    return lexicographic_order(
        lhs.rows.begin(), lhs.rows.end(), rhs.rows.begin(), rhs.rows.end(),
        [](const ValueTuple& a, const ValueTuple& b) {
          return lexicographic_order(a.fields.begin(), a.fields.end(),
                                     b.fields.begin(), b.fields.end(),
                                     canonical_compare);
        });
  }
  return compare_values(left, right);
}

namespace {
std::string escape_string(std::string_view value) {
  std::string result = "\"";
  for (char ch : value) {
    switch (ch) {
      case '\\': result += "\\\\"; break;
      case '"': result += "\\\""; break;
      case '\n': result += "\\n"; break;
      case '\r': result += "\\r"; break;
      case '\t': result += "\\t"; break;
      default: result.push_back(ch); break;
    }
  }
  result.push_back('"');
  return result;
}

}  // namespace

Value::Value(bool value) : kind_(Kind::Bool), bool_value_(value) {}
Value::Value(std::int64_t value) : kind_(Kind::Int), int_value_(value) {}
Value::Value(ExactInt value) : kind_(Kind::Int), int_value_(std::move(value)) {}
Value::Value(Rational value) : kind_(Kind::Rational), rational_value_(std::move(value)) {}
Value::Value(std::string value) : kind_(Kind::String), string_value_(std::move(value)) {}
Value::Value(const char* value) : Value(std::string(value)) {}
Value::Value(StringSet value) : kind_(Kind::StringSet), set_value_(std::move(value)) {}
Value::Value(ValueList value)
    : kind_(Kind::List), list_value_(std::make_shared<const ValueList>(std::move(value))) {}
Value::Value(ValueSet value) : kind_(Kind::Set) {
  std::sort(value.values.begin(), value.values.end(),
            [](const Value& left, const Value& right) {
              return canonical_compare(left, right) < 0;
            });
  value.values.erase(
      std::unique(value.values.begin(), value.values.end(),
                  [](const Value& left, const Value& right) {
                    return canonical_compare(left, right) == 0;
                  }),
      value.values.end());
  generic_set_value_ = std::make_shared<const ValueSet>(std::move(value));
}
Value::Value(ValueMap value) : kind_(Kind::Map) {
  std::sort(value.entries.begin(), value.entries.end(), [](const auto& left, const auto& right) {
    return canonical_compare(left.first, right.first) < 0;
  });
  const auto duplicate = std::adjacent_find(
      value.entries.begin(), value.entries.end(), [](const auto& left, const auto& right) {
        return canonical_compare(left.first, right.first) == 0;
      });
  if (duplicate != value.entries.end()) throw Error("duplicate generic map key");
  map_value_ = std::make_shared<const ValueMap>(std::move(value));
}
Value::Value(ValueBag value) : kind_(Kind::Bag) {
  std::sort(value.entries.begin(), value.entries.end(), [](const auto& left, const auto& right) {
    return canonical_compare(left.first, right.first) < 0;
  });
  ValueBag normalized;
  for (auto& [item, count] : value.entries) {
    if (count == 0) throw Error("generic bag count must be positive");
    if (!normalized.entries.empty() &&
        canonical_compare(normalized.entries.back().first, item) == 0) {
      if (count > std::numeric_limits<std::uint64_t>::max() -
                      normalized.entries.back().second) {
        throw Error("generic bag count overflow");
      }
      normalized.entries.back().second += count;
    } else {
      normalized.entries.emplace_back(std::move(item), count);
    }
  }
  bag_value_ = std::make_shared<const ValueBag>(std::move(normalized));
}
Value::Value(ValueRecord value) : kind_(Kind::Record) {
  if (value.type_id.empty()) throw Error("record type identity must not be empty");
  std::sort(value.fields.begin(), value.fields.end(),
            [](const auto& left, const auto& right) { return left.first < right.first; });
  if (std::any_of(value.fields.begin(), value.fields.end(),
                  [](const auto& field) { return field.first.empty(); })) {
    throw Error("record field name must not be empty");
  }
  if (std::adjacent_find(value.fields.begin(), value.fields.end(),
                         [](const auto& left, const auto& right) {
                           return left.first == right.first;
                         }) != value.fields.end()) {
    throw Error("duplicate record field");
  }
  record_value_ = std::make_shared<const ValueRecord>(std::move(value));
}
Value::Value(ValueVariant value) : kind_(Kind::Variant) {
  if (value.type_id.empty() || value.constructor.empty()) {
    throw Error("variant identity must not be empty");
  }
  if (value.payload.size() > 1U) throw Error("variant supports zero or one payload");
  variant_value_ = std::make_shared<const ValueVariant>(std::move(value));
}
Value::Value(ValueNewtype value) : kind_(Kind::Newtype) {
  if (value.type_id.empty()) throw Error("newtype identity must not be empty");
  if (value.payload.size() != 1U) throw Error("newtype requires exactly one payload");
  newtype_value_ = std::make_shared<const ValueNewtype>(std::move(value));
}
Value::Value(ValueName value) : kind_(Kind::Name) {
  const auto valid_atom = [](std::string_view atom) {
    if (atom.empty()) return false;
    const auto first = static_cast<unsigned char>(atom.front());
    if (!(first == '_' || (first >= 'A' && first <= 'Z') ||
          (first >= 'a' && first <= 'z'))) return false;
    return std::all_of(atom.begin() + 1, atom.end(), [](char ch) {
      const auto item = static_cast<unsigned char>(ch);
      return item == '_' || (item >= 'A' && item <= 'Z') ||
             (item >= 'a' && item <= 'z') || (item >= '0' && item <= '9');
    });
  };
  const auto valid_type_identity = [&](std::string_view identity) {
    if (identity.empty()) return false;
    std::size_t prefix = 0;
    while (prefix < identity.size() && identity[prefix] != '<') ++prefix;
    if (!valid_atom(identity.substr(0, prefix))) return false;
    if (prefix == identity.size()) return true;
    int angles = 0;
    int squares = 0;
    int braces = 0;
    for (std::size_t index = prefix; index < identity.size(); ++index) {
      const char ch = identity[index];
      if (ch == '<') { ++angles; continue; }
      if (ch == '>') { if (--angles < 0) return false; continue; }
      if (ch == '[') { ++squares; continue; }
      if (ch == ']') { if (--squares < 0) return false; continue; }
      if (ch == '{') { ++braces; continue; }
      if (ch == '}') { if (--braces < 0) return false; continue; }
      if (!(ch == ',' || ch == ':' || ch == '-' || ch == '_' ||
            (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
            (ch >= '0' && ch <= '9'))) {
        return false;
      }
    }
    return angles == 0 && squares == 0 && braces == 0;
  };
  if (!valid_type_identity(value.type_id) || !valid_atom(value.atom)) {
    throw Error("name type and atom must be canonical identifiers");
  }
  name_value_ = std::make_shared<const ValueName>(std::move(value));
}
Value::Value(ValueTuple value) : kind_(Kind::Tuple) {
  if (value.fields.empty() || value.fields.size() > relation_arity_limit) {
    throw Error("tuple has invalid arity");
  }
  tuple_value_ = std::make_shared<const ValueTuple>(std::move(value));
}
Value::Value(ValueRelation value) : kind_(Kind::Relation) {
  if (value.arity == 0) throw Error("relation arity must be positive");
  for (const ValueTuple& row : value.rows) {
    if (row.fields.size() != value.arity) throw Error("relation row has the wrong arity");
  }
  const auto row_equal = [](const ValueTuple& left, const ValueTuple& right) {
    return !relation_row_less(left, right) && !relation_row_less(right, left);
  };
  std::sort(value.rows.begin(), value.rows.end(), relation_row_less);
  value.rows.erase(std::unique(value.rows.begin(), value.rows.end(), row_equal), value.rows.end());
  if (value.arity > relation_arity_limit) throw Error("relation exceeds arity limit");
  if (value.rows.size() > relation_row_limit) throw Error("relation exceeds row budget");
  relation_value_ = std::make_shared<const ValueRelation>(std::move(value));
}

Value::Kind Value::kind() const noexcept { return kind_; }
bool Value::as_bool() const {
  if (kind_ != Kind::Bool) throw Error("expected bool value");
  return bool_value_;
}
std::int64_t Value::as_int() const {
  if (kind_ != Kind::Int) throw Error("expected int value");
  return int_value_.to_int64();
}
const ExactInt& Value::as_exact_int() const {
  if (kind_ != Kind::Int) throw Error("expected int value");
  return int_value_;
}
const Rational& Value::as_rational() const {
  if (kind_ != Kind::Rational) throw Error("expected rational value");
  return rational_value_;
}
const std::string& Value::as_string() const {
  if (kind_ != Kind::String) throw Error("expected string value");
  return string_value_;
}
const StringSet& Value::as_string_set() const {
  if (kind_ != Kind::StringSet) throw Error("expected set<string> value");
  return set_value_;
}
const ValueList& Value::as_list() const {
  if (kind_ != Kind::List) throw Error("expected list value");
  return *list_value_;
}
const ValueSet& Value::as_set() const {
  if (kind_ != Kind::Set) throw Error("expected generic set value");
  return *generic_set_value_;
}
const ValueMap& Value::as_map() const {
  if (kind_ != Kind::Map) throw Error("expected map value");
  return *map_value_;
}
const ValueBag& Value::as_bag() const {
  if (kind_ != Kind::Bag) throw Error("expected bag value");
  return *bag_value_;
}
const ValueRecord& Value::as_record() const {
  if (kind_ != Kind::Record) throw Error("expected record value");
  return *record_value_;
}
const ValueVariant& Value::as_variant() const {
  if (kind_ != Kind::Variant) throw Error("expected variant value");
  return *variant_value_;
}
const ValueNewtype& Value::as_newtype() const {
  if (kind_ != Kind::Newtype) throw Error("expected newtype value");
  return *newtype_value_;
}
const ValueName& Value::as_name() const {
  if (kind_ != Kind::Name) throw Error("expected name value");
  return *name_value_;
}
const ValueTuple& Value::as_tuple() const {
  if (kind_ != Kind::Tuple) throw Error("expected tuple value");
  return *tuple_value_;
}
const ValueRelation& Value::as_relation() const {
  if (kind_ != Kind::Relation) throw Error("expected relation value");
  return *relation_value_;
}

bool operator==(const Value& left, const Value& right) {
  if (left.kind_ != right.kind_) return false;
  switch (left.kind_) {
    case Value::Kind::Bool: return left.bool_value_ == right.bool_value_;
    case Value::Kind::Int: return left.int_value_ == right.int_value_;
    case Value::Kind::Rational: return left.rational_value_ == right.rational_value_;
    case Value::Kind::String: return left.string_value_ == right.string_value_;
    case Value::Kind::StringSet: return left.set_value_ == right.set_value_;
    case Value::Kind::List: return *left.list_value_ == *right.list_value_;
    case Value::Kind::Set: return *left.generic_set_value_ == *right.generic_set_value_;
    case Value::Kind::Map: return *left.map_value_ == *right.map_value_;
    case Value::Kind::Bag: return *left.bag_value_ == *right.bag_value_;
    case Value::Kind::Record: return *left.record_value_ == *right.record_value_;
    case Value::Kind::Variant: return *left.variant_value_ == *right.variant_value_;
    case Value::Kind::Newtype: return *left.newtype_value_ == *right.newtype_value_;
    case Value::Kind::Name: return *left.name_value_ == *right.name_value_;
    case Value::Kind::Tuple: return *left.tuple_value_ == *right.tuple_value_;
    case Value::Kind::Relation: return *left.relation_value_ == *right.relation_value_;
  }
  return false;
}

std::string value_text(const Value& value) {
  switch (value.kind()) {
    case Value::Kind::Bool: return value.as_bool() ? "true" : "false";
    case Value::Kind::Int: return value.as_exact_int().text();
    case Value::Kind::Rational: return value.as_rational().text();
    case Value::Kind::String: return escape_string(value.as_string());
    case Value::Kind::StringSet: {
      std::string result = "{";
      bool first = true;
      for (const std::string& item : value.as_string_set().values) {
        if (!first) result += ", ";
        first = false;
        result += escape_string(item);
      }
      result += "}";
      return result;
    }
    case Value::Kind::List: {
      std::string result = "list[";
      for (std::size_t index = 0; index < value.as_list().values.size(); ++index) {
        if (index != 0) result += ", ";
        result += value_text(value.as_list().values[index]);
      }
      return result + "]";
    }
    case Value::Kind::Set: {
      std::string result = "{";
      for (std::size_t index = 0; index < value.as_set().values.size(); ++index) {
        if (index != 0) result += ", ";
        result += value_text(value.as_set().values[index]);
      }
      return result + "}";
    }
    case Value::Kind::Map: {
      std::string result = "{";
      for (std::size_t index = 0; index < value.as_map().entries.size(); ++index) {
        if (index != 0) result += ", ";
        result += value_text(value.as_map().entries[index].first) + ": " +
                  value_text(value.as_map().entries[index].second);
      }
      return result + "}";
    }
    case Value::Kind::Bag: {
      std::string result = "bag{";
      for (std::size_t index = 0; index < value.as_bag().entries.size(); ++index) {
        if (index != 0) result += ", ";
        result += value_text(value.as_bag().entries[index].first) + ": " +
                  std::to_string(value.as_bag().entries[index].second);
      }
      return result + "}";
    }
    case Value::Kind::Record: {
      std::string result = value.as_record().type_id + "{";
      for (std::size_t index = 0; index < value.as_record().fields.size(); ++index) {
        if (index != 0) result += ", ";
        result += value.as_record().fields[index].first + ": " +
                  value_text(value.as_record().fields[index].second);
      }
      return result + "}";
    }
    case Value::Kind::Variant: {
      if (value.as_variant().type_id.starts_with("option<")) {
        if (value.as_variant().constructor == "none") return "[]";
        return "[" + value_text(value.as_variant().payload.front()) + "]";
      }
      std::string result = value.as_variant().type_id + "." + value.as_variant().constructor;
      if (!value.as_variant().payload.empty()) {
        result += "(" + value_text(value.as_variant().payload.front()) + ")";
      }
      return result;
    }
    case Value::Kind::Newtype:
      return value.as_newtype().type_id + "(" +
             value_text(value.as_newtype().payload.front()) + ")";
    case Value::Kind::Name:
      return value.as_name().type_id + "(" + value.as_name().atom + ")";
    case Value::Kind::Tuple: {
      std::string result = "<";
      for (std::size_t index = 0; index < value.as_tuple().fields.size(); ++index) {
        if (index != 0) result += ", ";
        result += value_text(value.as_tuple().fields[index]);
      }
      return result + ">";
    }
    case Value::Kind::Relation: {
      std::string result = "relation{";
      for (std::size_t index = 0; index < value.as_relation().rows.size(); ++index) {
        if (index != 0) result += ", ";
        const ValueTuple& row = value.as_relation().rows[index];
        result += row.fields.size() == 1U ? value_text(row.fields.front())
                                         : value_text(Value(row));
      }
      return result + "}";
    }
  }
  throw Error("invalid value kind");
}

std::string effect_contract_text(const EffectContract& contract) {
  std::vector<std::string> fields;
  fields.push_back(std::string("context=") +
                   (contract.context == EffectContextPolicy::Fixed
                        ? "fixed" : "inherited"));
  if (contract.idempotency_key) {
    fields.push_back("idempotent_by=" + value_text(*contract.idempotency_key));
  }
  switch (contract.result) {
    case EffectResultPolicy::Opaque: fields.push_back("result=opaque"); break;
    case EffectResultPolicy::Consistent:
      fields.push_back(contract.consistency_key
                           ? "result=consistent_by(" +
                                 value_text(*contract.consistency_key) + ")"
                           : "result=consistent_by(<missing>)");
      break;
    case EffectResultPolicy::Nondeterministic:
      fields.push_back("result=nondeterministic");
      break;
  }
  switch (contract.delivery) {
    case EffectDeliveryPolicy::Unspecified: break;
    case EffectDeliveryPolicy::AtMostOnce:
      fields.push_back("delivery=at_most_once"); break;
    case EffectDeliveryPolicy::AtLeastOnce:
      fields.push_back("delivery=at_least_once"); break;
  }
  switch (contract.ordering) {
    case EffectOrderingPolicy::Unspecified: break;
    case EffectOrderingPolicy::Unordered:
      fields.push_back("ordering=unordered"); break;
    case EffectOrderingPolicy::Ordered:
      fields.push_back(contract.ordering_key
                           ? "ordering=ordered_by(" +
                                 value_text(*contract.ordering_key) + ")"
                           : "ordering=ordered_by(<missing>)");
      break;
  }
  switch (contract.retry) {
    case EffectRetryPolicy::Unspecified: break;
    case EffectRetryPolicy::Forbidden: fields.push_back("retry=forbidden"); break;
    case EffectRetryPolicy::Safe: fields.push_back("retry=safe"); break;
    case EffectRetryPolicy::Reconcile: fields.push_back("retry=reconcile"); break;
  }
  fields.push_back(std::string("replay=") +
                   (contract.replay == EffectReplayPolicy::Suppress
                        ? "suppress" : "reinject"));
  std::string result = "[";
  for (std::size_t index = 0; index < fields.size(); ++index) {
    if (index != 0) result += ", ";
    result += fields[index];
  }
  return result + "]";
}

std::string result_text(const StepResult& result) {
  std::ostringstream out;
  out << "round " << result.round << '\n';
  if (!result.procedure.empty()) {
    out << "procedure " << result.procedure
        << " revision " << result.procedure_revision << '\n';
  }
  out << "decision " << result.id << '\n';
  out << "input "
      << (result.input.kind == OccurrenceInputKind::Transition
              ? "transition "
              : "event ")
      << result.input.symbol;
  if (result.input.event != result.input.symbol) {
    out << " as event " << result.input.event;
  }
  if (!result.input.target_procedure.empty()) {
    out << " @ " << result.input.target_procedure;
  }
  if (!result.input.target_context.empty()) {
    out << "/" << result.input.target_context;
  }
  out << " {";
  bool first_input = true;
  for (const auto& [name, value] : result.input.fields) {
    if (!first_input) out << ", ";
    first_input = false;
    out << name << " = " << value_text(value);
  }
  out << "}\n";
  out << "transition " << result.transition << '\n';
  out << "embedding " << result.before_embedding_digest << " -> "
      << result.embedding_digest << '\n';
  out << "delta {\n";
  for (const ControlSlotDelta& change : result.delta.controls) {
    out << "  control " << change.path << ": "
        << (change.before ? *change.before : "<absent>") << " -> "
        << (change.after ? *change.after : "<absent>") << '\n';
  }
  for (const ValueSlotDelta& change : result.delta.values) {
    out << "  value " << change.path << ": "
        << (change.before ? value_text(*change.before) : "<absent>") << " -> "
        << (change.after ? value_text(*change.after) : "<absent>") << '\n';
  }
  out << "}\n";
  if (result.optimized_score) {
    out << "optimized_score " << value_text(*result.optimized_score)
        << " @ " << result.optimization_scope << '\n';
  }
  out << "reads {";
  bool first_read = true;
  for (const std::string& field : result.reads) {
    if (!first_read) out << ", ";
    first_read = false;
    out << field;
  }
  out << "}\n";
  out << "writes {";
  bool first_write = true;
  for (const std::string& field : result.writes) {
    if (!first_write) out << ", ";
    first_write = false;
    out << field;
  }
  out << "}\n";
  out << "after {";
  bool first_predecessor = true;
  for (const std::string& predecessor : result.causal_predecessors) {
    if (!first_predecessor) out << ", ";
    first_predecessor = false;
    out << predecessor;
  }
  out << "}\n";
  out << "before " << result.from_state << " {\n";
  for (const auto& [name, value] : result.before_state) {
    out << "  " << name << " = " << value_text(value) << '\n';
  }
  out << "}\n";
  out << "state " << result.from_state << " -> " << result.to_state << " {\n";
  for (const auto& [name, value] : result.state) {
    out << "  " << name << " = " << value_text(value) << '\n';
  }
  out << "}\n";
  out << "actions {\n";
  for (std::size_t index = 0; index < result.actions.calls.size(); ++index) {
    const ActionCall& call = result.actions.calls[index];
    out << "  " << index << " " << call.label << ": $" << call.function << "(";
    for (std::size_t argument = 0; argument < call.arguments.size(); ++argument) {
      if (argument != 0) out << ", ";
      out << value_text(call.arguments[argument]);
    }
    out << ")";
    if (!call.context.empty()) out << " @ " << call.context;
    if (!call.effect.empty()) {
      out << " do " << call.effect << " " << effect_contract_text(call.contract);
    }
    out << '\n';
  }
  out << "}\n";
  out << "requires {\n";
  for (const auto& [before, after] : result.actions.dependencies) {
    out << "  " << result.actions.calls[after].label << " <- "
        << result.actions.calls[before].label << '\n';
  }
  out << "}\n";
  return out.str();
}

}  // namespace dtessl
