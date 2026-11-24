#include <vlk/Core/Hash.hpp>

#include <gtest/gtest.h>

using namespace vlk;

TEST(Hash, Fnv1a64KnownValues) {
    // Reference FNV-1a 64-bit values.
    EXPECT_EQ(fnv1a64(""), 0xcbf29ce484222325ULL);
    EXPECT_EQ(fnv1a64("a"), 0xaf63dc4c8601ec8cULL);
    EXPECT_EQ(fnv1a64("foobar"), 0x85944171f73967e8ULL);
    EXPECT_EQ(fnv1a64("hello"), 0xa430d84680aabd0bULL);
}

TEST(Hash, Deterministic) {
    EXPECT_EQ(fnv1a64("jump"), fnv1a64("jump"));
    EXPECT_NE(fnv1a64("jump"), fnv1a64("Jump"));
}

TEST(Hash, StringIdEquality) {
    constexpr StringId a("jump");
    constexpr StringId b("jump");
    constexpr StringId c("fire");

    EXPECT_EQ(a, b);
    EXPECT_NE(a, c);
    EXPECT_TRUE(a.isValid());
    EXPECT_EQ(a.hash(), fnv1a64("jump"));
}

TEST(Hash, StringIdNameLookup) {
    const StringId id = VLK_STRING_ID(registered_name);
    EXPECT_EQ(StringId::nameFor(id.hash()), "registered_name");

    // Unknown hash falls back to a formatted placeholder.
    const std::string unknown = StringId::nameFor(0x1234567890abcdefULL);
    EXPECT_EQ(unknown, "<1234567890abcdef>");
}
