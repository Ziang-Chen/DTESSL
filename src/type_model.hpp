#pragma once

#include "type_ref.hpp"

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
  std::shared_ptr<const DataType> first;
  std::shared_ptr<const DataType> second;
  std::vector<DataType> elements;
  bool direct_relation_row{false};
  std::string specific_trait;
  std::shared_ptr<const FiniteDomainSpec> finite_domain;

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

using TypeEnvironment = std::map<std::string, DataType, std::less<>>;

}  // namespace dtessl::internal
