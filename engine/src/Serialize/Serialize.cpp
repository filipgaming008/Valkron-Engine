#include "vlk/Serialize/Serialize.hpp"

namespace vlk {

int64_t SerializeNode::asInt() const {
    if (isInt())
        return std::get<int64_t>(data_);
    if (isFloat())
        return static_cast<int64_t>(std::get<double>(data_));
    if (isBool())
        return static_cast<int64_t>(std::get<bool>(data_));
    return 0;
}

double SerializeNode::asFloat() const {
    if (isFloat())
        return std::get<double>(data_);
    if (isInt())
        return static_cast<double>(std::get<int64_t>(data_));
    if (isBool())
        return static_cast<double>(std::get<bool>(data_));
    return 0.0;
}

SerializeNode& SerializeNode::operator[](std::string_view key) {
    if (!isObject())
        makeObject();
    auto& object = asObject();
    auto it = object.find(key);
    if (it == object.end())
        it = object.try_emplace(std::string(key)).first;
    return it->second;
}

const SerializeNode* SerializeNode::find(std::string_view key) const {
    if (!isObject())
        return nullptr;
    const auto& object = asObject();
    auto it = object.find(key);
    return it == object.end() ? nullptr : &it->second;
}

SerializeNode& SerializeNode::findOrCreate(std::string_view key) {
    if (!isObject())
        makeObject();
    auto& object = asObject();
    auto it = object.find(key);
    if (it == object.end())
        it = object.try_emplace(std::string(key)).first;
    return it->second;
}

SerializeNode& SerializeNode::asElement(size_t index) {
    if (!isArray())
        makeArray();
    auto& array = asArray();
    if (index >= array.size())
        array.resize(index + 1);
    return array[index];
}

const SerializeNode* SerializeNode::at(size_t index) const {
    if (!isArray() || index >= asArray().size())
        return nullptr;
    return &asArray()[index];
}

size_t SerializeNode::size() const {
    if (isArray())
        return asArray().size();
    if (isObject())
        return asObject().size();
    if (isString())
        return asString().size();
    return 0;
}

} // namespace vlk
