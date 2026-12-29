#pragma once

#include <map>
#include <string>
#include <vector>

namespace m2energetic {
namespace detail {

struct Value {
    enum class Type {
        Null,
        Bool,
        Integer,
        Float,
        String,
        Array,
        Object,
    };

    Type type = Type::Null;
    std::string text;
    std::vector<Value> array;
    std::map<std::string, Value> object;

    bool isNull() const { return type == Type::Null; }
    bool isBool() const { return type == Type::Bool; }
    bool isInteger() const { return type == Type::Integer; }
    bool isFloat() const { return type == Type::Float; }
    bool isString() const { return type == Type::String; }
    bool isArray() const { return type == Type::Array; }
    bool isObject() const { return type == Type::Object; }

    const Value *find(const std::string &key) const;
    Value *find(const std::string &key);

    static Value null();
    static Value boolean(bool value);
    static Value integer(long long value);
    static Value floating(const std::string &value);
    static Value string(const std::string &value);
    static Value arrayValue(std::vector<Value> values = {});
    static Value objectValue(std::map<std::string, Value> values = {});
};

std::string valueTypeName(const Value &value);
std::string valueScalarText(const Value &value);

} // namespace detail
} // namespace m2energetic
