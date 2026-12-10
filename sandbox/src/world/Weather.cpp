#include "world/Weather.h"

namespace game {

void applyWeather(voxel::CloudSettings& c, Weather w) {
    if (w == Weather::Custom) return;
    c.enabled = true;
    // Layer heights: stratus a low grey sheet, cumulus puffs, cirrus streaks high up, the storm's
    // base with the cumulus (its tower reaches ~5 km).
    c.stratus.baseHeight = 250.0f;
    c.cumulus.baseHeight = 400.0f;
    c.cirrus.baseHeight = 3000.0f;
    c.storm.baseHeight = 400.0f;
    c.stratus.enabled = c.cumulus.enabled = c.cirrus.enabled = c.storm.enabled = false;
    c.stratus.density = 0.03f;
    c.cumulus.density = 0.06f;
    c.shadowStrength = 0.85f;
    switch (w) {
    case Weather::Clear:
        c.cirrus.enabled = true;
        c.cirrus.coverage = 0.35f;
        break;
    case Weather::Fair:
        c.cumulus.enabled = c.cirrus.enabled = true;
        c.cumulus.coverage = 0.35f;
        c.cirrus.coverage = 0.5f;
        break;
    case Weather::Cloudy:
        c.stratus.enabled = c.cumulus.enabled = true;
        c.stratus.coverage = 0.5f;
        c.cumulus.coverage = 0.55f;
        break;
    case Weather::Overcast:
        c.stratus.enabled = c.cumulus.enabled = true;
        c.stratus.coverage = 0.95f;
        c.stratus.density = 0.05f;
        c.cumulus.coverage = 0.4f;
        c.shadowStrength = 0.95f;
        break;
    case Weather::Thunderstorm:
        c.storm.enabled = c.cumulus.enabled = c.cirrus.enabled = true;
        c.storm.coverage = 0.8f;
        c.cumulus.coverage = 0.45f;
        c.cirrus.coverage = 0.45f;
        c.shadowStrength = 0.95f;
        break;
    default: break;
    }
}

} // namespace game
