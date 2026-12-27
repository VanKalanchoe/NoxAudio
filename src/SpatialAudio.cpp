#include "NoxAudio/SpatialAudio.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include "AudioLogInternal.h"
#include "NoxAudio/AudioHooks.h"

namespace NoxAudio
{
    namespace
    {
        constexpr double kRebaseCells = 0.75;
        constexpr int32_t kOcclusionSamples = 16;
        constexpr int32_t kTransmissionRays = 3;
        constexpr double kNarrowMeters = 1.0;
        constexpr double kTinyMeters = 0.08;
        constexpr std::chrono::milliseconds kSettleTime{ 500 };
        // How often the scene for occlusion is built again at most while things move: 50 ms late is not heard.
        constexpr std::chrono::milliseconds kBuildInterval{ 50 };
        constexpr size_t kMostChanges = 4096;
        constexpr int32_t kMaxRays = 16384;
        constexpr int32_t kDiffuseSamples = 32;

        struct SubScene
        {
            IPLScene Scene = nullptr;
            IPLStaticMesh Mesh = nullptr;
            AcousticMeshRead Read;
            std::shared_ptr<const AcousticMesh> Data;
            bool Reading = false;
            bool Building = false;              // handed to the worker, which sets Built
            std::atomic<bool> Built{ false };
            bool Failed = false;
            uint64_t Triangles = 0;
            glm::vec3 Size{ 0.0f }; // its box, in the mesh's own units
        };

        struct PlacedInstance
        {
            std::string MeshKey;
            glm::dmat4 World{ 1.0 };
            bool Placed = false; // in the scenes, or on the way there
            std::chrono::steady_clock::time_point MovedAt{};
        };

        // What has to happen to one thing in a scene: placed there like this, or gone (no SubScene).
        struct Change
        {
            IPLScene SubScene = nullptr;
            glm::dmat4 World{ 1.0 };
        };

        // One Steam Audio scene. Adding meshes and building its tree takes milliseconds, up to a second for a whole level, so only the
        // worker thread does it, from the changes collected since the scene was built last. The game thread leaves a scene alone while
        // it is built.
        struct SceneCopy
        {
            struct Placed
            {
                IPLInstancedMesh Mesh = nullptr;
                IPLScene SubScene = nullptr;
            };
            IPLScene Scene = nullptr;
            glm::dvec3 Origin{ 0.0 };
            std::unordered_map<uint64_t, Change> Pending; // the game thread's
            std::unordered_map<uint64_t, Change> Changes; // the worker's while it builds
            std::unordered_map<uint64_t, Placed> Meshes;  // the worker's while it builds
        };

        struct State
        {
            IPLContext Context = nullptr;
            IPLHRTF Hrtf = nullptr;
            IPLEmbreeDevice Embree = nullptr; // null: not on this processor, Steam Audio's own ray tracer instead
            // Occlusion is traced on the game thread, in the front one of two scenes; the other is built meanwhile, then they change places.
            std::array<SceneCopy, 2> Direct;
            int Front = 0;
            IPLSimulator Simulator = nullptr;
            SceneCopy Reflect;
            IPLSimulator ReflectSimulator = nullptr;
            uint32_t SampleRate = 48000;
            uint32_t FrameSize = 256;
            glm::dvec3 Origin{ 0.0 };
            glm::dvec3 ListenerPosition{ 0.0 };
            glm::quat ListenerOrientation{ 1.0f, 0.0f, 0.0f, 0.0f };
            std::unordered_map<std::string, SubScene> Meshes;
            std::unordered_map<uint64_t, PlacedInstance> Instances;
            std::unordered_set<uint64_t> Unsettled; // narrow ones that moved a moment ago: not in the scenes (Counts)
            bool SimulatorDirty = false;

            std::array<IPLSource, SpatialAudio::MaxReflectionSources> Pool{};
            std::array<bool, SpatialAudio::MaxReflectionSources> PoolAdded{};
            std::array<bool, SpatialAudio::MaxReflectionSources> PoolHasResults{};
            SpatialAudio::ReflectionSettings Settings;
            // The worker: builds meshes and scenes and runs the reflections, one after the other.
            std::thread Worker;
            std::mutex WorkMutex;
            std::condition_variable WorkWake;
            std::vector<SubScene*> MeshWork;
            bool DirectRequested = false;
            bool ReflectRequested = false;
            bool Quit = false;
            std::atomic<int> MeshesBuilding{ 0 };
            std::atomic<bool> DirectBuilding{ false }; // the back scene is the worker's
            std::atomic<bool> DirectBuilt{ false };
            std::chrono::steady_clock::time_point DirectStarted{};
            std::atomic<bool> ReflectRunning{ false };
            std::atomic<bool> ReflectFinished{ false };
            std::atomic<float> ReflectMilliseconds{ 0.0f };

            struct ProbeBatchEntry
            {
                Ref<AcousticData> Data;
                IPLProbeBatch Batch = nullptr;
                bool Added = false;
            };
            std::unordered_map<uint64_t, ProbeBatchEntry> Batches;
            std::vector<IPLProbeBatch> RetiredBatches;
            IPLSource ListenerSource = nullptr;
            bool ListenerAdded = false;
            bool ListenerHasResults = false;
            float ListenerIrSeconds = 1.0f;
            std::array<IPLSource, SpatialAudio::MaxPathingSources> PathPool{};
            std::array<bool, SpatialAudio::MaxPathingSources> PathAdded{};
            std::array<bool, SpatialAudio::MaxPathingSources> PathHasResults{};
            struct PathCurve
            {
                AudioAttenuation Attenuation = AudioAttenuation::Inverse;
                float MinDistance = 1.0f;
                float MaxDistance = 50.0f;
            };
            std::array<PathCurve, SpatialAudio::MaxPathingSources> PathCurves{};
            bool RunReflections = false;
            bool RunPathing = false;
        };
        State* s_State = nullptr;
        uint32_t s_MaterialVersion = 1;

        void IPLCALL SteamAudioLogCallback(IPLLogLevel level, const char* message)
        {
            std::string text(message ? message : "");
            while (!text.empty() && (text.back() == '\n' || text.back() == '\r'))
                text.pop_back();
            if (level == IPL_LOGLEVEL_ERROR)
                NOXAUDIO_ERROR("Steam Audio: {}", text);
            else if (level == IPL_LOGLEVEL_WARNING)
                NOXAUDIO_WARN("Steam Audio: {}", text);
        }

        std::string MeshKey(const SpatialAudio::Instance& instance)
        {
            std::string key = "asset:" + std::to_string(static_cast<uint64_t>(instance.Mesh)) + ':' + std::to_string(instance.FirstSubmesh) + ':' +
                              std::to_string(instance.SubmeshCount) + ':';
            for (AcousticMaterial material : instance.Materials)
                key += static_cast<char>('a' + static_cast<int>(material));
            return key;
        }

        IPLMatrix4x4 AcousticTransform(const glm::dvec3& origin, const glm::dmat4& world)
        {
            const double metersPerUnit = static_cast<double>(WorldUnits::ToMeters(1.0f));
            glm::dmat4 relative = world;
            relative[3] -= glm::dvec4(origin, 0.0);
            const glm::dmat4 transform = glm::dmat4(glm::dmat3(metersPerUnit)) * relative;
            IPLMatrix4x4 out{};
            for (int row = 0; row < 4; ++row)
                for (int column = 0; column < 4; ++column)
                    out.elements[row][column] = static_cast<float>(transform[column][row]);
            out.elements[3][0] = out.elements[3][1] = out.elements[3][2] = 0.0f;
            out.elements[3][3] = 1.0f;
            return out;
        }

