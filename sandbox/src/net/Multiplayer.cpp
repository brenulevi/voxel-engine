#include "net/Multiplayer.h"
#include "vehicles/Airplane.h"
#include "voxel/core/Log.h"
#include "voxel/physics/PhysicsWorld.h"
#include "voxel/world/Scene.h"
#include <imgui.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace game {
using namespace voxel::net;

Multiplayer::Multiplayer() {
    m_net.onMessage = [this](PeerId from, uint8_t type, ByteReader& r) { onMessage(from, type, r); };
    m_net.onEntitySpawned = [this](EntityId id, PeerId owner, uint16_t kind, ByteReader&) {
        if (kind == kAirplane) m_remotes[id].owner = owner; // built at its first state (fixedUpdate)
    };
    m_net.onEntityDespawned = [this](EntityId id) { m_despawned.push_back(id); };
    m_net.onPeerJoined = [this](PeerId peer) {
        voxel::log::info("Multiplayer: player ", peer, " joined");
        if (m_net.isHost()) // what happened before they came
            for (const Blast& b : m_blasts) sendBlast(peer, b);
    };
    m_net.onPeerLeft = [](PeerId peer) { voxel::log::info("Multiplayer: player ", peer, " left"); };
    m_net.onConnected = [this] { voxel::log::info("Multiplayer: joined as player ", m_net.localPeer()); };
    m_net.onDisconnected = [] { voxel::log::info("Multiplayer: disconnected"); };
}

Multiplayer::~Multiplayer() = default; // the scene (and the remote airplanes in it) goes away on its own

void Multiplayer::readEnv() {
    if (const char* v = std::getenv("NET_LOSS")) m_net.settings.simulatedLoss = float(std::atof(v));
    if (const char* v = std::getenv("NET_LATENCY")) m_net.settings.simulatedLatency = float(std::atof(v)) / 1000.0f;
    if (const char* v = std::getenv("NET_JITTER")) m_net.settings.simulatedJitter = float(std::atof(v)) / 1000.0f;
    if (const char* v = std::getenv("NET_PASSWORD")) m_net.settings.password = v;
    if (const char* v = std::getenv("NET_HOST")) host(uint16_t(std::atoi(v)));
    else if (const char* j = std::getenv("NET_JOIN")) join(j);
}

bool Multiplayer::host(uint16_t port) {
    m_blasts.clear();
    m_blastBudget.clear();
    m_hostPort = port;
    return m_net.host(port);
}

bool Multiplayer::join(const std::string& address) {
    m_blasts.clear();
    std::snprintf(m_joinAddress, sizeof(m_joinAddress), "%s", address.c_str());
    auto addr = Address::parse(address);
    if (!addr) {
        voxel::log::error("Multiplayer: can't read the address '", address, "' (host:port)");
        return false;
    }
    return m_net.join(*addr);
}

void Multiplayer::leave(voxel::Scene& scene) {
    m_net.disconnect();
    for (auto& [id, r] : m_remotes)
        if (r.object && scene.contains(r.object)) scene.remove(r.object);
    m_remotes.clear();
    m_despawned.clear();
    m_localEntity = 0;
    m_localObject = nullptr;
}

void Multiplayer::sceneCleared() {
    for (auto& [id, r] : m_remotes) r.object = nullptr;
    m_localObject = nullptr;
    if (m_localEntity) m_net.despawnEntity(m_localEntity);
    m_localEntity = 0;
}

void Multiplayer::dropRemote(voxel::Scene& scene, EntityId id) {
    auto it = m_remotes.find(id);
    if (it == m_remotes.end()) return;
    if (it->second.object && scene.contains(it->second.object)) scene.remove(it->second.object);
    m_remotes.erase(it);
}

