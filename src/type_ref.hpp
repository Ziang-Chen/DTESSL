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

struct DataType;

// AST nodes own immutable type annotations. Empty handles represent an
// absent payload or an expression whose type has not been resolved yet.
class TypeRef {
 public:
  TypeRef() = default;
  TypeRef(DataType value);
  explicit operator bool() const noexcept { return static_cast<bool>(value_); }
  const DataType& operator*() const { return *value_; }
  const DataType* get() const noexcept { return value_.get(); }
  const DataType* operator->() const noexcept { return get(); }
  friend bool operator==(const TypeRef& left, const TypeRef& right);

 private:
  std::shared_ptr<const DataType> value_;
};

struct TypeField {
  std::string name;
  TypeRef type;
};

struct VariantConstructor {
  std::string name;
  TypeRef payload;
};

struct TypeDefinition {
  enum class Kind { Record, Variant, Newtype, Name };
  Kind kind{Kind::Record};
  std::string name;
  std::vector<TypeField> fields;
  std::vector<VariantConstructor> constructors;
  TypeRef underlying;
};

using TypeRegistry = std::map<std::string, TypeDefinition, std::less<>>;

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