        IPLCoordinateSpace3 ListenerSpace(const State& state, IPLVector3 origin)
        {
            const glm::quat& q = state.ListenerOrientation;
            const glm::vec3 right = q * glm::vec3(1.0f, 0.0f, 0.0f);
            const glm::vec3 up = q * glm::vec3(0.0f, 1.0f, 0.0f);
            const glm::vec3 ahead = q * glm::vec3(0.0f, 0.0f, -1.0f);
            IPLCoordinateSpace3 space{};
            space.right = { right.x, right.y, right.z };
            space.up = { up.x, up.y, up.z };
            space.ahead = { ahead.x, ahead.y, ahead.z };
            space.origin = origin;
            return space;
        }

        // Embree keeps the placed meshes in a tree. Steam Audio's own ray tracer tests every ray against each of them, one after the
        // other: a few hundred moving meshes and a dozen sounds were 10 ms of every frame on the game thread. A scene and the scenes
        // placed in it have to be of the same type.
        IPLSceneType SceneType(const State& state) { return state.Embree ? IPL_SCENETYPE_EMBREE : IPL_SCENETYPE_DEFAULT; }

        IPLSceneSettings SceneSettings(const State& state)
        {
            IPLSceneSettings settings{};
            settings.type = SceneType(state);
            settings.embreeDevice = state.Embree;
            return settings;
        }

        bool BuildSubScene(State& state, SubScene& sub, const AcousticMesh& mesh)
        {
            const size_t triangles = mesh.Indices.size() / 3;
            if (triangles == 0 || mesh.Vertices.empty())
                return false;
            IPLSceneSettings sceneSettings = SceneSettings(state);
            if (iplSceneCreate(state.Context, &sceneSettings, &sub.Scene) != IPL_STATUS_SUCCESS)
                return false;
            std::vector<IPLVector3> vertices(mesh.Vertices.size());
            for (size_t i = 0; i < vertices.size(); ++i)
                vertices[i] = { mesh.Vertices[i].x, mesh.Vertices[i].y, mesh.Vertices[i].z };
            std::vector<IPLTriangle> indices(triangles);
            for (size_t t = 0; t < triangles; ++t)
                for (int corner = 0; corner < 3; ++corner)
                    indices[t].indices[corner] = static_cast<IPLint32>(mesh.Indices[t * 3 + corner]);

            std::vector<AcousticMaterial> used;
            std::vector<IPLint32> materialIndices(triangles, 0);
            for (size_t t = 0; t < triangles; ++t)
            {
                const AcousticMaterial material = t < mesh.TriangleMaterials.size() ? mesh.TriangleMaterials[t] : AcousticMaterial::Generic;
                auto found = std::find(used.begin(), used.end(), material);
                if (found == used.end())
                    found = used.insert(used.end(), material);
                materialIndices[t] = static_cast<IPLint32>(found - used.begin());
            }
            std::vector<IPLMaterial> materials(used.size());
            for (size_t m = 0; m < used.size(); ++m)
            {
                const AcousticMaterialProperties& properties = GetAcousticMaterialProperties(used[m]);
                std::memcpy(materials[m].absorption, properties.Absorption, sizeof(materials[m].absorption));
                materials[m].scattering = properties.Scattering;
                std::memcpy(materials[m].transmission, properties.Transmission, sizeof(materials[m].transmission));
            }
            IPLStaticMeshSettings meshSettings{};
            meshSettings.numVertices = static_cast<IPLint32>(vertices.size());
            meshSettings.numTriangles = static_cast<IPLint32>(triangles);
            meshSettings.numMaterials = static_cast<IPLint32>(materials.size());
            meshSettings.vertices = vertices.data();
            meshSettings.triangles = indices.data();
            meshSettings.materialIndices = materialIndices.data();
            meshSettings.materials = materials.data();
            if (iplStaticMeshCreate(sub.Scene, &meshSettings, &sub.Mesh) != IPL_STATUS_SUCCESS)
            {
                iplSceneRelease(&sub.Scene);
                return false;
            }
            iplStaticMeshAdd(sub.Mesh, sub.Scene);
            iplSceneCommit(sub.Scene);
            sub.Triangles = triangles;
            glm::vec3 low(mesh.Vertices.front().x, mesh.Vertices.front().y, mesh.Vertices.front().z), high = low;
            for (const auto& vertex : mesh.Vertices)
            {
                low = glm::min(low, glm::vec3(vertex.x, vertex.y, vertex.z));
                high = glm::max(high, glm::vec3(vertex.x, vertex.y, vertex.z));
            }
            sub.Size = high - low;
            return true;
        }

        void ReleaseSubScene(SubScene& sub)
        {
            if (sub.Mesh)
                iplStaticMeshRelease(&sub.Mesh);
            if (sub.Scene)
                iplSceneRelease(&sub.Scene);
        }

        // On the worker (or while it rests): the changes into the scene, then its tree.
        void BuildScene(SceneCopy& copy)
        {
            {
                NOXAUDIO_PROFILE_SCOPE("Acoustic Scene Changes");
                for (const auto& [key, change] : copy.Changes)
                {
                    const auto found = copy.Meshes.find(key);
                    const bool there = found != copy.Meshes.end();
                    if (there && change.SubScene == found->second.SubScene)
                    {
                        iplInstancedMeshUpdateTransform(found->second.Mesh, copy.Scene, AcousticTransform(copy.Origin, change.World));
                        continue;
                    }
                    if (there)
                    {
                        iplInstancedMeshRemove(found->second.Mesh, copy.Scene);
                        iplInstancedMeshRelease(&found->second.Mesh);
                        copy.Meshes.erase(found);
                    }
                    if (!change.SubScene)
                        continue;
                    IPLInstancedMeshSettings settings{};
                    settings.subScene = change.SubScene;
                    settings.transform = AcousticTransform(copy.Origin, change.World);
                    SceneCopy::Placed placed{ nullptr, change.SubScene };
                    if (iplInstancedMeshCreate(copy.Scene, &settings, &placed.Mesh) != IPL_STATUS_SUCCESS)
                        continue;
                    iplInstancedMeshAdd(placed.Mesh, copy.Scene);
                    copy.Meshes.emplace(key, placed);
                }
                copy.Changes.clear();
            }
            NOXAUDIO_PROFILE_SCOPE("Acoustic Scene Commit");
            iplSceneCommit(copy.Scene);
        }

        // Every copy hears of it and does it when it is built next; the last word on a thing counts.
        void Tell(State& state, uint64_t key, const Change& change)
        {
            for (SceneCopy* copy : { &state.Direct[0], &state.Direct[1], &state.Reflect })
                copy->Pending[key] = change;
        }

        // The changes so far become the worker's. In another part of the world everything moves with the origin.
        void HandOver(State& state, SceneCopy& copy)
        {
            if (copy.Origin != state.Origin)
            {
                copy.Origin = state.Origin;
                for (const auto& [key, instance] : state.Instances)
                    if (instance.Placed)
                        copy.Pending[key] = { state.Meshes.at(instance.MeshKey).Scene, instance.World };
            }
            copy.Changes = std::move(copy.Pending);
            copy.Pending.clear();
        }