void Multiplayer::update(voxel::Scene& scene, const voxel::VoxelObject* localPlane, double now) {
    m_scene = &scene;
    if (m_net.state() == NetState::Offline) return;

    // Our airplane: a new entity when it changes (respawned), none when there is none.
    if (m_net.online() && localPlane != m_localObject) {
        if (m_localEntity) m_net.despawnEntity(m_localEntity);
        m_localEntity = localPlane ? m_net.spawnEntity(kAirplane) : 0;
        m_localObject = localPlane;
    }
    if (m_localEntity && localPlane) {
        NetTransform t;
        t.position = localPlane->position;
        t.rotation = localPlane->rotation;
        if (localPlane->physicsBody != voxel::kInvalidBody) {
            t.velocity = scene.physics().pointVelocity(localPlane->physicsBody, localPlane->position);
            t.angularVelocity = scene.physics().angularVelocity(localPlane->physicsBody);
        }
        m_net.setEntityState(m_localEntity, t);
    }

    m_net.update(now);
    m_netTime = m_net.time();
    m_stepTime = 0.0f;
    if (m_net.state() == NetState::Failed || m_net.state() == NetState::Offline) {
        leave(scene);
        return;
    }
    for (EntityId id : m_despawned) dropRemote(scene, id);
    m_despawned.clear();
}

void Multiplayer::fixedUpdate(voxel::Scene& scene, float dt) {
    if (!m_net.online()) return;
    m_stepTime += dt;
    for (auto& [id, r] : m_remotes) {
        // Where it was entityDelay ago, at the end of this step.
        NetTransform t;
        if (!m_net.sampleEntity(id, m_netTime + m_stepTime - m_net.entityDelay(id), t)) continue;
        if (r.object && !scene.contains(r.object)) r.object = nullptr; // blasted apart: a new one
        if (!r.object) {
            AirplaneModel model = buildTrainerAirplane();
            model.object.name = "player " + std::to_string(r.owner);
            model.object.position = t.position;
            model.object.rotation = t.rotation;
            r.object = &scene.add(std::move(model.object), voxel::BodyType::Kinematic);
            r.lights = NavLights::fromObject(*r.object);
            voxel::log::info("Multiplayer: player ", r.owner, "'s airplane at (", t.position.x, ", ", t.position.y, ", ", t.position.z, ")");
            continue;
        }
        scene.moveKinematic(*r.object, t.position, t.rotation, dt);
    }
}

void Multiplayer::blast(glm::vec3 at, float radius, float strength, bool alreadyApplied) {
    const Blast b{at, radius, strength, m_net.localPeer(), alreadyApplied};
    if (m_net.isHost()) {
        hostBlast(b);
    } else if (m_net.online()) {
        ByteWriter w;
        w.vec3(at);
        w.f32(radius);
        w.f32(strength);
        w.u8(alreadyApplied ? 1 : 0);
        m_net.send(kHostPeer, kBlastRequest, w.data);
    } else if (!alreadyApplied && applyBlast) {
        applyBlast(at, radius, strength);
    }
}

void Multiplayer::hostBlast(const Blast& b) {
    const bool mine = b.by == m_net.localPeer();
    if (!(mine && b.appliedByOwner) && applyBlast) applyBlast(b.at, b.radius, b.strength);
    m_blasts.push_back(b);
    sendBlast(kAllPeers, b);
}

void Multiplayer::sendBlast(PeerId to, const Blast& b) {
    ByteWriter w;
    w.vec3(b.at);
    w.f32(b.radius);
    w.f32(b.strength);
    w.u16(b.by);
    w.u8(b.appliedByOwner ? 1 : 0);
    m_net.send(to, kBlast, w.data);
}

