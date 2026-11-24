#include "vlk/Serialize/JsonSerializer.hpp"

#include "vlk/Core/Log.hpp"

#include <nlohmann/json.hpp>

namespace vlk {

using Json = nlohmann::json;

namespace {

Json toJsonValue(const SerializeNode& node) {
    switch (node.type()) {
        case SerializeNode::Type::Null: return Json(nullptr);
        case SerializeNode::Type::Bool: return Json(node.asBool());
        case SerializeNode::Type::Int: return Json(node.asInt());
        case SerializeNode::Type::Float: return Json(node.asFloat());
        case SerializeNode::Type::String: return Json(node.asString());
        case SerializeNode::Type::Array: {
            Json array = Json::array();
            for (const SerializeNode& child : node.asArray())
                array.push_back(toJsonValue(child));
            return array;
        }
        case SerializeNode::Type::Object: {
            Json object = Json::object();
            for (const auto& [key, child] : node.asObject())
                object[key] = toJsonValue(child);
            return object;
        }
    }
    return Json(nullptr);
}

SerializeNode fromJsonValue(const Json& json) {
    switch (json.type()) {
        case Json::value_t::null: return SerializeNode(nullptr);
        case Json::value_t::boolean: return SerializeNode(json.get<bool>());
        case Json::value_t::number_integer: return SerializeNode(json.get<int64_t>());
        case Json::value_t::number_unsigned: return SerializeNode(static_cast<int64_t>(json.get<uint64_t>()));
        case Json::value_t::number_float: return SerializeNode(json.get<double>());
        case Json::value_t::string: return SerializeNode(json.get<std::string>());
        case Json::value_t::array: {
            SerializeNode node(SerializeNode::Array{});
            for (const Json& child : json)
                node.push(fromJsonValue(child));
            return node;
        }
        case Json::value_t::object: {
            SerializeNode node(SerializeNode::Object{});
            for (auto it = json.begin(); it != json.end(); ++it)
                node[it.key()] = fromJsonValue(it.value());
            return node;
        }
        default: break;
    }
    return SerializeNode(nullptr);
}

} // namespace

std::string JsonSerializer::toJson(const SerializeNode& tree, int indent) {
    return toJsonValue(tree).dump(indent < 0 ? -1 : indent);
}

bool JsonSerializer::fromJson(std::string_view json, SerializeNode& out) {
    try {
        Json parsed = Json::parse(json, nullptr, false);
        if (parsed.is_discarded()) {
            VLK_LOG_ERROR("JSON parse error in input of length {}", json.size());
            return false;
        }
        out = fromJsonValue(parsed);
        return true;
    } catch (const std::exception& e) {
        VLK_LOG_ERROR("JSON parse error: {}", e.what());
        return false;
    }
}

} // namespace vlk
