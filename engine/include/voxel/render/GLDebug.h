#pragma once

namespace voxel::gl {

// Logs driver info and, in debug builds, hooks up KHR_debug output.
void initDebugOutput();
void logDriverInfo();

} // namespace voxel::gl
