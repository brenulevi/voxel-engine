#include "SandboxApp.h"
#include "voxel/core/Log.h"
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <string>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

namespace fs = std::filesystem;

namespace {
// The folder the executable is in.
fs::path exeDir() {
#ifdef _WIN32
    wchar_t buf[MAX_PATH];
    const DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (n > 0 && n < MAX_PATH) return fs::path(buf).parent_path();
#else
    std::error_code ec;
    if (fs::path p = fs::read_symlink("/proc/self/exe", ec); !ec) return p.parent_path();
#endif
    return fs::current_path();
}

// A copied build (another computer) doesn't have the source tree the asset paths were compiled
// with: then look next to the executable (assets/ and engine-assets/), and cache maps there too.
void usePortablePathsIfNeeded(voxel::ApplicationConfig& config) {
    std::error_code ec;
    if (fs::exists(SANDBOX_ASSET_DIR, ec)) return;
    const fs::path dir = exeDir();
    config.assetRoot = (dir / "assets").generic_string();
    config.engineAssetRoot = (dir / "engine-assets").generic_string();
    if (!std::getenv("MAP_CACHE_DIR")) {
        const std::string cache = (dir / "cache" / "maps").generic_string();
#ifdef _WIN32
        _putenv_s("MAP_CACHE_DIR", cache.c_str());
#else
        setenv("MAP_CACHE_DIR", cache.c_str(), 0);
#endif
    }
}
} // namespace

int main() {
    try {
        voxel::ApplicationConfig config;
        config.window.title = "Voxel Sandbox";
        config.assetRoot = SANDBOX_ASSET_DIR;
        usePortablePathsIfNeeded(config);
        SandboxApp app(config);
        app.run();
    } catch (const std::exception& e) {
        voxel::log::error(e.what());
        return 1;
    }
    return 0;
}
