#pragma once
#include "voxel/render/CloudRenderer.h"

namespace game {

// Predefined weather for the game: which cloud layers are out, how much they cover and how high
// they sit. The engine only draws whatever CloudSettings it is given. Heights are kept low enough
// for the trainer (about 5 m/s climb) to reach and fly through. At most one cumulonimbus (storm).
enum class Weather { Clear, Fair, Cloudy, Overcast, Thunderstorm, Custom };
inline constexpr const char* kWeatherNames[] = {"Clear", "Fair", "Cloudy", "Overcast", "Thunderstorm", "Custom"};

// Sets the cloud layers for a weather. Keeps wind, quality settings and the storm center. Custom
// changes nothing (layers edited by hand).
void applyWeather(voxel::CloudSettings& clouds, Weather weather);

} // namespace game
