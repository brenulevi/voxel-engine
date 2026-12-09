#include "SandboxApp.h"
#include "voxel/core/Log.h"
#include <exception>

int main() {
    try {
        voxel::ApplicationConfig config;
        config.window.title = "Voxel Sandbox";
        config.assetRoot = SANDBOX_ASSET_DIR;
        SandboxApp app(config);
        app.run();
    } catch (const std::exception& e) {
        voxel::log::error(e.what());
        return 1;
    }
    return 0;
}
