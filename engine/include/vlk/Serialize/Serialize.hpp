#pragma once

#include "vlk/Core/Defines.hpp"

#include <glm/glm.hpp>

#include <cstdint>
#include <cstring>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <variant>
#include <vector>

namespace vlk {

// ---------------------------------------------------------------------------
// SerializeNode — backend-agnostic value tree
// ---------------------------------------------------------------------------

/// A generic value tree that serializable objects are written into and read
/// from. Backends (JSON, binary) convert between this tree and their format.
class VLK_API SerializeNode {
public:
    enum class Type : uint8_t { Null, Bool, Int, Float, String, Array, Object };

    using Array = std::vector<SerializeNode>;
    using Object = std::map<std::string, SerializeNode, std::less<>>;

    SerializeNode() = default;
    SerializeNode(std::nullptr_t) {}
    SerializeNode(bool v) : data_(v) {}
    SerializeNode(int64_t v) : data_(v) {}
    SerializeNode(int v) : data_(static_cast<int64_t>(v)) {}
    SerializeNode(uint32_t v) : data_(static_cast<int64_t>(v)) {}
    SerializeNode(uint64_t v) : data_(static_cast<int64_t>(v)) {}
    SerializeNode(double v) : data_(v) {}
    SerializeNode(float v) : data_(static_cast<double>(v)) {}
    SerializeNode(std::string v) : data_(std::move(v)) {}
    SerializeNode(const char* v) : data_(std::string(v)) {}
    SerializeNode(std::string_view v) : data_(std::string(v)) {}
    SerializeNode(Array v) : data_(std::move(v)) {}
    SerializeNode(Object v) : data_(std::move(v)) {}

    // -- Type queries --------------------------------------------------------
    Type type() const { return static_cast<Type>(data_.index()); }
    bool isNull() const { return type() == Type::Null; }
    bool isBool() const { return type() == Type::Bool; }
    bool isInt() const { return type() == Type::Int; }
    bool isFloat() const { return type() == Type::Float; }
    bool isNumber() const { return isInt() || isFloat(); }
    bool isString() const { return type() == Type::String; }
    bool isArray() const { return type() == Type::Array; }
    bool isObject() const { return type() == Type::Object; }

    // -- Accessors (unchecked; verify type() first when unsure) --------------
    bool asBool() const { return std::get<bool>(data_); }
    int64_t asInt() const;
    double asFloat() const;
    const std::string& asString() const { return std::get<std::string>(data_); }
    std::string asStringSafe() const { return isString() ? asString() : std::string(); }
    const Array& asArray() const { return std::get<Array>(data_); }
    Array& asArray() { return std::get<Array>(data_); }
    const Object& asObject() const { return std::get<Object>(data_); }
    Object& asObject() { return std::get<Object>(data_); }

    // -- Mutation ------------------------------------------------------------
    void makeArray() { data_ = Array{}; }
    void makeObject() { data_ = Object{}; }
    void push(SerializeNode node) {
        if (!isArray())
            makeArray();
        std::get<Array>(data_).push_back(std::move(node));
    }

    /// Object access; creates the key when missing. Only meaningful on
    /// object-type nodes.
    VLK_API SerializeNode& operator[](std::string_view key);
    /// Returns nullptr when the key is absent or this is not an object.
    VLK_API const SerializeNode* find(std::string_view key) const;
    /// Object access that creates the key and node when missing.
    VLK_API SerializeNode& findOrCreate(std::string_view key);

    /// Array access; on the saving path, grows the array to reach index.
    VLK_API SerializeNode& asElement(size_t index);

    /// Read-only array access; nullptr when out of range.
    VLK_API const SerializeNode* at(size_t index) const;

    size_t size() const;
    bool empty() const { return size() == 0; }

private:
    std::variant<std::monostate, bool, int64_t, double, std::string, Array, Object> data_;
};

// ---------------------------------------------------------------------------
// Serializer — two-directional context passed through vlkSerialize() calls
// ---------------------------------------------------------------------------

/// Serializable types implement:
///     void vlkSerialize(Serializer& s) {
///         s.field("hp", hp);
///         s.field("speed", speed);
///     }
/// The same code path saves (tree built from current values) and loads
/// (values extracted from the tree; missing keys leave values untouched).
class VLK_API Serializer {
public:
    explicit Serializer(SerializeNode& root, bool saving) : root_(root), saving_(saving) {}

    bool isSaving() const { return saving_; }

    /// Raw access to the node being serialized. Escape hatch for structures
    /// the generic visitor can't express (factory-created children, etc.).
    SerializeNode& raw() { return root_; }
    const SerializeNode& raw() const { return root_; }

    /// Serializes a named member on object nodes.
    template <typename T>
    void field(std::string_view name, T& value) {
        if (saving_) {
            if (!root_.isObject())
                root_.makeObject();
            visitInto(root_.findOrCreate(name), value);
        } else {
            if (SerializeNode* child = const_cast<SerializeNode*>(root_.find(name)))
                visitInto(*child, value);
        }
    }

