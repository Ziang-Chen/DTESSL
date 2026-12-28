#include "dtessl/value_codec.hpp"
#include "value_order.hpp"

#include <bit>
#include <limits>
#include <string>
#include <utility>

namespace dtessl {
namespace {

enum class Tag : std::uint8_t {
  Bool = 0,
  Int = 1,
  String = 2,
  StringSet = 3,
  List = 4,
  Set = 5,
  Map = 6,
  Bag = 7,
  Record = 8,
  Variant = 9,
  Newtype = 10,
  BigInt = 11,
  Rational = 12,
  Tuple = 13,
  Relation = 14,
  Name = 15,
};

void append_varuint(std::vector<std::uint8_t>& output, std::size_t value) {
  do {
    std::uint8_t byte = static_cast<std::uint8_t>(value & 0x7fU);
    value >>= 7U;
    if (value != 0) byte = static_cast<std::uint8_t>(byte | 0x80U);
    output.push_back(byte);
  } while (value != 0);
}

void append_string(std::vector<std::uint8_t>& output, const std::string& value) {
  append_varuint(output, value.size());
  output.insert(output.end(), value.begin(), value.end());
}

class Decoder {
 public:
  Decoder(std::span<const std::uint8_t> bytes, ValueCodecLimits limits)
      : bytes_(bytes), limits_(limits) {
    if (bytes_.size() > limits_.max_bytes) throw Error("canonical value exceeds byte limit");
  }

