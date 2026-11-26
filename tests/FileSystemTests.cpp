#include <vlk/Core/FileSystem.hpp>

#include <gtest/gtest.h>

#include <fstream>

using namespace vlk;
using namespace vlk::fs;

namespace {

std::filesystem::path tempFile(const std::string& name, const std::string& contents) {
    std::filesystem::path dir = std::filesystem::temp_directory_path();
    std::filesystem::path file = dir / name;
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out << contents;
    return file;
}

} // namespace

TEST(FileSystem, ExtensionParsing) {
    EXPECT_EQ(extension("dir/file.png"), "png");
    EXPECT_EQ(extension("MODEL.GLB"), "glb");
    EXPECT_EQ(extension("archive.tar.gz"), "gz");
    EXPECT_EQ(extension("noext"), "");
    EXPECT_EQ(extension("/path.only/dir"), "");
    EXPECT_EQ(extension("/a.b/c.d/efg"), "");
}

TEST(FileSystem, NameParsing) {
    EXPECT_EQ(fileName("dir/file.png"), "file.png");
    EXPECT_EQ(fileName("/a/b/c"), "c");
    EXPECT_EQ(fileName("plain"), "plain");
    EXPECT_EQ(stem("dir/file.png"), "file");
    EXPECT_EQ(stem("archive.tar.gz"), "archive.tar");
    EXPECT_EQ(stem("/x/y"), "y");
    EXPECT_EQ(directory("dir/file.png"), "dir");
    EXPECT_EQ(directory("/a/b/c"), "/a/b");
    EXPECT_EQ(directory("plain"), "");
}

TEST(FileSystem, JoinAndNormalize) {
    EXPECT_EQ(join("a", "b"), "a/b");
    EXPECT_EQ(join("a/", "b"), "a/b");
    EXPECT_EQ(join("a", ""), "a");
    EXPECT_EQ(join("", "b"), "b");
    EXPECT_EQ(normalized("a\\b\\c"), "a/b/c");
}

TEST(FileSystem, ReadWriteText) {
    const std::string contents = "line1\nline2\n\x01\x02binary-ish";
    const std::filesystem::path file = tempFile("vlk_fs_test.txt", contents);

    std::string loaded;
    ASSERT_TRUE(readFileText(file.string(), loaded));
    EXPECT_EQ(loaded, contents);

    const std::string missing = (std::filesystem::temp_directory_path() / "vlk_missing_file.txt").string();
    EXPECT_FALSE(readFileText(missing, loaded));
    EXPECT_TRUE(fileExists(file.string()));
    EXPECT_FALSE(fileExists(missing));
}

TEST(FileSystem, ReadWriteBytes) {
    const std::filesystem::path file = tempFile("vlk_fs_test.bin", "abc123");
    std::vector<std::byte> bytes;
    ASSERT_TRUE(readFileBytes(file.string(), bytes));
    ASSERT_EQ(bytes.size(), 6u);
    EXPECT_EQ(bytes[0], std::byte{'a'});
    EXPECT_EQ(bytes[5], std::byte{'3'});
}

TEST(FileSystem, PathsResolve) {
    Paths::setBase("/opt/vlk");
    const std::filesystem::path p = Paths::assetPath("shaders/tri.spv");
    // generic_string() so the expectation holds on both separator conventions
    // (Windows joins with '\', the relative part keeps '/').
    EXPECT_EQ(p.generic_string(), "/opt/vlk/assets/shaders/tri.spv");
    EXPECT_TRUE(Paths::isInitialized());

    Paths::setBase("");
    EXPECT_EQ(Paths::assetPath("x.json").generic_string(), "assets/x.json");
}