    /// Serializes the next element of an array node (sequential on load).
    template <typename T>
    void element(T& value) {
        if (saving_) {
            if (!root_.isArray())
                root_.makeArray();
            visitInto(root_.asElement(root_.size()), value);
        } else {
            const size_t index = arrayIndex_++;
            if (index < root_.size())
                visitInto(root_.asElement(index), value);
        }
    }

private:
    // Defined at the bottom of this header once the helpers are visible.
    template <typename T>
    void visitInto(SerializeNode& node, T& value);

    SerializeNode& root_;
    bool saving_;
    mutable size_t arrayIndex_ = 0;
};

// ---------------------------------------------------------------------------
// Value serialization helpers (the generic visitor)
// ---------------------------------------------------------------------------

namespace detail {

template <typename T>
concept HasVlkSerialize = requires(T& t, Serializer& s) { t.vlkSerialize(s); };

template <typename T>
concept Arithmetic = std::is_arithmetic_v<T> && !std::is_const_v<T>;

template <typename T>
concept EnumType = std::is_enum_v<T> && !std::is_const_v<T>;

template <typename T>
concept VectorType = requires(T& v) { typename T::value_type; v.emplace_back(); v.clear(); } &&
                     std::same_as<typename T::value_type&, typename T::value_type&>;

// GLM vector/quat support: serialized as arrays [x, y, z, ...].
template <typename T>
concept GlmVectorType = requires {
    typename T::value_type;
} && requires(T& v) {
    { v.x } -> std::convertible_to<typename T::value_type&>;
    { v.y } -> std::convertible_to<typename T::value_type&>;
    { v.z } -> std::convertible_to<typename T::value_type&>;
} && std::is_floating_point_v<typename T::value_type>;

template <typename T>
void serializeGlmVector(SerializeNode& node, T& v, bool saving) {
    using ValueType = typename T::value_type;
    constexpr int componentCount = sizeof(T) / sizeof(ValueType);
    if (saving) {
        node.makeArray();
        ValueType components[componentCount];
        std::memcpy(components, &v, sizeof(T));
        for (int i = 0; i < componentCount; ++i)
            node.push(static_cast<double>(components[i]));
    } else {
        if (!node.isArray() || node.size() < componentCount)
            return;
        ValueType components[componentCount]{};
        for (int i = 0; i < componentCount; ++i) {
            const SerializeNode* child = node.at(static_cast<size_t>(i));
            if (child && child->isNumber())
                components[i] = static_cast<ValueType>(child->asFloat());
        }
        std::memcpy(&v, components, sizeof(T));
    }
}

template <typename T>
void writeScalar(SerializeNode& node, const T& v) {
    if constexpr (std::is_same_v<T, bool>)
        node = v;
    else if constexpr (std::is_floating_point_v<T>)
        node = static_cast<double>(v);
    else
        node = static_cast<int64_t>(v);
}

/// Core recursion: writes/reads `value` into/out of `node`.
template <typename T>
void serializeValue(SerializeNode& node, T& value, Serializer& s, bool saving) {
    if constexpr (Arithmetic<T>) {
        if (saving) {
            writeScalar(node, value);
        } else {
            if (node.isNull())
                return;
            if constexpr (std::is_same_v<T, bool>) {
                if (node.isBool())
                    value = node.asBool();
            } else if constexpr (std::is_floating_point_v<T>) {
                if (node.isNumber())
                    value = static_cast<T>(node.asFloat());
            } else if (node.isNumber()) {
                value = static_cast<T>(node.asInt());
            }
        }
    } else if constexpr (EnumType<T>) {
        std::underlying_type_t<T> asIntValue{};
        if (saving)
            asIntValue = static_cast<std::underlying_type_t<T>>(value);
        serializeValue(node, asIntValue, s, saving);
        if (!saving)
            value = static_cast<T>(asIntValue);
    } else if constexpr (std::is_same_v<T, std::string>) {
        if (saving) {
            node = value;
        } else if (node.isString()) {
            value = node.asString();
        }
    } else if constexpr (std::is_same_v<T, std::string_view>) {
        // string_view members are read-only in practice; serialize via string.
        if (saving)
            node = std::string(value);
    } else if constexpr (HasVlkSerialize<T>) {
        Serializer sub(node, saving);
        value.vlkSerialize(sub);
    } else if constexpr (GlmVectorType<T>) {
        serializeGlmVector(node, value, saving);
    } else if constexpr (VectorType<T>) {
        // Sub-serializer over the vector's own node: element() must append to
        // the array node, not to the enclosing object.
        if (saving) {
            node.makeArray();
            Serializer arraySerializer(node, true);
            for (auto& elementValue : value)
                arraySerializer.element(elementValue);
        } else {
            if (!node.isArray())
                return;
            value.clear();
            value.resize(node.size());
            Serializer arraySerializer(node, false);
            for (auto& elementValue : value)
                arraySerializer.element(elementValue);
        }
    } else {
        // Unsupported type: fail loudly at compile time.
        static_assert(sizeof(T) == 0,
                      "Type is not serializable: add vlkSerialize(), or support "
                      "for it in Serialize.hpp (arithmetics, enums, std::string, "
                      "std::vector, std::optional, serializable classes).");
    }
}

// std::optional support (separate overload; T& binding of optional)
template <typename T>
void serializeValue(SerializeNode& node, std::optional<T>& value, Serializer& s, bool saving) {
    if (saving) {
        if (value.has_value())
            serializeValue(node, *value, s, saving);
        // Absent optionals are left as Null on the saving path.
    } else {
        if (node.isNull())
            return;
        value.emplace();
        serializeValue(node, *value, s, saving);
    }
}

} // namespace detail

// ---------------------------------------------------------------------------
// Serializer::visitInto — defined here after helpers
// ---------------------------------------------------------------------------

template <typename T>
void Serializer::visitInto(SerializeNode& node, T& value) {
    detail::serializeValue(node, value, *this, saving_);
}

// ---------------------------------------------------------------------------
// Convenience save/load entry points
// ---------------------------------------------------------------------------

/// Serializes `value` into a fresh tree and returns it.
template <typename T>
SerializeNode serializeToTree(T& value) {
    SerializeNode root;
    root.makeObject();
    Serializer s(root, true);
    if constexpr (detail::HasVlkSerialize<T>) {
        value.vlkSerialize(s);
    } else {
        detail::serializeValue(root, value, s, true);
    }
    return root;
}

/// Applies a tree onto `value` (missing keys leave current values in place).
/// Returns false when the tree is null.
template <typename T>
bool deserializeFromTree(const SerializeNode& tree, T& value) {
    if (tree.isNull())
        return false;
    SerializeNode& root = const_cast<SerializeNode&>(tree);
    Serializer s(root, false);
    if constexpr (detail::HasVlkSerialize<T>) {
        value.vlkSerialize(s);
    } else {
        detail::serializeValue(root, value, s, false);
    }
    return true;
}

// ---------------------------------------------------------------------------
// Reflection macros
// ---------------------------------------------------------------------------

#define VLK_FE_1(f) s.field(#f, f);
#define VLK_FE_2(f, ...) s.field(#f, f); VLK_FE_1(__VA_ARGS__)
#define VLK_FE_3(f, ...) s.field(#f, f); VLK_FE_2(__VA_ARGS__)
#define VLK_FE_4(f, ...) s.field(#f, f); VLK_FE_3(__VA_ARGS__)
#define VLK_FE_5(f, ...) s.field(#f, f); VLK_FE_4(__VA_ARGS__)
#define VLK_FE_6(f, ...) s.field(#f, f); VLK_FE_5(__VA_ARGS__)
#define VLK_FE_7(f, ...) s.field(#f, f); VLK_FE_6(__VA_ARGS__)
#define VLK_FE_8(f, ...) s.field(#f, f); VLK_FE_7(__VA_ARGS__)
#define VLK_FE_9(f, ...) s.field(#f, f); VLK_FE_8(__VA_ARGS__)
#define VLK_FE_10(f, ...) s.field(#f, f); VLK_FE_9(__VA_ARGS__)
#define VLK_FE_11(f, ...) s.field(#f, f); VLK_FE_10(__VA_ARGS__)
#define VLK_FE_12(f, ...) s.field(#f, f); VLK_FE_11(__VA_ARGS__)
#define VLK_FE_13(f, ...) s.field(#f, f); VLK_FE_12(__VA_ARGS__)
#define VLK_FE_14(f, ...) s.field(#f, f); VLK_FE_13(__VA_ARGS__)
#define VLK_FE_15(f, ...) s.field(#f, f); VLK_FE_14(__VA_ARGS__)
#define VLK_FE_16(f, ...) s.field(#f, f); VLK_FE_15(__VA_ARGS__)

#define VLK_FE_GET(f1, f2, f3, f4, f5, f6, f7, f8, f9, f10, f11, f12, f13, f14, f15, f16, n, ...) n
#define VLK_FE(...) VLK_FE_GET(__VA_ARGS__, VLK_FE_16, VLK_FE_15, VLK_FE_14, VLK_FE_13, VLK_FE_12, VLK_FE_11, VLK_FE_10, VLK_FE_9, VLK_FE_8, VLK_FE_7, VLK_FE_6, VLK_FE_5, VLK_FE_4, VLK_FE_3, VLK_FE_2, VLK_FE_1)(__VA_ARGS__)

/// Inside a serializable class body: generates the vlkSerialize implementation
/// from a list of member names.
///     struct Player { int hp; float speed; VLK_SERIALIZABLE_FIELDS(hp, speed) };
#define VLK_SERIALIZABLE_FIELDS(...)                                               \
    void vlkSerialize(::vlk::Serializer& s) { VLK_FE(__VA_ARGS__) }

/// Declares the stable type name used by registries (scripts, nodes, ...):
/// a static accessor (vlkStaticTypeName) plus the virtual override.
#define VLK_SERIALIZABLE_NAME(TypeName)                                            \
    static const char* vlkStaticTypeName() { return TypeName; }                    \
    const char* vlkTypeName() const override { return vlkStaticTypeName(); }

} // namespace vlk
