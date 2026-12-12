#include "voxel/render/GLDebug.h"
#include "voxel/core/Log.h"
#include <glad/gl.h>

namespace voxel::gl {

void logDriverInfo() {
    log::info("OpenGL ", reinterpret_cast<const char*>(glGetString(GL_VERSION)));
    log::info("Renderer: ", reinterpret_cast<const char*>(glGetString(GL_RENDERER)));
    log::info("Vendor: ", reinterpret_cast<const char*>(glGetString(GL_VENDOR)));
}

#ifdef VOXEL_DEBUG
static void GLAPIENTRY onMessage(GLenum, GLenum type, GLuint id, GLenum severity, GLsizei,
                                 const GLchar* message, const void*) {
    if (severity == GL_DEBUG_SEVERITY_NOTIFICATION) return;
    if (type == GL_DEBUG_TYPE_ERROR || severity == GL_DEBUG_SEVERITY_HIGH)
        log::error("GL [", id, "] ", message);
    else
        log::warn("GL [", id, "] ", message);
}
#endif

void initDebugOutput() {
#ifdef VOXEL_DEBUG
    GLint flags = 0;
    glGetIntegerv(GL_CONTEXT_FLAGS, &flags);
    if (!(flags & GL_CONTEXT_FLAG_DEBUG_BIT)) {
        log::warn("No debug context; GL debug output disabled");
        return;
    }
    glEnable(GL_DEBUG_OUTPUT);
    glEnable(GL_DEBUG_OUTPUT_SYNCHRONOUS); // so a breakpoint in onMessage shows the offending call
    glDebugMessageCallback(onMessage, nullptr);
    log::info("GL debug output enabled");
#endif
}

} // namespace voxel::gl