  Value value(std::size_t depth = 0) {
    if (depth > limits_.max_depth) throw Error("canonical value exceeds depth limit");
    const std::uint8_t raw_tag = byte();
    switch (static_cast<Tag>(raw_tag)) {
      case Tag::Bool: {
        const std::uint8_t raw = byte();
        if (raw > 1U) throw Error("non-canonical bool value");
        return Value(raw != 0);
      }
      case Tag::Int: {
        if (remaining() < 8U) throw Error("truncated canonical int");
        std::uint64_t raw = 0;
        for (unsigned index = 0; index < 8U; ++index) {
          raw = (raw << 8U) | byte();
        }
        return Value(std::bit_cast<std::int64_t>(raw));
      }
      case Tag::BigInt: {
        const std::uint8_t sign = byte();
        if (sign > 1U) throw Error("non-canonical big integer sign");
        const std::size_t size = varuint();
        if (size == 0 || size > limits_.max_string_bytes || size > remaining()) {
          throw Error("invalid canonical big integer magnitude");
        }
        const std::span<const std::uint8_t> magnitude = bytes_.subspan(cursor_, size);
        cursor_ += size;
        ExactInt integer = ExactInt::from_magnitude_bytes(sign != 0U, magnitude);
        if (integer.fits_int64()) throw Error("non-canonical small integer uses big tag");
        return Value(std::move(integer));
      }
      case Tag::Rational: {
        Value numerator = value(depth + 1U);
        Value denominator = value(depth + 1U);
        if (numerator.kind() != Value::Kind::Int || denominator.kind() != Value::Kind::Int) {
          throw Error("canonical rational components must be integers");
        }
        Rational rational(numerator.as_exact_int(), denominator.as_exact_int());
        if (rational.numerator() != numerator.as_exact_int() ||
            rational.denominator() != denominator.as_exact_int()) {
          throw Error("non-normalized canonical rational");
        }
        return Value(std::move(rational));
      }
      case Tag::String: return Value(string());
      case Tag::StringSet: {
        const std::size_t count = varuint();
        if (count > limits_.max_set_items) throw Error("canonical set exceeds item limit");
        StringSet set;
        std::string previous;
        bool first = true;
        for (std::size_t index = 0; index < count; ++index) {
          std::string item = string();
          if (!first && item <= previous) {
            throw Error("canonical set is not strictly sorted");
          }
          first = false;
          previous = item;
          set.values.insert(std::move(item));
        }
        return Value(std::move(set));
      }
      case Tag::List: {
        const std::size_t count = collection_count();
        ValueList list;
        list.values.reserve(count);
        for (std::size_t index = 0; index < count; ++index) {
          list.values.push_back(value(depth + 1U));
        }
        return Value(std::move(list));
      }
      case Tag::Set: {
        const std::size_t count = collection_count();
        ValueSet set;
        set.values.reserve(count);
        for (std::size_t index = 0; index < count; ++index) {
          Value item = value(depth + 1U);
          if (!set.values.empty() && canonical_compare(set.values.back(), item) >= 0) {
            throw Error("canonical generic set is not strictly sorted");
          }
          set.values.push_back(std::move(item));
        }
        return Value(std::move(set));
      }
      case Tag::Map: {
        const std::size_t count = collection_count();
        ValueMap map;
        map.entries.reserve(count);
        for (std::size_t index = 0; index < count; ++index) {
          Value key = value(depth + 1U);
          if (!map.entries.empty() && canonical_compare(map.entries.back().first, key) >= 0) {
            throw Error("canonical map keys are not strictly sorted");
          }
          Value item = value(depth + 1U);
          map.entries.emplace_back(std::move(key), std::move(item));
        }
        return Value(std::move(map));
      }
      case Tag::Bag: {
        const std::size_t count = collection_count();
        ValueBag bag;
        bag.entries.reserve(count);
        for (std::size_t index = 0; index < count; ++index) {
          Value item = value(depth + 1U);
          if (!bag.entries.empty() && canonical_compare(bag.entries.back().first, item) >= 0) {
            throw Error("canonical bag values are not strictly sorted");
          }
          const std::size_t multiplicity = varuint();
          if (multiplicity == 0) throw Error("canonical bag count must be positive");
          bag.entries.emplace_back(std::move(item), static_cast<std::uint64_t>(multiplicity));
        }
        return Value(std::move(bag));
      }
      case Tag::Record: {
        ValueRecord record;
        record.type_id = string();
        if (record.type_id.empty()) throw Error("canonical record type identity is empty");
        const std::size_t count = collection_count();
        record.fields.reserve(count);
        std::string previous;
        for (std::size_t index = 0; index < count; ++index) {
          std::string field = string();
          if (field.empty() || (!previous.empty() && field <= previous)) {
            throw Error("canonical record fields are not strictly sorted");
          }
          previous = field;
          record.fields.emplace_back(std::move(field), value(depth + 1U));
        }
        return Value(std::move(record));
      }
      case Tag::Variant: {
        ValueVariant variant;
        variant.type_id = string();
        variant.constructor = string();
        if (variant.type_id.empty() || variant.constructor.empty()) {
          throw Error("canonical variant identity is empty");
        }
        const std::size_t count = collection_count();
        if (count > 1U) throw Error("canonical variant has more than one payload");
        for (std::size_t index = 0; index < count; ++index) {
          variant.payload.push_back(value(depth + 1U));
        }
        return Value(std::move(variant));
      }
      case Tag::Newtype: {
        ValueNewtype wrapped;
        wrapped.type_id = string();
        if (wrapped.type_id.empty()) throw Error("canonical newtype identity is empty");
        wrapped.payload.push_back(value(depth + 1U));
        return Value(std::move(wrapped));
      }
      case Tag::Name: {
        ValueName name;
        name.type_id = string();
        name.atom = string();
        return Value(std::move(name));
      }
      case Tag::Tuple: {
        const std::size_t count = collection_count();
        if (count == 0) throw Error("canonical tuple must not be empty");
        ValueTuple tuple;
        tuple.fields.reserve(count);
        for (std::size_t index = 0; index < count; ++index) {
          tuple.fields.push_back(value(depth + 1U));
        }
        return Value(std::move(tuple));
      }
      case Tag::Relation: {
        const std::size_t arity = collection_count();
        if (arity == 0 || arity > relation_arity_limit) {
          throw Error("canonical relation arity is invalid");
        }
        const std::size_t count = collection_count();
        if (count > relation_row_limit) throw Error("canonical relation exceeds row budget");
        ValueRelation relation{arity, {}};
        relation.rows.reserve(count);
        for (std::size_t row_index = 0; row_index < count; ++row_index) {
          ValueTuple row;
          row.fields.reserve(arity);
          for (std::size_t column = 0; column < arity; ++column) {
            row.fields.push_back(value(depth + 1U));
          }
          if (!relation.rows.empty() &&
              !internal::relation_row_less(relation.rows.back(), row)) {
            throw Error("canonical relation rows are not strictly sorted");
          }
          relation.rows.push_back(std::move(row));
        }
        return Value(std::move(relation));
      }
    }
    throw Error("unknown canonical value tag");
  }

