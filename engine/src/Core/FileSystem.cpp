#include "vlk/Core/FileSystem.hpp"

#include "vlk/Core/Assert.hpp"
#include "vlk/Core/Log.hpp"

#include <climits>

#if defined(VLK_PLATFORM_LINUX)
    #include <unistd.h>
#elif defined(VLK_PLATFORM_MACOS)
    #include <mach-o/dyld.h>
#elif defined(VLK_PLATFORM_WINDOWS)
    #include <windows.h>
#endif

#include <fstream>

namespace vlk {
namespace fs {

namespace {

std::filesystem::path& basePath() {
    static std::filesystem::path s_base;
    return s_base;
}

} // namespace

// -- Paths -------------------------------------------------------------------

void Paths::initFromExecutable() {
    std::filesystem::path exePath;

#if defined(VLK_PLATFORM_LINUX)
    char buffer[PATH_MAX];
    ssize_t len = ::readlink("/proc/self/exe", buffer, sizeof(buffer) - 1);
    if (len > 0) {
        buffer[len] = '\0';
        exePath = buffer;
    }
#elif defined(VLK_PLATFORM_MACOS)
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::string buffer(size + 1, '\0');
    if (_NSGetExecutablePath(buffer.data(), &size) == 0)
        exePath = buffer.c_str();
#elif defined(VLK_PLATFORM_WINDOWS)
    char buffer[MAX_PATH];
    if (GetModuleFileNameA(nullptr, buffer, MAX_PATH) > 0)
        exePath = buffer;
#endif

    if (exePath.empty()) {
        VLK_LOG_WARN("Could not resolve executable directory; asset paths must "
                     "be set explicitly via Paths::setBase()");
        return;
    }

    basePath() = exePath.parent_path();
    VLK_LOG_DEBUG("Asset root: {}", basePath().string());
}

void Paths::setBase(const std::filesystem::path& base) {
    basePath() = base;
    VLK_LOG_DEBUG("Asset root set to: {}", basePath().string());
}

const std::filesystem::path& Paths::base() {
    return basePath();
}

std::filesystem::path Paths::assetPath(std::string_view relative) {
    if (basePath().empty())
        VLK_LOG_WARN("Paths not initialized; resolving '{}' relative to cwd", relative);
    // All engine and app assets live under <base>/assets.
    return basePath() / "assets" / std::filesystem::path(normalized(relative));
}

bool Paths::isInitialized() {
    return !basePath().empty();
}

// -- Queries -----------------------------------------------------------------

bool fileExists(std::string_view path) {
    std::error_code ec;
    return std::filesystem::exists(path, ec);
}

bool directoryExists(std::string_view path) {
    std::error_code ec;
    return std::filesystem::is_directory(path, ec);
}

// -- IO ----------------------------------------------------------------------

bool readFileText(std::string_view path, std::string& out) {
    std::ifstream file(std::filesystem::path(path), std::ios::binary);
    if (!file)
        return false;
    file.seekg(0, std::ios::end);
    const std::streamoff size = file.tellg();
    if (size < 0)
        return false;
    out.resize(static_cast<size_t>(size));
    file.seekg(0, std::ios::beg);
    file.read(out.data(), static_cast<std::streamsize>(out.size()));
    return static_cast<size_t>(file.gcount()) == out.size();
}

std::string readFileTextOrThrow(std::string_view path) {
    std::string contents;
    if (!readFileText(path, contents))
        VLK_PANIC("Failed to read file '{}'", path);
    return contents;
}

bool readFileBytes(std::string_view path, std::vector<std::byte>& out) {
    std::ifstream file(std::filesystem::path(path), std::ios::binary);
    if (!file)
        return false;
    file.seekg(0, std::ios::end);
    const std::streamoff size = file.tellg();
    if (size < 0)
        return false;
    out.resize(static_cast<size_t>(size));
    file.seekg(0, std::ios::beg);
    file.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(out.size()));
    return static_cast<size_t>(file.gcount()) == out.size();
}

std::vector<std::byte> readFileBytesOrThrow(std::string_view path) {
    std::vector<std::byte> bytes;
    if (!readFileBytes(path, bytes))
        VLK_PANIC("Failed to read file '{}'", path);
    return bytes;
}

bool writeFileText(std::string_view path, std::string_view contents) {
    std::filesystem::path p(path);
    std::error_code ec;
    if (p.has_parent_path())
        std::filesystem::create_directories(p.parent_path(), ec);
    std::ofstream file(p, std::ios::binary | std::ios::trunc);
    if (!file)
        return false;
    file.write(contents.data(), static_cast<std::streamsize>(contents.size()));
    return file.good();
}

// -- Manipulation ------------------------------------------------------------

std::string extension(std::string_view path) {
    const size_t dot = path.find_last_of('.');
    if (dot == std::string_view::npos || dot == 0)
        return {};
    // Ignore dots in directory components.
    const size_t slash = path.find_last_of("/\\");
    if (slash != std::string_view::npos && slash > dot)
        return {};
    std::string ext(path.substr(dot + 1));
    for (char& c : ext)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return ext;
}

std::string fileName(std::string_view path) {
    const size_t slash = path.find_last_of("/\\");
    return std::string(slash == std::string_view::npos ? path : path.substr(slash + 1));
}

std::string stem(std::string_view path) {
    std::string name = fileName(path);
    const size_t dot = name.find_last_of('.');
    if (dot == std::string::npos)
        return name;
    return name.substr(0, dot);
}

std::string directory(std::string_view path) {
    const size_t slash = path.find_last_of("/\\");
    if (slash == std::string_view::npos)
        return {};
    return std::string(path.substr(0, slash));
}

std::string normalized(std::string_view path) {
    std::string out;
    out.reserve(path.size());
    for (char c : path)
        out.push_back(c == '\\' ? '/' : c);
    return out;
}

std::string join(std::string_view a, std::string_view b) {
    if (a.empty())
        return std::string(b);
    if (b.empty())
        return std::string(a);
    if (a.back() == '/' || b.front() == '/')
        return std::string(a) + std::string(b);
    return std::string(a) + "/" + std::string(b);
}

} // namespace fs
} // namespace vlk
