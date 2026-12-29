#include "value.hpp"

#include <cstdio>
#include <iomanip>
#include <sstream>
#include <utility>

namespace m2energetic {
namespace detail {

const Value *Value::find(const std::string &key) const
{
    const auto found = object.find(key);
    return found == object.end() ? nullptr : &found->second;
}

Value *Value::find(const std::string &key)
{
    const auto found = object.find(key);
    return found == object.end() ? nullptr : &found->second;
}

Value Value::null()
{
    return Value{};
}

Value Value::boolean(bool value)
{
    Value result;
    result.type = Type::Bool;
    result.text = value ? "true" : "false";
    return result;
}

Value Value::integer(long long value)
{
    Value result;
    result.type = Type::Integer;
    result.text = std::to_string(value);
    return result;
}

Value Value::floating(const std::string &value)
{
    Value result;
    result.type = Type::Float;
    result.text = value;
    return result;
}

Value Value::string(const std::string &value)
{
    Value result;
    result.type = Type::String;
    result.text = value;
    return result;
}

Value Value::arrayValue(std::vector<Value> values)
{
    Value result;
    result.type = Type::Array;
    result.array = std::move(values);
    return result;
}

Value Value::objectValue(std::map<std::string, Value> values)
{
    Value result;
    result.type = Type::Object;
    result.object = std::move(values);
    return result;
}

std::string valueTypeName(const Value &value)
{
    switch (value.type) {
        case Value::Type::Null: return "null";
        case Value::Type::Bool: return "bool";
        case Value::Type::Integer: return "integer";
        case Value::Type::Float: return "float";
        case Value::Type::String: return "string";
        case Value::Type::Array: return "array";
        case Value::Type::Object: return "object";
    }
    return "unsupported";
}

std::string valueScalarText(const Value &value)
{
    switch (value.type) {
        case Value::Type::Null: return "null";
        case Value::Type::Bool: return value.text;
        case Value::Type::Integer:
        case Value::Type::Float:
        case Value::Type::String: return value.text;
        case Value::Type::Array: return "array";
        case Value::Type::Object: return "object";
    }
    return "unsupported";
}

} // namespace detail
} // namespace m2energetic