  void finish() const {
    if (cursor_ != bytes_.size()) throw Error("trailing bytes after canonical value");
  }

 private:
  std::size_t remaining() const noexcept { return bytes_.size() - cursor_; }

  std::uint8_t byte() {
    if (cursor_ == bytes_.size()) throw Error("truncated canonical value");
    return bytes_[cursor_++];
  }

  std::size_t varuint() {
    std::size_t value = 0;
    unsigned shift = 0;
    std::uint8_t last = 0;
    do {
      last = byte();
      if (shift >= std::numeric_limits<std::size_t>::digits ||
          static_cast<std::size_t>(last & 0x7fU) >
              (std::numeric_limits<std::size_t>::max() >> shift)) {
        throw Error("canonical length overflow");
      }
      value |= static_cast<std::size_t>(last & 0x7fU) << shift;
      shift += 7U;
    } while ((last & 0x80U) != 0);
    if (shift > 7U && (last & 0x7fU) == 0) throw Error("non-minimal canonical length");
    return value;
  }

  std::string string() {
    const std::size_t size = varuint();
    if (size > limits_.max_string_bytes) throw Error("canonical string exceeds byte limit");
    if (size > remaining()) throw Error("truncated canonical string");
    const char* begin = reinterpret_cast<const char*>(bytes_.data() + cursor_);
    cursor_ += size;
    return std::string(begin, size);
  }

  std::size_t collection_count() {
    const std::size_t count = varuint();
    if (count > limits_.max_set_items) throw Error("canonical collection exceeds item limit");
    return count;
  }

