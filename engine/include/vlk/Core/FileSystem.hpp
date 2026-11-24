#pragma once

#include "vlk/Core/Defines.hpp"

#include <filesystem>
#include <string>
#include <vector>

namespace vlk {
namespace fs {

/// Global path resolution. The engine locates its asset directory once at
/// startup (next to the executable by default) and all asset loads go
/// through getAssetPath().
class VLK_API Paths {
public:
    /// Resolve the executable directory and set it as the base. Call once at
    /// startup; safe to call again to re-point the root.
    static void initFromExecutable();

    /// Explicitly set the base directory (for tests or custom layouts).
    static void setBase(const std::filesystem::path& base);

    static const std::filesystem::path& base();

    /// base() / relative
    static std::filesystem::path assetPath(std::string_view relative);

    /// True when the executable directory could not be resolved and an
    /// explicit setBase() call is required.
    static bool isInitialized();
};

// ---------------------------------------------------------------------------

VLK_API bool fileExists(std::string_view path);
VLK_API bool directoryExists(std::string_view path);

/// Reads an entire file as text (binary read, no newline translation).
VLK_API bool readFileText(std::string_view path, std::string& out);
VLK_API std::string readFileTextOrThrow(std::string_view path);

/// Reads an entire file as raw bytes.
VLK_API bool readFileBytes(std::string_view path, std::vector<std::byte>& out);
VLK_API std::vector<std::byte> readFileBytesOrThrow(std::string_view path);

/// Writes a text file, creating parent directories as needed.
VLK_API bool writeFileText(std::string_view path, std::string_view contents);

/// Lowercased extension without the dot ("png", "gltf"); empty when none.
VLK_API std::string extension(std::string_view path);

/// Filename without directories ("dir/file.png" -> "file.png").
VLK_API std::string fileName(std::string_view path);

/// Filename without extension or directories.
VLK_API std::string stem(std::string_view path);

/// Directory portion without trailing slash ("dir/file.png" -> "dir").
VLK_API std::string directory(std::string_view path);

/// Normalizes separators to '/'.
VLK_API std::string normalized(std::string_view path);

/// Joins with '/'.
VLK_API std::string join(std::string_view a, std::string_view b);

} // namespace fs
} // namespace vlk
