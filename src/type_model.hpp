#pragma once

#include "dtessl/dtessl.hpp"

#include <cstddef>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dtessl::internal {

struct FiniteDomainSpec {
  enum class Kind { Enumeration, IntegerRange };
  Kind kind{Kind::Enumeration};
  std::vector<Value> values;
  ExactInt begin{0};
  ExactInt stride{1};
  ExactInt end{0};

  friend bool operator==(const FiniteDomainSpec&,
                         const FiniteDomainSpec&) = default;
};

struct DataType {
  enum class Kind {
    Bool,
    Int,
    Rational,
    String,
    List,
    Set,
    Map,
    Bag,
    Tuple,
    Relation,
    Named,
    Option,
    Result,
  };

  Kind kind{Kind::Bool};
  std::string name;
  std::shared_ptr<DataType> first;
  std::shared_ptr<DataType> second;
  std::vector<DataType> elements;
  bool direct_relation_row{false};
  std::string specific_trait;
  std::shared_ptr<FiniteDomainSpec> finite_domain;

  explicit DataType(Kind value = Kind::Bool) : kind(value) {}
  DataType(Kind value, DataType nested);
  DataType(Kind value, DataType key, DataType item);
  DataType(Kind value, std::string identity);
  DataType(Kind value, std::vector<DataType> fields);
  DataType(const DataType&);
  DataType(DataType&&) noexcept;
  DataType& operator=(const DataType&);
  DataType& operator=(DataType&&) noexcept;
  ~DataType();

  friend bool operator==(const DataType& left, const DataType& right);
};

inline DataType bool_type() { return DataType(DataType::Kind::Bool); }
inline DataType int_type() { return DataType(DataType::Kind::Int); }
inline DataType rational_type() { return DataType(DataType::Kind::Rational); }
inline DataType string_type() { return DataType(DataType::Kind::String); }

struct TypeField {
  std::string name;
  DataType type;
};

struct VariantConstructor {
  std::string name;
  std::optional<DataType> payload;
};

struct TypeDefinition {
  enum class Kind { Record, Variant, Newtype, Name };
  Kind kind{Kind::Record};
  std::string name;
  std::vector<TypeField> fields;
  std::vector<VariantConstructor> constructors;
  std::optional<DataType> underlying;
};

using TypeRegistry = std::map<std::string, TypeDefinition, std::less<>>;
using TypeEnvironment = std::map<std::string, DataType, std::less<>>;

std::string type_identity(const DataType& type);
std::optional<std::pair<ExactInt, ExactInt>> integer_trait_bounds(std::string_view trait);
bool finite_trait_accepts(const Value& value, const DataType& type,
                          const TypeRegistry& types);
bool same_base_type(const DataType& left, const DataType& right);
bool static_type_constraint_accepts(const Value& value, const DataType& type,
                                    const TypeRegistry& types);
std::optional<std::vector<Value>> generate_static_constraint_domain(
    const DataType& type, const TypeRegistry& types);
bool value_matches_base_type(const Value& value, const DataType& type,
                             const TypeRegistry& types);
bool value_matches_type(const Value& value, const DataType& type,
                        const TypeRegistry& types);

}  // namespace dtessl::internal