void Multiplayer::onMessage(PeerId from, uint8_t type, ByteReader& r) {
    if (type == kBlastRequest && m_net.isHost()) {
        Blast b;
        b.at = r.vec3();
        b.radius = std::clamp(r.f32(), 0.1f, 20.0f); // no 1 km blasts
        b.strength = std::clamp(r.f32(), 0.0f, 5.0f);
        b.appliedByOwner = r.u8() != 0;
        b.by = from;
        // The host's rules: real numbers, near the world, and at most a few blasts a second each.
        if (!r.ok() || !std::isfinite(b.at.x) || !std::isfinite(b.at.y) || !std::isfinite(b.at.z) ||
            glm::any(glm::greaterThan(glm::abs(b.at), glm::vec3(1e6f))) || !std::isfinite(b.radius) || !std::isfinite(b.strength))
            return;
        auto& budget = m_blastBudget[from];
        const double now = m_net.time();
        budget.tokens = std::min(kBlastBurst, budget.tokens + float(now - budget.time) * kBlastsPerSecond);
        budget.time = now;
        if (budget.tokens < 1.0f) return;
        budget.tokens -= 1.0f;
        hostBlast(b);
    } else if (type == kBlast) {
        Blast b;
        b.at = r.vec3();
        b.radius = r.f32();
        b.strength = r.f32();
        b.by = r.u16();
        b.appliedByOwner = r.u8() != 0;
        if (!r.ok()) return;
        m_blasts.push_back(b);
        if (b.by == m_net.localPeer() && b.appliedByOwner) return; // our own crash, made already
        if (applyBlast) applyBlast(b.at, b.radius, b.strength);
    }
}

void Multiplayer::emitLights(float alpha, double time, std::vector<voxel::LightSprite>& sprites,
                             std::vector<voxel::PointLight>& lights) const {
    for (const auto& [id, r] : m_remotes)
        if (r.object && r.lights.valid) r.lights.emit(*r.object, alpha, time, sprites, lights);
}

std::vector<const voxel::VoxelObject*> Multiplayer::remotePlanes() const {
    std::vector<const voxel::VoxelObject*> out;
    for (const auto& [id, r] : m_remotes)
        if (r.object) out.push_back(r.object);
    return out;
}

void Multiplayer::ui(voxel::Scene& scene) {
    if (!ImGui::CollapsingHeader("Multiplayer")) return;
    const NetState s = m_net.state();
    if (s == NetState::Offline || s == NetState::Failed) {
        if (s == NetState::Failed) {
            const NetFailure f = m_net.failure();
            ImGui::TextColored({1.0f, 0.4f, 0.3f, 1.0f}, "%s",
                               f == NetFailure::WrongPassword ? "Wrong password"
                               : f == NetFailure::Full       ? "The game is full"
                               : f == NetFailure::Socket     ? "Couldn't open the port"
                                                             : "No answer from the host");
        }
        static char password[64] = "";
        if (password[0] == 0 && !m_net.settings.password.empty())
            std::snprintf(password, sizeof(password), "%s", m_net.settings.password.c_str());
        if (ImGui::InputText("Password", password, sizeof(password), ImGuiInputTextFlags_Password))
            m_net.settings.password = password;
        ImGui::InputInt("Port", &m_hostPort);
        if (ImGui::Button("Host")) host(uint16_t(std::clamp(m_hostPort, 1, 65535)));
        ImGui::InputText("Address", m_joinAddress, sizeof(m_joinAddress));
        if (ImGui::Button("Join")) join(m_joinAddress);
        ImGui::SliderFloat("Simulated loss", &m_net.settings.simulatedLoss, 0.0f, 0.5f);
        float latency = m_net.settings.simulatedLatency * 1000.0f;
        if (ImGui::SliderFloat("Simulated latency (ms)", &latency, 0.0f, 300.0f)) m_net.settings.simulatedLatency = latency / 1000.0f;
        return;
    }
    if (s == NetState::Connecting) {
        ImGui::Text("Joining %s...", m_joinAddress);
    } else {
        const NetStats st = m_net.stats();
        ImGui::Text("%s, player %u, port %u", m_net.isHost() ? "Hosting" : "Joined", unsigned(m_net.localPeer()), unsigned(m_net.port()));
        ImGui::Text("%d connected, rtt %.0f ms, %zu remote airplanes", st.peers, st.rttMs, m_remotes.size());
        ImGui::Text("Sent %.1f KB, received %.1f KB, %d unacknowledged", st.bytesSent / 1024.0, st.bytesReceived / 1024.0, st.reliablePending);
        for (const auto& [id, r] : m_remotes)
            ImGui::Text("  player %u: %.0f ms behind", unsigned(r.owner), m_net.entityDelay(id) * 1000.0f);
    }
    if (ImGui::Button("Leave")) leave(scene);
}

} // namespace game