        // Sound bends around what is narrower than its waves (1 m is 340 Hz): a creature, a projectile, a thrown crate shadows next to
        // nothing, but hundreds of them moving, spawned and destroyed rebuild the scenes every frame. So a narrow thing counts only
        // while it stands still (a wall may be built of many small bricks); anything wider counts always, and what is thinner than a
        // brick (a spent case, a splinter) never.
        bool Counts(const PlacedInstance& instance, const SubScene& sub)
        {
            const glm::dmat3 axes(instance.World);
            const glm::dvec3 size = glm::dvec3(glm::length(axes[0]), glm::length(axes[1]), glm::length(axes[2])) * glm::dvec3(sub.Size) *
                                    static_cast<double>(WorldUnits::ToMeters(1.0f));
            const double width = size.x + size.y + size.z - std::max({ size.x, size.y, size.z }) - std::min({ size.x, size.y, size.z });
            if (width < kTinyMeters)
                return false;
            return width >= kNarrowMeters || std::chrono::steady_clock::now() - instance.MovedAt >= kSettleTime;
        }

        void Place(State& state, uint64_t key, PlacedInstance& instance)
        {
            if (instance.Placed)
                return;
            const auto found = state.Meshes.find(instance.MeshKey);
            if (found == state.Meshes.end() || found->second.Building || !found->second.Scene)
                return;
            if (!Counts(instance, found->second))
            {
                state.Unsettled.insert(key);
                return;
            }
            instance.Placed = true;
            Tell(state, key, { found->second.Scene, instance.World });
        }

        void TakeOut(State& state, uint64_t key, PlacedInstance& instance)
        {
            if (!instance.Placed)
                return;
            instance.Placed = false;
            Tell(state, key, {});
        }

        void PlaceInstance(State& state, uint64_t key, const std::string& meshKey, const glm::dmat4& world)
        {
            auto [entry, added] = state.Instances.try_emplace(key);
            PlacedInstance& instance = entry->second;
            if (!added && instance.MeshKey == meshKey)
            {
                if (instance.World == world)
                    return;
                instance.World = world;
                instance.MovedAt = std::chrono::steady_clock::now();
                if (!instance.Placed)
                    return; // (its mesh is still read, or it is among the unsettled: placed by UpdateScene)
                const SubScene& sub = state.Meshes.at(meshKey);
                if (!Counts(instance, sub))
                {
                    TakeOut(state, key, instance);
                    state.Unsettled.insert(key);
                    return;
                }
                Tell(state, key, { sub.Scene, world });
                return;
            }
            if (!added)
                TakeOut(state, key, instance);
            instance.MeshKey = meshKey;
            instance.World = world;
            instance.MovedAt = std::chrono::steady_clock::now();
            Place(state, key, instance);
        }

        // The mesh's own tree, on the worker; UpdateScene places what waits for it.
        void BuildMesh(State& state, SubScene& sub)
        {
            sub.Building = true;
            sub.Built.store(false, std::memory_order_relaxed);
            state.MeshesBuilding.fetch_add(1, std::memory_order_relaxed);
            {
                std::scoped_lock lock(state.WorkMutex);
                state.MeshWork.push_back(&sub);
            }
            state.WorkWake.notify_one();
        }

        // The worker's scene is ready: it becomes the one the rays go through.
        void TakeBuiltScene(State& state)
        {
            if (!state.DirectBuilt.exchange(false, std::memory_order_acquire))
                return;
            state.Front = 1 - state.Front;
            iplSimulatorSetScene(state.Simulator, state.Direct[state.Front].Scene);
            state.SimulatorDirty = true;
            state.DirectBuilding.store(false, std::memory_order_relaxed);
        }

        // Changes the front scene does not have yet: the back one gets them, unless it was built just now.
        void StartBuild(State& state, bool atOnce)
        {
            const SceneCopy& front = state.Direct[state.Front];
            const auto now = std::chrono::steady_clock::now();
            if (state.DirectBuilding.load(std::memory_order_relaxed) || (front.Pending.empty() && front.Origin == state.Origin) ||
                (!atOnce && now - state.DirectStarted < kBuildInterval))
                return;
            HandOver(state, state.Direct[1 - state.Front]);
            state.DirectStarted = now;
            state.DirectBuilding.store(true, std::memory_order_relaxed);
            {
                std::scoped_lock lock(state.WorkMutex);
                state.DirectRequested = true;
            }
            state.WorkWake.notify_one();
        }

        float IPLCALL PathDistanceCallback(IPLfloat32 distance, void* userData)
        {
            const auto* curve = static_cast<const State::PathCurve*>(userData);
            return AudioAttenuationGain(curve->Attenuation, curve->MinDistance, curve->MaxDistance, distance);
        }

        const State::ProbeBatchEntry* BatchAt(const State& state, const glm::dvec3& point)
        {
            const State::ProbeBatchEntry* best = nullptr;
            double bestSize = 0.0;
            for (const auto& [key, entry] : state.Batches)
            {
                if (!entry.Added || !entry.Data->Contains(point))
                    continue;
                const double size = std::abs(glm::determinant(glm::dmat3(entry.Data->Volume)));
                if (!best || size < bestSize)
                {
                    best = &entry;
                    bestSize = size;
                }
            }
            return best;
        }

        void SyncProbeBatches(State& state)
        {
            bool changed = false;
            for (IPLProbeBatch& batch : state.RetiredBatches)
            {
                iplSimulatorRemoveProbeBatch(state.ReflectSimulator, batch);
                iplProbeBatchRelease(&batch);
                changed = true;
            }
            state.RetiredBatches.clear();
            for (auto& [key, entry] : state.Batches)
            {
                const bool wanted = entry.Batch && entry.Data->Origin == state.Origin;
                if (wanted == entry.Added)
                    continue;
                if (wanted)
                    iplSimulatorAddProbeBatch(state.ReflectSimulator, entry.Batch);
                else
                    iplSimulatorRemoveProbeBatch(state.ReflectSimulator, entry.Batch);
                entry.Added = wanted;
                changed = true;
            }
            if (changed)
                iplSimulatorCommit(state.ReflectSimulator);
        }

        glm::dvec3 DesiredOrigin(const State& state, const glm::dvec3& listener)
        {
            const State::ProbeBatchEntry* inside = nullptr;
            double insideSize = 0.0;
            for (const auto& [key, entry] : state.Batches)
            {
                if (!entry.Batch || !entry.Data->Contains(listener))
                    continue;
                const double size = std::abs(glm::determinant(glm::dmat3(entry.Data->Volume)));
                if (!inside || size < insideSize)
                {
                    inside = &entry;
                    insideSize = size;
                }
            }
            if (inside)
                return inside->Data->Origin;
            const double cell = SpatialAudio::OriginGridMeters / static_cast<double>(WorldUnits::ToMeters(1.0f));
            const glm::dvec3 away = glm::abs(listener - state.Origin);
            if (std::max({ away.x, away.y, away.z }) > kRebaseCells * cell)
                return SpatialAudio::GridOrigin(listener);
            return state.Origin;
        }

