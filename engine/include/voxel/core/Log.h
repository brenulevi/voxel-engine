#pragma once
#include <iostream>
#include <sstream>
#include <utility>

namespace voxel::log {

enum class Level { Info, Warn, Error };

template <typename... Args>
void write(Level level, Args&&... args) {
    std::ostringstream ss;
    (ss << ... << std::forward<Args>(args));
    const char* tag = level == Level::Info ? "[info] " : level == Level::Warn ? "[warn] " : "[error] ";
    (level == Level::Error ? std::cerr : std::cout) << tag << ss.str() << std::endl; // flush so logs survive crashes
}

template <typename... Args> void info(Args&&... a)  { write(Level::Info,  std::forward<Args>(a)...); }
template <typename... Args> void warn(Args&&... a)  { write(Level::Warn,  std::forward<Args>(a)...); }
template <typename... Args> void error(Args&&... a) { write(Level::Error, std::forward<Args>(a)...); }

} // namespace voxel::log
