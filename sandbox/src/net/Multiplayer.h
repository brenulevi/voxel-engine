#pragma once
#include "vehicles/NavLights.h"
#include "voxel/net/NetSession.h"
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace voxel { class Scene; class VoxelObject; }

namespace game {

// The game's multiplayer, on the engine's NetSession: everyone flies their own airplane and sees the
// others', and blasts (clicks, crashes) carve the same craters everywhere.
//
// - Each player's airplane is an entity they own (kind kAirplane). Remote airplanes are built from
//   the same model and added as kinematic bodies: moved to where the network says each physics step,
//   they push debris and can be hit, but nothing pushes them.
// - Blasts go through the host so every peer applies them in the same order: a client asks
//   (kBlastRequest), the host applies it and tells everyone (kBlast). A blast the sender already
//   made itself (an airplane crash) isn't made twice there. The host keeps the list and sends it
//   to whoever joins later. Terrain::addCrater makes sure tiles that aren't loaded get them too.
//
// Start with NET_HOST=port or NET_JOIN=host:port, NET_PASSWORD=... to keep strangers out (NET_LOSS=0..1, NET_LATENCY=ms, NET_JITTER=ms to
// try bad networks), or from the Multiplayer panel.
class Multiplayer {
public:
    enum Kind : uint16_t { kAirplane = 1 };
    enum Message : uint8_t { kBlastRequest = 1, kBlast = 2 };

    // How the game makes a blast: carve the scene, effects, remember it in the terrain.
    std::function<void(glm::vec3 at, float radius, float strength)> applyBlast;

    Multiplayer();
    ~Multiplayer();

    void readEnv();
    bool host(uint16_t port);
    bool join(const std::string& address);
    void leave(voxel::Scene& scene);
    // After Scene::clear(): the remote airplanes are gone (rebuilt at their next state), and ours
    // gets a new entity when there is one again.
    void sceneCleared();
    bool online() const { return m_net.online(); }
    voxel::net::NetSession& session() { return m_net; }
    const voxel::net::NetSession& session() const { return m_net; }

    // Every frame: the local airplane's state out (null: none right now), network in.
    void update(voxel::Scene& scene, const voxel::VoxelObject* localPlane, double now);
    // Every physics step, before Scene::fixedUpdate: remote airplanes move to where they were.
    void fixedUpdate(voxel::Scene& scene, float dt);

    // A blast made here: everyone gets it. alreadyApplied: the caller made it itself (a crash);
    // otherwise it is made through applyBlast (at once when offline or hosting, else when the host
    // confirms it).
    void blast(glm::vec3 at, float radius, float strength, bool alreadyApplied);

    // Every blast of this session so far (on every peer), oldest first: to carve again into a
    // terrain that was made after them.
    struct Blast {
        glm::vec3 at;
        float radius, strength;
        voxel::net::PeerId by;
        bool appliedByOwner;
    };
    const std::vector<Blast>& blasts() const { return m_blasts; }

    // Remote airplanes' lights.
    void emitLights(float alpha, double time, std::vector<voxel::LightSprite>& sprites,
                    std::vector<voxel::PointLight>& lights) const;
    // Remote airplanes (in the scene), e.g. to show markers.
    std::vector<const voxel::VoxelObject*> remotePlanes() const;

    void ui(voxel::Scene& scene); // ImGui panel

private:
    struct Remote {
        voxel::net::PeerId owner = 0;
        voxel::VoxelObject* object = nullptr; // owned by the scene, null until its first state
        NavLights lights;
    };
    void onMessage(voxel::net::PeerId from, uint8_t type, voxel::net::ByteReader& r);
    void hostBlast(const Blast& b); // host: apply and tell everyone
    void sendBlast(voxel::net::PeerId to, const Blast& b);
    void dropRemote(voxel::Scene& scene, voxel::net::EntityId id);

    voxel::net::NetSession m_net;
    voxel::net::EntityId m_localEntity = 0;
    const voxel::VoxelObject* m_localObject = nullptr;
    std::unordered_map<voxel::net::EntityId, Remote> m_remotes;
    std::vector<voxel::net::EntityId> m_despawned; // to take out of the scene on the next update
    std::vector<Blast> m_blasts;                   // the host sends them to late joiners
    double m_netTime = 0.0;                        // time() at the last update
    float m_stepTime = 0.0f;                       // physics time run since then
    voxel::Scene* m_scene = nullptr;               // for callbacks that need it
    char m_joinAddress[64] = "127.0.0.1:27015";
    int m_hostPort = 27015;
    // Host: blasts each player may still ask for (a few a second, so nobody can flood the others).
    struct BlastBudget {
        float tokens = 8.0f;
        double time = 0.0;
    };
    static constexpr float kBlastsPerSecond = 4.0f, kBlastBurst = 8.0f;
    std::unordered_map<voxel::net::PeerId, BlastBudget> m_blastBudget;
};

} // namespace game