        void WorkerThread(State* state)
        {
            NOXAUDIO_PROFILE_THREAD("Acoustics");
#ifdef _WIN32
            // Nobody waits for it within a frame: on a busy processor the threads of the frame go first.
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#endif
            for (;;)
            {
                SubScene* mesh = nullptr;
                bool direct = false;
                {
                    std::unique_lock lock(state->WorkMutex);
                    state->WorkWake.wait(lock, [state] { return !state->MeshWork.empty() || state->DirectRequested || state->ReflectRequested || state->Quit; });
                    if (state->Quit)
                        return;
                    // (what moved first: it is heard at once, a mesh or a reverb may come a moment later)
                    if (state->DirectRequested)
                        direct = !(state->DirectRequested = false);
                    else if (!state->MeshWork.empty())
                    {
                        mesh = state->MeshWork.back();
                        state->MeshWork.pop_back();
                    }
                    else
                        state->ReflectRequested = false;
                }
                if (direct)
                {
                    BuildScene(state->Direct[1 - state->Front]); // (Front changes only once this is built)
                    state->DirectBuilt.store(true, std::memory_order_release);
                    continue;
                }
                if (mesh)
                {
                    {
                        NOXAUDIO_PROFILE_SCOPE("Acoustic Mesh Build");
                        mesh->Failed = !mesh->Data || !BuildSubScene(*state, *mesh, *mesh->Data);
                    }
                    mesh->Built.store(true, std::memory_order_release);
                    state->MeshesBuilding.fetch_sub(1, std::memory_order_release);
                    continue;
                }
                const auto begin = std::chrono::steady_clock::now();
                if (!state->Reflect.Changes.empty())
                    BuildScene(state->Reflect);
                iplSimulatorCommit(state->ReflectSimulator);
                if (state->RunReflections)
                {
                    NOXAUDIO_PROFILE_SCOPE("Steam Audio Reflections");
                    iplSimulatorRunReflections(state->ReflectSimulator);
                }
                if (state->RunPathing)
                {
                    NOXAUDIO_PROFILE_SCOPE("Steam Audio Pathing");
                    iplSimulatorRunPathing(state->ReflectSimulator);
                }
                state->ReflectMilliseconds.store(std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - begin).count(), std::memory_order_relaxed);
                if (state->RunReflections || state->RunPathing)
                    state->ReflectFinished.store(true, std::memory_order_release);
                state->ReflectRunning.store(false, std::memory_order_release);
            }
        }

        void StartReflect(State& state)
        {
            HandOver(state, state.Reflect);
            state.ReflectRunning.store(true, std::memory_order_release);
            {
                std::scoped_lock lock(state.WorkMutex);
                state.ReflectRequested = true;
            }
            state.WorkWake.notify_one();
        }

        void WaitForWorker(State& state)
        {
            while (state.MeshesBuilding.load(std::memory_order_acquire) > 0 || state.ReflectRunning.load(std::memory_order_acquire) ||
                   (state.DirectBuilding.load(std::memory_order_relaxed) && !state.DirectBuilt.load(std::memory_order_acquire)))
                std::this_thread::sleep_for(std::chrono::microseconds(200));
        }