  std::span<const std::uint8_t> bytes_;
  ValueCodecLimits limits_;
  std::size_t cursor_{0};
};

}  // namespace

void encode_into(const Value& value, std::vector<std::uint8_t>& output,
                 const ValueCodecLimits& limits, std::size_t depth) {
  if (depth > limits.max_depth) throw Error("canonical value exceeds depth limit");
  switch (value.kind()) {
    case Value::Kind::Bool:
      output.push_back(static_cast<std::uint8_t>(Tag::Bool));
      output.push_back(value.as_bool() ? 1U : 0U);
      break;
    case Value::Kind::Int: {
      if (value.as_exact_int().fits_int64()) {
        output.push_back(static_cast<std::uint8_t>(Tag::Int));
        const std::uint64_t raw =
            std::bit_cast<std::uint64_t>(value.as_exact_int().to_int64());
        for (int shift = 56; shift >= 0; shift -= 8) {
          output.push_back(static_cast<std::uint8_t>(raw >> static_cast<unsigned>(shift)));
        }
      } else {
        output.push_back(static_cast<std::uint8_t>(Tag::BigInt));
        output.push_back(value.as_exact_int().is_negative() ? 1U : 0U);
        const std::vector<std::uint8_t> magnitude = value.as_exact_int().magnitude_bytes();
        if (magnitude.size() > limits.max_string_bytes) {
          throw Error("canonical integer exceeds magnitude limit");
        }
        append_varuint(output, magnitude.size());
        output.insert(output.end(), magnitude.begin(), magnitude.end());
      }
      break;
    }
    case Value::Kind::Rational:
      output.push_back(static_cast<std::uint8_t>(Tag::Rational));
      encode_into(Value(value.as_rational().numerator()), output, limits, depth + 1U);
      encode_into(Value(value.as_rational().denominator()), output, limits, depth + 1U);
      break;
    case Value::Kind::String:
      output.push_back(static_cast<std::uint8_t>(Tag::String));
      append_string(output, value.as_string());
      break;
    case Value::Kind::StringSet:
      output.push_back(static_cast<std::uint8_t>(Tag::StringSet));
      append_varuint(output, value.as_string_set().values.size());
      for (const std::string& item : value.as_string_set().values) append_string(output, item);
      break;
    case Value::Kind::List:
      output.push_back(static_cast<std::uint8_t>(Tag::List));
      if (value.as_list().values.size() > limits.max_set_items) {
        throw Error("canonical collection exceeds item limit");
      }
      append_varuint(output, value.as_list().values.size());
      for (const Value& item : value.as_list().values) {
        encode_into(item, output, limits, depth + 1U);
      }
      break;
    case Value::Kind::Set:
      output.push_back(static_cast<std::uint8_t>(Tag::Set));
      if (value.as_set().values.size() > limits.max_set_items) {
        throw Error("canonical collection exceeds item limit");
      }
      append_varuint(output, value.as_set().values.size());
      for (const Value& item : value.as_set().values) {
        encode_into(item, output, limits, depth + 1U);
      }
      break;
    case Value::Kind::Map:
      output.push_back(static_cast<std::uint8_t>(Tag::Map));
      if (value.as_map().entries.size() > limits.max_set_items) {
        throw Error("canonical collection exceeds item limit");
      }
      append_varuint(output, value.as_map().entries.size());
      for (const auto& [key, item] : value.as_map().entries) {
        encode_into(key, output, limits, depth + 1U);
        encode_into(item, output, limits, depth + 1U);
      }
      break;
    case Value::Kind::Bag:
      output.push_back(static_cast<std::uint8_t>(Tag::Bag));
      if (value.as_bag().entries.size() > limits.max_set_items) {
        throw Error("canonical collection exceeds item limit");
      }
      append_varuint(output, value.as_bag().entries.size());
      for (const auto& [item, count] : value.as_bag().entries) {
        encode_into(item, output, limits, depth + 1U);
        if (count > std::numeric_limits<std::size_t>::max()) {
          throw Error("bag count exceeds canonical platform limit");
        }
        append_varuint(output, static_cast<std::size_t>(count));
      }
      break;
    case Value::Kind::Record:
      output.push_back(static_cast<std::uint8_t>(Tag::Record));
      append_string(output, value.as_record().type_id);
      if (value.as_record().fields.size() > limits.max_set_items) {
        throw Error("canonical record exceeds field limit");
      }
      append_varuint(output, value.as_record().fields.size());
      for (const auto& [name, item] : value.as_record().fields) {
        append_string(output, name);
        encode_into(item, output, limits, depth + 1U);
      }
      break;
    case Value::Kind::Variant:
      output.push_back(static_cast<std::uint8_t>(Tag::Variant));
      append_string(output, value.as_variant().type_id);
      append_string(output, value.as_variant().constructor);
      append_varuint(output, value.as_variant().payload.size());
      for (const Value& item : value.as_variant().payload) {
        encode_into(item, output, limits, depth + 1U);
      }
      break;
    case Value::Kind::Newtype:
      output.push_back(static_cast<std::uint8_t>(Tag::Newtype));
      append_string(output, value.as_newtype().type_id);
      encode_into(value.as_newtype().payload.front(), output, limits, depth + 1U);
      break;
    case Value::Kind::Name:
      output.push_back(static_cast<std::uint8_t>(Tag::Name));
      append_string(output, value.as_name().type_id);
      append_string(output, value.as_name().atom);
      break;
    case Value::Kind::Tuple:
      output.push_back(static_cast<std::uint8_t>(Tag::Tuple));
      if (value.as_tuple().fields.empty() ||
          value.as_tuple().fields.size() > limits.max_set_items) {
        throw Error("canonical tuple has invalid arity");
      }
      append_varuint(output, value.as_tuple().fields.size());
      for (const Value& field : value.as_tuple().fields) {
        encode_into(field, output, limits, depth + 1U);
      }
      break;
    case Value::Kind::Relation:
      output.push_back(static_cast<std::uint8_t>(Tag::Relation));
      if (value.as_relation().arity == 0 ||
          value.as_relation().arity > limits.max_set_items ||
          value.as_relation().rows.size() > limits.max_set_items) {
        throw Error("canonical relation exceeds limit");
      }
      append_varuint(output, value.as_relation().arity);
      append_varuint(output, value.as_relation().rows.size());
      for (const ValueTuple& row : value.as_relation().rows) {
        for (const Value& field : row.fields) {
          encode_into(field, output, limits, depth + 1U);
        }
      }
      break;
  }
  if (output.size() > limits.max_bytes) throw Error("canonical value exceeds byte limit");
}

std::vector<std::uint8_t> encode_value(const Value& value, ValueCodecLimits limits) {
  std::vector<std::uint8_t> output;
  encode_into(value, output, limits, 0);
  return output;
}

Value decode_value(std::span<const std::uint8_t> bytes, ValueCodecLimits limits) {
  Decoder decoder(bytes, limits);
  Value result = decoder.value();
  decoder.finish();
  return result;
}

}  // namespace dtessl