        bool Idle(const State& state) { return !state.ReflectRunning.load(std::memory_order_acquire); }
    }

    AcousticMaterial ResolveAcousticMaterial(AcousticMaterial chosen, float metallic, float transmission, bool blended)
    {
        if (chosen != AcousticMaterial::Auto)
            return chosen;
        if (transmission > 0.5f || blended)
            return AcousticMaterial::Glass;
        if (metallic > 0.5f)
            return AcousticMaterial::Metal;
        return AcousticMaterial::Generic;
    }

    bool SpatialAudio::Init(uint32_t sampleRate, uint32_t frameSize)
    {
        if (s_State)
            return true;
#ifdef _WIN32
        // A program may load phonon.dll when it is first used (/DELAYLOAD) and leave it out: a call into it would then end the program.
        static const bool library = GetModuleHandleW(L"phonon.dll") || LoadLibraryW(L"phonon.dll");
        if (!library)
        {
            NOXAUDIO_INFO("Steam Audio is not part of this program: 3D sounds are panned without HRTF or occlusion");
            return false;
        }
#endif
        auto state = std::make_unique<State>();
        state->SampleRate = sampleRate;
        state->FrameSize = frameSize;

        IPLContextSettings contextSettings{};
        contextSettings.version = STEAMAUDIO_VERSION;
        contextSettings.logCallback = SteamAudioLogCallback;
        contextSettings.simdLevel = IPL_SIMDLEVEL_AVX2;
        if (iplContextCreate(&contextSettings, &state->Context) != IPL_STATUS_SUCCESS)
        {
            NOXAUDIO_ERROR("Steam Audio: the context could not be created -- 3D sounds are panned without HRTF or occlusion");
            return false;
        }
        IPLAudioSettings audioSettings{ static_cast<IPLint32>(sampleRate), static_cast<IPLint32>(frameSize) };
        IPLHRTFSettings hrtfSettings{};
        hrtfSettings.type = IPL_HRTFTYPE_DEFAULT;
        hrtfSettings.volume = 1.0f;
        hrtfSettings.normType = IPL_HRTFNORMTYPE_NONE;
        if (iplHRTFCreate(state->Context, &audioSettings, &hrtfSettings, &state->Hrtf) != IPL_STATUS_SUCCESS)
        {
            NOXAUDIO_ERROR("Steam Audio: the HRTF could not be loaded");
            iplContextRelease(&state->Context);
            return false;
        }
        IPLEmbreeDeviceSettings embreeSettings{};
        if (iplEmbreeDeviceCreate(state->Context, &embreeSettings, &state->Embree) != IPL_STATUS_SUCCESS)
        {
            state->Embree = nullptr;
            NOXAUDIO_WARN("Steam Audio: Embree is not available -- sounds are traced with the slower built-in ray tracer");
        }
        IPLSceneSettings sceneSettings = SceneSettings(*state);
        IPLSimulationSettings direct{};
        direct.flags = IPL_SIMULATIONFLAGS_DIRECT;
        direct.sceneType = SceneType(*state);
        direct.reflectionType = IPL_REFLECTIONEFFECTTYPE_CONVOLUTION;
        direct.maxNumOcclusionSamples = kOcclusionSamples;
        direct.maxNumSources = 128;
        direct.numThreads = 1;
        direct.samplingRate = static_cast<IPLint32>(sampleRate);
        direct.frameSize = static_cast<IPLint32>(frameSize);
        IPLSimulationSettings reflect = direct;
        reflect.flags = static_cast<IPLSimulationFlags>(IPL_SIMULATIONFLAGS_REFLECTIONS | IPL_SIMULATIONFLAGS_PATHING);
        reflect.maxNumRays = kMaxRays;
        reflect.numVisSamples = 4;
        reflect.numDiffuseSamples = kDiffuseSamples;
        reflect.maxDuration = MaxReflectionDuration;
        reflect.maxOrder = ReflectionOrder;
        reflect.maxNumSources = MaxReflectionSources + 1 + MaxPathingSources;
        reflect.numThreads = std::max(1u, std::min(4u, std::thread::hardware_concurrency() / 4));
        const bool created = iplSceneCreate(state->Context, &sceneSettings, &state->Direct[0].Scene) == IPL_STATUS_SUCCESS &&
                             iplSceneCreate(state->Context, &sceneSettings, &state->Direct[1].Scene) == IPL_STATUS_SUCCESS &&
                             iplSimulatorCreate(state->Context, &direct, &state->Simulator) == IPL_STATUS_SUCCESS &&
                             iplSceneCreate(state->Context, &sceneSettings, &state->Reflect.Scene) == IPL_STATUS_SUCCESS &&
                             iplSimulatorCreate(state->Context, &reflect, &state->ReflectSimulator) == IPL_STATUS_SUCCESS;
        if (!created)
        {
            NOXAUDIO_ERROR("Steam Audio: the acoustic scene / simulators could not be created");
            if (state->ReflectSimulator) iplSimulatorRelease(&state->ReflectSimulator);
            if (state->Reflect.Scene) iplSceneRelease(&state->Reflect.Scene);
            if (state->Simulator) iplSimulatorRelease(&state->Simulator);
            for (SceneCopy& copy : state->Direct)
                if (copy.Scene) iplSceneRelease(&copy.Scene);
            if (state->Embree) iplEmbreeDeviceRelease(&state->Embree);
            iplHRTFRelease(&state->Hrtf);
            iplContextRelease(&state->Context);
            return false;
        }
        for (IPLScene scene : { state->Direct[0].Scene, state->Direct[1].Scene, state->Reflect.Scene })
            iplSceneCommit(scene);
        iplSimulatorSetScene(state->Simulator, state->Direct[state->Front].Scene);
        iplSimulatorCommit(state->Simulator);
        iplSimulatorSetScene(state->ReflectSimulator, state->Reflect.Scene);
        IPLSourceSettings poolSettings{};
        poolSettings.flags = IPL_SIMULATIONFLAGS_REFLECTIONS;
        for (IPLSource& source : state->Pool)
            iplSourceCreate(state->ReflectSimulator, &poolSettings, &source);
        iplSourceCreate(state->ReflectSimulator, &poolSettings, &state->ListenerSource);
        IPLSourceSettings pathSettings{};
        pathSettings.flags = IPL_SIMULATIONFLAGS_PATHING;
        for (IPLSource& source : state->PathPool)
            iplSourceCreate(state->ReflectSimulator, &pathSettings, &source);
        iplSimulatorCommit(state->ReflectSimulator);
        state->Worker = std::thread(WorkerThread, state.get());
        s_State = state.release();
        NOXAUDIO_INFO("Steam Audio {}.{}.{}: HRTF, occlusion, transmission, reflections, baked reverb and pathing on ({})",
                      STEAMAUDIO_VERSION_MAJOR, STEAMAUDIO_VERSION_MINOR, STEAMAUDIO_VERSION_PATCH, s_State->Embree ? "Embree" : "built-in ray tracer");
        return true;
    }

    void SpatialAudio::Shutdown()
    {
        if (!s_State)
            return;
        State& state = *s_State;
        ClearInstances(); // (waits for the worker)
        {
            std::scoped_lock lock(state.WorkMutex);
            state.Quit = true;
        }
        state.WorkWake.notify_all();
        state.Worker.join();
        for (auto& [key, sub] : state.Meshes)
            ReleaseSubScene(sub);
        state.Meshes.clear();
        for (size_t i = 0; i < state.Pool.size(); ++i)
        {
            if (state.PoolAdded[i])
                iplSourceRemove(state.Pool[i], state.ReflectSimulator);
            iplSourceRelease(&state.Pool[i]);
        }
        if (state.ListenerAdded)
            iplSourceRemove(state.ListenerSource, state.ReflectSimulator);
        iplSourceRelease(&state.ListenerSource);
        for (size_t i = 0; i < state.PathPool.size(); ++i)
        {
            if (state.PathAdded[i])
                iplSourceRemove(state.PathPool[i], state.ReflectSimulator);
            iplSourceRelease(&state.PathPool[i]);
        }
        ClearProbeBatches();
        SyncProbeBatches(state);
        iplSimulatorRelease(&state.ReflectSimulator);
        iplSceneRelease(&state.Reflect.Scene);
        iplSimulatorRelease(&state.Simulator);
        for (SceneCopy& copy : state.Direct)
            iplSceneRelease(&copy.Scene);
        if (state.Embree)
            iplEmbreeDeviceRelease(&state.Embree);
        iplHRTFRelease(&state.Hrtf);
        iplContextRelease(&state.Context);
        delete s_State;
        s_State = nullptr;
    }

    bool SpatialAudio::IsAvailable() { return s_State != nullptr; }
    IPLContext SpatialAudio::Context() { return s_State ? s_State->Context : nullptr; }
    IPLHRTF SpatialAudio::Hrtf() { return s_State ? s_State->Hrtf : nullptr; }

    void SpatialAudio::SetInstance(uint64_t key, const Instance& instance)
    {
        if (!s_State)
            return;
        State& state = *s_State;
        const std::string meshKey = MeshKey(instance);
        auto [mesh, added] = state.Meshes.try_emplace(meshKey);
        if (added)
        {
            mesh->second.Read = StartAcousticMeshRead(instance.Mesh, instance.FirstSubmesh, instance.SubmeshCount, instance.Materials);
            mesh->second.Reading = static_cast<bool>(mesh->second.Read.IsReady);
            mesh->second.Failed = !mesh->second.Reading;
        }
        PlaceInstance(state, key, meshKey, instance.World);
    }

    void SpatialAudio::SetMeshInstance(uint64_t key, std::shared_ptr<const AcousticMesh> mesh, const glm::dmat4& world)
    {
        if (!s_State || !mesh)
            return;
        State& state = *s_State;
        const std::string meshKey = "code:" + std::to_string(reinterpret_cast<uintptr_t>(mesh.get()));
        auto [entry, added] = state.Meshes.try_emplace(meshKey);
        if (added)
        {
            entry->second.Data = mesh;
            BuildMesh(state, entry->second);
        }
        PlaceInstance(state, key, meshKey, world);
    }

    void SpatialAudio::RemoveInstance(uint64_t key)
    {
        if (!s_State)
            return;
        State& state = *s_State;
        const auto found = state.Instances.find(key);
        if (found == state.Instances.end())
            return;
        TakeOut(state, key, found->second);
        state.Unsettled.erase(key);
        state.Instances.erase(found);
    }

    void SpatialAudio::ClearInstances()
    {
        if (!s_State)
            return;
        State& state = *s_State;
        WaitForWorker(state);
        TakeBuiltScene(state);
        for (SceneCopy* copy : { &state.Direct[0], &state.Direct[1], &state.Reflect })
        {
            for (auto& [key, placed] : copy->Meshes)
            {
                iplInstancedMeshRemove(placed.Mesh, copy->Scene);
                iplInstancedMeshRelease(&placed.Mesh);
            }
            copy->Meshes.clear();
            copy->Pending.clear();
            iplSceneCommit(copy->Scene);
        }
        iplSimulatorCommit(state.Simulator);
        iplSimulatorCommit(state.ReflectSimulator);
        state.Instances.clear();
        state.Unsettled.clear();
        for (auto it = state.Meshes.begin(); it != state.Meshes.end();)
        {
            if (it->second.Reading)
            {
                ++it;
                continue;
            }
            ReleaseSubScene(it->second);
            it = state.Meshes.erase(it);
        }
        state.PoolHasResults.fill(false);
        state.PathHasResults.fill(false);
        state.ListenerHasResults = false;
    }

    void SpatialAudio::UpdateScene(const glm::dvec3& listener)
    {
        if (!s_State)
            return;
        State& state = *s_State;
        TakeBuiltScene(state);
        bool built = false;
        for (auto& [key, sub] : state.Meshes)
        {
            if (sub.Reading && sub.Read.IsReady())
            {
                sub.Reading = false;
                sub.Data = sub.Read.Get();
                sub.Read = {};
                BuildMesh(state, sub);
            }
            else if (sub.Building && sub.Built.load(std::memory_order_acquire))
            {
                sub.Building = false;
                if (!key.starts_with("code:")) // (its key is the address: kept, so that no other mesh gets the same one)
                    sub.Data = nullptr;
                built |= !sub.Failed;
            }
        }
        if (built)
            for (auto& [key, instance] : state.Instances)
                Place(state, key, instance);
        for (auto it = state.Unsettled.begin(); it != state.Unsettled.end();)
        {
            const uint64_t key = *it;
            PlacedInstance& instance = state.Instances.at(key);
            const auto mesh = state.Meshes.find(instance.MeshKey);
            if (mesh == state.Meshes.end() || mesh->second.Building || !mesh->second.Scene || !Counts(instance, mesh->second))
            {
                ++it;
                continue;
            }
            it = state.Unsettled.erase(it);
            Place(state, key, instance);
        }

        const glm::dvec3 desired = DesiredOrigin(state, listener);
        if (desired != state.Origin && Idle(state))
            state.Origin = desired; // (the scenes follow when they are built next)
        if (Idle(state))
        {
            SyncProbeBatches(state);
            if (state.Reflect.Pending.size() > kMostChanges) // (no reflections run: the changes are not collected for ever)
            {
                state.RunReflections = state.RunPathing = false;
                StartReflect(state);
            }
        }
        StartBuild(state, false);
    }

    void SpatialAudio::FinishScene()
    {
        if (!s_State)
            return;
        State& state = *s_State;
        const glm::dvec3 listener = state.ListenerPosition;
        for (;;)
        {
            WaitForWorker(state);
            UpdateScene(listener);
            StartBuild(state, true);
            if (state.MeshesBuilding.load(std::memory_order_acquire) == 0 && !state.DirectBuilding.load(std::memory_order_relaxed))
                return;
        }
    }

    SpatialAudio::SceneStats SpatialAudio::GetSceneStats()
    {
        SceneStats stats;
        if (!s_State)
            return stats;
        for (const auto& [key, sub] : s_State->Meshes)
        {
            stats.Meshes += !sub.Building && sub.Scene ? 1u : 0u;
            stats.Building += sub.Reading || sub.Building ? 1u : 0u;
        }
        for (const auto& [key, instance] : s_State->Instances)
        {
            if (!instance.Placed)
                continue;
            ++stats.Instances;
            if (const auto found = s_State->Meshes.find(instance.MeshKey); found != s_State->Meshes.end())
                stats.Triangles += found->second.Triangles;
        }
        return stats;
    }

    void SpatialAudio::MaterialsChanged() { ++s_MaterialVersion; }
    uint32_t SpatialAudio::GetMaterialVersion() { return s_MaterialVersion; }

    IPLSource SpatialAudio::CreateSource()
    {
        if (!s_State)
            return nullptr;
        IPLSourceSettings settings{};
        settings.flags = IPL_SIMULATIONFLAGS_DIRECT;
        IPLSource source = nullptr;
        if (iplSourceCreate(s_State->Simulator, &settings, &source) != IPL_STATUS_SUCCESS)
            return nullptr;
        iplSourceAdd(source, s_State->Simulator);
        s_State->SimulatorDirty = true;
        return source;
    }

    void SpatialAudio::ReleaseSource(IPLSource& source)
    {
        if (!s_State || !source)
            return;
        iplSourceRemove(source, s_State->Simulator);
        iplSourceRelease(&source);
        s_State->SimulatorDirty = true;
    }

    namespace
    {
        IPLVector3 Relative(const glm::dvec3& world, const glm::dvec3& origin)
        {
            const glm::dvec3 relative = (world - origin) * static_cast<double>(WorldUnits::ToMeters(1.0f));
            return { static_cast<float>(relative.x), static_cast<float>(relative.y), static_cast<float>(relative.z) };
        }
    }

    IPLVector3 SpatialAudio::ToAcoustic(const glm::dvec3& world) { return Relative(world, s_State ? s_State->Origin : glm::dvec3(0.0)); }

    void SpatialAudio::SetListener(const glm::dvec3& position, const glm::quat& orientation)
    {
        if (!s_State)
            return;
        s_State->ListenerPosition = position;
        s_State->ListenerOrientation = orientation;
    }

    void SpatialAudio::SetSourceInputs(IPLSource source, const SourceInputs& inputs)
    {
        if (!s_State || !source)
            return;
        IPLSimulationInputs simulation{};
        simulation.flags = IPL_SIMULATIONFLAGS_DIRECT;
        simulation.directFlags = static_cast<IPLDirectSimulationFlags>(
            (inputs.Occlusion ? (IPL_DIRECTSIMULATIONFLAGS_OCCLUSION | IPL_DIRECTSIMULATIONFLAGS_TRANSMISSION) : 0) |
            (inputs.AirAbsorption ? IPL_DIRECTSIMULATIONFLAGS_AIRABSORPTION : 0));
        simulation.source.origin = Relative(inputs.Position, s_State->Direct[s_State->Front].Origin);
        simulation.source.right = { 1.0f, 0.0f, 0.0f };
        simulation.source.up = { 0.0f, 1.0f, 0.0f };
        simulation.source.ahead = { 0.0f, 0.0f, -1.0f };
        simulation.distanceAttenuationModel.type = IPL_DISTANCEATTENUATIONTYPE_DEFAULT;
        simulation.airAbsorptionModel.type = IPL_AIRABSORPTIONTYPE_DEFAULT;
        simulation.occlusionType = IPL_OCCLUSIONTYPE_VOLUMETRIC;
        simulation.occlusionRadius = std::max(inputs.Radius, 0.01f);
        simulation.numOcclusionSamples = kOcclusionSamples;
        simulation.numTransmissionRays = kTransmissionRays;
        iplSourceSetInputs(source, IPL_SIMULATIONFLAGS_DIRECT, &simulation);
    }

    void SpatialAudio::RunDirect()
    {
        if (!s_State)
            return;
        State& state = *s_State;
        if (state.SimulatorDirty)
        {
            NOXAUDIO_PROFILE_SCOPE("Acoustic Simulator Commit");
            iplSimulatorCommit(state.Simulator);
            state.SimulatorDirty = false;
        }
        NOXAUDIO_PROFILE_SCOPE("Acoustic Direct Rays");
        IPLSimulationSharedInputs shared{};
        shared.listener = ListenerSpace(state, Relative(state.ListenerPosition, state.Direct[state.Front].Origin));
        iplSimulatorSetSharedInputs(state.Simulator, IPL_SIMULATIONFLAGS_DIRECT, &shared);
        iplSimulatorRunDirect(state.Simulator);
    }

    SpatialAudio::SourceOutputs SpatialAudio::GetSourceOutputs(IPLSource source)
    {
        SourceOutputs result;
        if (!s_State || !source)
            return result;
        IPLSimulationOutputs outputs{};
        iplSourceGetOutputs(source, IPL_SIMULATIONFLAGS_DIRECT, &outputs);
        result.Occlusion = outputs.direct.occlusion;
        for (int band = 0; band < 3; ++band)
        {
            result.Transmission[band] = outputs.direct.transmission[band];
            result.AirAbsorption[band] = outputs.direct.airAbsorption[band];
        }
        return result;
    }

    void SpatialAudio::SetReflectionSettings(const ReflectionSettings& settings)
    {
        if (!s_State)
            return;
        ReflectionSettings& stored = s_State->Settings;
        stored = settings;
        stored.Rays = std::clamp(stored.Rays, 256, kMaxRays);
        stored.Bounces = std::clamp(stored.Bounces, 1, 32);
        stored.Duration = std::clamp(stored.Duration, 0.1f, MaxReflectionDuration);
        stored.MaxSources = std::clamp(stored.MaxSources, 0, MaxReflectionSources);
        stored.MaxPathingSources = std::clamp(stored.MaxPathingSources, 0, MaxPathingSources);
        stored.Interval = std::max(stored.Interval, 0.0f);
    }

    SpatialAudio::ReflectionSettings SpatialAudio::GetReflectionSettings()
    {
        return s_State ? s_State->Settings : ReflectionSettings{};
    }

    bool SpatialAudio::ReflectionsIdle() { return s_State && Idle(*s_State); }

    bool SpatialAudio::TakeReflectionResults()
    {
        return s_State && Idle(*s_State) && s_State->ReflectFinished.exchange(false, std::memory_order_acq_rel);
    }

    bool SpatialAudio::StartSimulation(const std::vector<std::pair<int32_t, glm::dvec3>>& reflections, const std::vector<PathingRequest>& pathing)
    {
        if (!s_State || !Idle(*s_State))
            return false;
        State& state = *s_State;
        SyncProbeBatches(state);

        std::array<bool, MaxReflectionSources> wanted{};
        for (const auto& [slot, position] : reflections)
            if (slot >= 0 && slot < MaxReflectionSources)
                wanted[slot] = true;
        const State::ProbeBatchEntry* listenerBatch = BatchAt(state, state.ListenerPosition);
        const ListenerReverb reverbMode = state.Settings.Reverb;
        const bool listenerWanted = reverbMode == ListenerReverb::Realtime || (reverbMode == ListenerReverb::Baked && listenerBatch && listenerBatch->Data->Settings.Reverb);
        std::array<bool, MaxPathingSources> pathWanted{};
        for (const PathingRequest& request : pathing)
            if (request.Slot >= 0 && request.Slot < MaxPathingSources && listenerBatch && listenerBatch->Data->Settings.Pathing && listenerBatch->Data->Contains(request.Position))
                pathWanted[request.Slot] = true;

        bool changed = false;
        auto setAdded = [&](IPLSource source, bool want, bool& added)
        {
            if (want == added)
                return;
            if (want)
                iplSourceAdd(source, state.ReflectSimulator);
            else
                iplSourceRemove(source, state.ReflectSimulator);
            added = want;
            changed = true;
        };
        for (int32_t slot = 0; slot < MaxReflectionSources; ++slot)
        {
            bool added = state.PoolAdded[slot];
            setAdded(state.Pool[slot], wanted[slot], added);
            state.PoolAdded[slot] = added;
            if (!added)
                state.PoolHasResults[slot] = false;
        }
        setAdded(state.ListenerSource, listenerWanted, state.ListenerAdded);
        if (!state.ListenerAdded)
            state.ListenerHasResults = false;
        for (int32_t slot = 0; slot < MaxPathingSources; ++slot)
        {
            bool added = state.PathAdded[slot];
            setAdded(state.PathPool[slot], pathWanted[slot], added);
            state.PathAdded[slot] = added;
            if (!added)
                state.PathHasResults[slot] = false;
        }
        if (changed)
            iplSimulatorCommit(state.ReflectSimulator);
        if (reflections.empty() && !listenerWanted && std::none_of(pathWanted.begin(), pathWanted.end(), [](bool b) { return b; }))
            return false;

        auto space = [](IPLVector3 origin)
        {
            IPLCoordinateSpace3 coordinates{};
            coordinates.origin = origin;
            coordinates.right = { 1.0f, 0.0f, 0.0f };
            coordinates.up = { 0.0f, 1.0f, 0.0f };
            coordinates.ahead = { 0.0f, 0.0f, -1.0f };
            return coordinates;
        };
        for (const auto& [slot, position] : reflections)
        {
            if (slot < 0 || slot >= MaxReflectionSources)
                continue;
            IPLSimulationInputs inputs{};
            inputs.flags = IPL_SIMULATIONFLAGS_REFLECTIONS;
            inputs.source = space(ToAcoustic(position));
            inputs.distanceAttenuationModel.type = IPL_DISTANCEATTENUATIONTYPE_DEFAULT;
            inputs.airAbsorptionModel.type = IPL_AIRABSORPTIONTYPE_DEFAULT;
            inputs.reverbScale[0] = inputs.reverbScale[1] = inputs.reverbScale[2] = 1.0f;
            inputs.baked = IPL_FALSE;
            iplSourceSetInputs(state.Pool[slot], IPL_SIMULATIONFLAGS_REFLECTIONS, &inputs);
            state.PoolHasResults[slot] = true;
        }
        if (listenerWanted)
        {
            IPLSimulationInputs inputs{};
            inputs.flags = IPL_SIMULATIONFLAGS_REFLECTIONS;
            inputs.source = space(ToAcoustic(state.ListenerPosition));
            inputs.distanceAttenuationModel.type = IPL_DISTANCEATTENUATIONTYPE_DEFAULT;
            inputs.airAbsorptionModel.type = IPL_AIRABSORPTIONTYPE_DEFAULT;
            inputs.reverbScale[0] = inputs.reverbScale[1] = inputs.reverbScale[2] = 1.0f;
            const bool baked = reverbMode == ListenerReverb::Baked;
            inputs.baked = baked ? IPL_TRUE : IPL_FALSE;
            inputs.bakedDataIdentifier = { IPL_BAKEDDATATYPE_REFLECTIONS, IPL_BAKEDDATAVARIATION_REVERB };
            iplSourceSetInputs(state.ListenerSource, IPL_SIMULATIONFLAGS_REFLECTIONS, &inputs);
            state.ListenerHasResults = true;
            state.ListenerIrSeconds = baked ? std::min(listenerBatch->Data->Settings.Duration, MaxReflectionDuration) : state.Settings.Duration;
        }
        for (const PathingRequest& request : pathing)
        {
            if (request.Slot < 0 || request.Slot >= MaxPathingSources || !pathWanted[request.Slot])
                continue;
            State::PathCurve& curve = state.PathCurves[request.Slot];
            const bool curveChanged = curve.Attenuation != request.Attenuation || curve.MinDistance != request.MinDistance || curve.MaxDistance != request.MaxDistance;
            curve = { request.Attenuation, request.MinDistance, request.MaxDistance };
            const AcousticBakeSettings& baked = listenerBatch->Data->Settings;
            IPLSimulationInputs inputs{};
            inputs.flags = IPL_SIMULATIONFLAGS_PATHING;
            inputs.source = space(ToAcoustic(request.Position));
            inputs.distanceAttenuationModel.type = IPL_DISTANCEATTENUATIONTYPE_CALLBACK;
            inputs.distanceAttenuationModel.callback = PathDistanceCallback;
            inputs.distanceAttenuationModel.userData = &curve;
            inputs.distanceAttenuationModel.dirty = curveChanged ? IPL_TRUE : IPL_FALSE;
            inputs.airAbsorptionModel.type = IPL_AIRABSORPTIONTYPE_DEFAULT;
            inputs.baked = IPL_TRUE;
            inputs.bakedDataIdentifier = { IPL_BAKEDDATATYPE_PATHING, IPL_BAKEDDATAVARIATION_DYNAMIC };
            inputs.pathingProbes = listenerBatch->Batch;
            inputs.visRadius = baked.VisRadius;
            inputs.visThreshold = baked.VisThreshold;
            inputs.visRange = baked.VisRange;
            inputs.pathingOrder = ReflectionOrder;
            inputs.enableValidation = IPL_TRUE;
            inputs.findAlternatePaths = IPL_TRUE;
            iplSourceSetInputs(state.PathPool[request.Slot], IPL_SIMULATIONFLAGS_PATHING, &inputs);
            state.PathHasResults[request.Slot] = true;
        }

        IPLSimulationSharedInputs shared{};
        shared.listener = ListenerSpace(state, ToAcoustic(state.ListenerPosition));
        shared.numRays = state.Settings.Rays;
        shared.numBounces = state.Settings.Bounces;
        shared.duration = state.Settings.Duration;
        shared.order = ReflectionOrder;
        shared.irradianceMinDistance = 1.0f;
        iplSimulatorSetSharedInputs(state.ReflectSimulator, static_cast<IPLSimulationFlags>(IPL_SIMULATIONFLAGS_REFLECTIONS | IPL_SIMULATIONFLAGS_PATHING), &shared);
        state.RunReflections = !reflections.empty() || listenerWanted;
        state.RunPathing = std::any_of(pathWanted.begin(), pathWanted.end(), [](bool b) { return b; });
        StartReflect(state);
        return true;
    }

    bool SpatialAudio::GetListenerReverbParams(IPLReflectionEffectParams& out)
    {
        if (!s_State || !s_State->ListenerAdded || !s_State->ListenerHasResults)
            return false;
        out = {};
        out.type = IPL_REFLECTIONEFFECTTYPE_CONVOLUTION;
        out.numChannels = ReflectionChannels;
        out.irSize = static_cast<IPLint32>(s_State->ListenerIrSeconds * static_cast<float>(s_State->SampleRate));
        return true;
    }

    IPLSource SpatialAudio::ReflectionSource(int32_t slot)
    {
        return s_State && slot >= 0 && slot < MaxReflectionSources ? s_State->Pool[slot] : nullptr;
    }

    IPLSource SpatialAudio::ListenerReverbSource()
    {
        return s_State ? s_State->ListenerSource : nullptr;
    }

    SpatialAudio::PathingOutputs SpatialAudio::GetPathingOutputs(int32_t slot)
    {
        PathingOutputs result;
        if (!s_State || slot < 0 || slot >= MaxPathingSources || !s_State->PathAdded[slot] || !s_State->PathHasResults[slot])
            return result;
        IPLSimulationOutputs outputs{};
        iplSourceGetOutputs(s_State->PathPool[slot], IPL_SIMULATIONFLAGS_PATHING, &outputs);
        if (!outputs.pathing.shCoeffs)
            return result;
        result.Valid = true;
        for (int band = 0; band < 3; ++band)
            result.Eq[band] = outputs.pathing.eqCoeffs[band];
        for (int c = 0; c < ReflectionChannels; ++c)
            result.Sh[c] = outputs.pathing.shCoeffs[c];
        return result;
    }

    glm::dvec3 SpatialAudio::GridOrigin(const glm::dvec3& world)
    {
        const double cell = OriginGridMeters / static_cast<double>(WorldUnits::ToMeters(1.0f));
        return glm::round(world / cell) * cell;
    }

    void SpatialAudio::SetProbeBatch(uint64_t key, Ref<AcousticData> data)
    {
        if (!s_State)
            return;
        State& state = *s_State;
        auto found = state.Batches.find(key);
        if (found != state.Batches.end() && found->second.Data == data)
            return;
        RemoveProbeBatch(key);
        if (!data || data->ProbeBatch.empty())
            return;
        IPLSerializedObjectSettings serializedSettings{};
        serializedSettings.data = const_cast<IPLbyte*>(reinterpret_cast<const IPLbyte*>(data->ProbeBatch.data()));
        serializedSettings.size = data->ProbeBatch.size();
        IPLSerializedObject serialized = nullptr;
        IPLProbeBatch batch = nullptr;
        if (iplSerializedObjectCreate(state.Context, &serializedSettings, &serialized) != IPL_STATUS_SUCCESS)
            return;
        const IPLerror loaded = iplProbeBatchLoad(state.Context, serialized, &batch);
        iplSerializedObjectRelease(&serialized);
        if (loaded != IPL_STATUS_SUCCESS || !batch)
        {
            NOXAUDIO_WARN("Steam Audio: baked acoustic data could not be read (bake the volume again)");
            return;
        }
        iplProbeBatchCommit(batch);
        State::ProbeBatchEntry& entry = state.Batches[key];
        entry.Data = std::move(data);
        entry.Batch = batch;
        entry.Added = false;
    }

    void SpatialAudio::RemoveProbeBatch(uint64_t key)
    {
        if (!s_State)
            return;
        State& state = *s_State;
        const auto found = state.Batches.find(key);
        if (found == state.Batches.end())
            return;
        if (found->second.Added)
            state.RetiredBatches.push_back(found->second.Batch);
        else
            iplProbeBatchRelease(&found->second.Batch);
        state.Batches.erase(found);
    }

    void SpatialAudio::ClearProbeBatches()
    {
        if (!s_State)
            return;
        std::vector<uint64_t> keys;
        for (const auto& [key, entry] : s_State->Batches)
            keys.push_back(key);
        for (uint64_t key : keys)
            RemoveProbeBatch(key);
    }

    SpatialAudio::ProbeStats SpatialAudio::GetProbeStats()
    {
        ProbeStats stats;
        if (!s_State)
            return stats;
        for (const auto& [key, entry] : s_State->Batches)
        {
            ++stats.Batches;
            if (entry.Added)
            {
                ++stats.Active;
                stats.Probes += entry.Data->ProbeCount;
            }
        }
        stats.ListenerInside = BatchAt(*s_State, s_State->ListenerPosition) != nullptr;
        return stats;
    }

    bool SpatialAudio::GetReflectionParams(int32_t slot, IPLReflectionEffectParams& out)
    {
        if (!s_State || slot < 0 || slot >= MaxReflectionSources || !s_State->PoolHasResults[slot] || !s_State->PoolAdded[slot])
            return false;
        out = {};
        out.type = IPL_REFLECTIONEFFECTTYPE_CONVOLUTION;
        out.numChannels = ReflectionChannels;
        out.irSize = static_cast<IPLint32>(s_State->Settings.Duration * static_cast<float>(s_State->SampleRate));
        return true;
    }

    float SpatialAudio::GetLastReflectionMilliseconds()
    {
        return s_State ? s_State->ReflectMilliseconds.load(std::memory_order_relaxed) : 0.0f;
    }
}
