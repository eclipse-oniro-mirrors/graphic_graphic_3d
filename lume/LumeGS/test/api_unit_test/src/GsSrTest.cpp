/*
 * Copyright (c) 2026 Huawei Device Co., Ltd.
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

// Unit tests for the lightweight super-resolution (3dgs-sr) pipeline added in
// the 3dgs-sr feature commit. Covers:
//   - IRenderDataStoreDefaultGs SR runtime flag API
//     (SetLightweightSrEnabled / GetLightweightSrEnabled / IsLightweightSrActive)
//   - IGsSystem::LoadFoldedKernel / LoadT3hCalib (positive + negative paths)
//   - GsComponent::enableSr / srKernelPath auto-load orchestration
//   - SR render target re-sync when SR activates after a plain GS model load
//   - SR PLY (66-property) format negative handling
//
// SR assets (kernel JSON/BIN, T3H calibration BIN, SR PLY) are synthesized
// in-memory: the "OhosRawFile" protocol is re-registered to a MemoryFilesystem
// so the hardcoded engine paths ("OhosRawFile://assets/...") resolve without
// any on-device asset files.

#include <gtest/gtest.h>
#include <dlfcn.h>

#include <chrono>
#include <cmath>
#include <cstring>
#include <string>
#include <thread>

#include <base/containers/string.h>
#include <base/containers/string_view.h>
#include <base/containers/vector.h>
#include <base/math/matrix.h>
#include <base/math/quaternion_util.h>
#include <base/math/vector.h>
#include <base/util/uid_util.h>
#include <core/engine_info.h>
#include <core/implementation_uids.h>
#include <core/intf_engine.h>
#include <core/io/intf_file.h>
#include <core/io/intf_file_manager.h>
#include <core/io/intf_file_system.h>
#include <core/io/intf_filesystem_api.h>
#include <core/log.h>
#include <core/os/platform_create_info.h>
#include <core/plugin/intf_class_factory.h>
#include <core/plugin/intf_class_register.h>
#include <core/ecs/intf_system_graph_loader.h>
#include <3d/ecs/components/camera_component.h>
#include <3d/ecs/components/name_component.h>
#include <3d/ecs/components/render_configuration_component.h>
#include <3d/ecs/systems/intf_node_system.h>
#include <3d/implementation_uids.h>
#include <3d/intf_graphics_context.h>
#include <3d/util/intf_scene_util.h>
#include <render/datastore/intf_render_data_store_manager.h>
#include <render/device/intf_device.h>
#include <render/device/intf_gpu_resource_manager.h>
#include <render/implementation_uids.h>
#include <render/intf_render_context.h>
#include <render/intf_renderer.h>
#include <render/resource_handle.h>
#if RENDER_HAS_GLES_BACKEND || RENDER_HAS_GL_BACKEND
#include <render/gles/intf_device_gles.h>
#endif
#if RENDER_HAS_VULKAN_BACKEND
#include <vulkan/vulkan.h>

#include <render/vulkan/intf_device_vk.h>
#endif
#include <scene/base/namespace.h>

#include <plugin_gs/ecs/components/gs_component.h>
#include <plugin_gs/ecs/systems/gs_system.h>
#include <plugin_gs/implementation_uids.h>
#include <plugin_gs/render/intf_render_data_store_default_gs.h>

// SR PLY vertex layout (66 floats = 264 bytes). Included directly so the
// synthesized PLY binary body always matches the engine parser layout.
#include "render_data_store_default_gs.h"

// Coverage counters are normally flushed by an atexit handler at process exit.
// This binary crashes during exit (SIGSEGV in __funcs_on_exit) before that
// handler runs, so counters must be dumped explicitly after each test.
// Weak symbols keep non-coverage builds linkable (both resolve to nullptr).
extern "C" __attribute__((weak)) void __gcov_dump(void);
extern "C" __attribute__((weak)) int __llvm_profile_write_file(void);

namespace {
void FlushCoverageCounters()
{
    if (__gcov_dump) {
        __gcov_dump(); // gcov instrumentation (clang --coverage)
    }
    if (__llvm_profile_write_file) {
        (void)__llvm_profile_write_file(); // llvm source-based instrumentation
    }
}
} // namespace

using namespace testing;
using namespace testing::ext;
using namespace BASE_NS;
using namespace CORE_NS;
using namespace RENDER_NS;

// Function pointers are defined in GsTest.cpp (single definition per binary).
CORE_BEGIN_NAMESPACE()
extern IPluginRegister& (*GetPluginRegister)();
extern void (*CreatePluginRegistry)(const struct PlatformCreateInfo& platformCreateInfo);
extern bool (*IsDebugBuild)();
extern BASE_NS::string_view (*GetVersion)();

namespace {
template <typename T>
bool LoadSrFunc(T& fn, const char* fName, void* handle)
{
    fn = reinterpret_cast<T>(dlsym(handle, fName));
    return fn != nullptr;
}
} // namespace
CORE_END_NAMESPACE()

namespace OHOS::Render3D {
// Implemented in GsTest.cpp: registers the "assets" test protocol.
void registerTestFileProtocol(CORE_NS::IFileManager& aFileManager);

namespace {

constexpr const char* SR_SCENE_NAME = "gen";
constexpr const char* SR_PLY_URI = "OhosRawFile://assets/gen_sr.ply";
constexpr const char* SR_PLY_KEY = "assets/gen_sr.ply";
constexpr const char* SR_KERNEL_JSON_KEY = "assets/gs3d_sr_kernel_gen.json";
constexpr const char* SR_KERNEL_BIN_KEY = "assets/gs3d_sr_kernel_gen.bin";
// The engine resolves the JSON "kernel_bin" field as "OhosRawFile://assets/" + name,
// so the field must carry the bare file name, not the mem-FS key.
constexpr const char* SR_KERNEL_BIN_NAME = "gs3d_sr_kernel_gen.bin";
constexpr const char* SR_CALIB_KEY = "assets/gs3d_t3h_calib_gen.bin";
constexpr size_t SR_TEST_NUM_GAUSSIANS = 1000;

static_assert(sizeof(GS::PlyVertexDataWithFilterAndSrParams) == 66u * sizeof(float),
    "SR PLY vertex layout mismatch (expected 66 floats per vertex)");

/**
 * Synthesizes and registers SR test assets into a MemoryFilesystem.
 *
 * MemoryFilesystem only keeps weak references to the backing storages, so the
 * returned IFile handles must be kept alive for the whole test (ownedFiles_).
 */
class SrAssetKit {
public:
    explicit SrAssetKit(CORE_NS::IFilesystem& fs) : fs_(fs) {}

    void AddFile(const BASE_NS::string& path, const void* data, size_t size)
    {
        auto file = fs_.CreateFile(path);
        ASSERT_TRUE(file);
        ASSERT_EQ(file->Write(data, static_cast<uint64_t>(size)), static_cast<uint64_t>(size));
        ownedFiles_.push_back(BASE_NS::move(file));
    }

    void AddFile(const BASE_NS::string& path, const BASE_NS::vector<uint8_t>& data)
    {
        AddFile(path, data.data(), data.size());
    }

    void AddTextFile(const BASE_NS::string& path, const BASE_NS::string& text)
    {
        AddFile(path, text.data(), text.size());
    }

    // Synthesizes a 66-property SR PLY (binary_little_endian):
    // position/normal/shs[48]/opacity/scale/rotation + filter3D + sr_params_0/1/2.
    // Normals are all-zero: the engine logs non-zero normals as a format violation.
    static BASE_NS::vector<uint8_t> MakeSrPly(size_t numGaussians, bool corruptNormals = false)
    {
        std::string h;
        h += "ply\n";
        h += "format binary_little_endian 1.0\n";
        h += "element vertex " + std::to_string(numGaussians) + "\n";
        static const char* const baseProps[] = { "x", "y", "z", "nx", "ny", "nz" };
        for (const char* p : baseProps) {
            h += "property float ";
            h += p;
            h += "\n";
        }
        static const char* const dcProps[] = { "f_dc_0", "f_dc_1", "f_dc_2" };
        for (const char* p : dcProps) {
            h += "property float ";
            h += p;
            h += "\n";
        }
        for (int i = 0; i < 45; ++i) {
            h += "property float f_rest_" + std::to_string(i) + "\n";
        }
        h += "property float opacity\n";
        static const char* const scaleProps[] = { "scale_0", "scale_1", "scale_2" };
        for (const char* p : scaleProps) {
            h += "property float ";
            h += p;
            h += "\n";
        }
        static const char* const rotProps[] = { "rot_0", "rot_1", "rot_2", "rot_3" };
        for (const char* p : rotProps) {
            h += "property float ";
            h += p;
            h += "\n";
        }
        h += "property float filter3D\n";
        static const char* const srProps[] = { "sr_params_0", "sr_params_1", "sr_params_2" };
        for (const char* p : srProps) {
            h += "property float ";
            h += p;
            h += "\n";
        }
        h += "element face 0\nend_header\n";

        BASE_NS::vector<uint8_t> bytes;
        bytes.reserve(h.size() + numGaussians * sizeof(GS::PlyVertexDataWithFilterAndSrParams));
        bytes.append(h.begin(), h.end());

        const float logScale = std::log(0.02f);
        for (size_t i = 0; i < numGaussians; ++i) {
            GS::PlyVertexDataWithFilterAndSrParams v {};
            v.position[0] = static_cast<float>(i % 20u) * 0.05f - 0.5f;
            v.position[1] = static_cast<float>((i / 20u) % 20u) * 0.05f - 0.5f;
            v.position[2] = -1.0f - static_cast<float>(i / 400u) * 0.01f;
            if (corruptNormals && (i == 0u)) {
                v.normal[0] = 1.0f;
            }
            v.shs[0] = v.shs[1] = v.shs[2] = 0.5f;
            v.scale[0] = v.scale[1] = v.scale[2] = logScale;
            v.rotation[3] = 1.0f;
            v.filter3D = 1.0f;
            v.srParams[0] = 0.1f;
            v.srParams[1] = 0.2f;
            v.srParams[2] = 0.3f;
            const auto* raw = reinterpret_cast<const uint8_t*>(&v);
            bytes.append(raw, raw + sizeof(v));
        }
        return bytes;
    }

    // Header declares declaredGaussians vertices but the binary body only
    // carries actualGaussians -> engine size validation must reject it.
    static BASE_NS::vector<uint8_t> MakeTruncatedSrPly(size_t declaredGaussians, size_t actualGaussians)
    {
        auto full = MakeSrPly(declaredGaussians);
        const size_t headerSize = full.size() - declaredGaussians * sizeof(GS::PlyVertexDataWithFilterAndSrParams);
        full.resize(headerSize + actualGaussians * sizeof(GS::PlyVertexDataWithFilterAndSrParams));
        return full;
    }

    static BASE_NS::string MakeKernelJson(
        uint32_t inChannels, uint32_t kernelSize, uint32_t srScale, const BASE_NS::string& binName)
    {
        std::string j;
        j += "{\"in_channels\":" + std::to_string(inChannels);
        j += ",\"kernel_size\":" + std::to_string(kernelSize);
        j += ",\"sr_scale\":" + std::to_string(srScale);
        j += ",\"bilinear_residual\":true";
        j += ",\"kernel_bin\":\"" + std::string(binName.c_str()) + "\"}";
        return BASE_NS::string(j.c_str());
    }

    // Folded kernel payload: srScale^2 * inChannels * kernelSize^2 float32 values.
    // trimBytes cuts bytes off the tail to synthesize size-mismatch negatives.
    static BASE_NS::vector<uint8_t> MakeKernelBin(
        uint32_t inChannels, uint32_t kernelSize, uint32_t srScale, size_t trimBytes = 0)
    {
        const size_t floatCount =
            static_cast<size_t>(srScale) * srScale * inChannels * kernelSize * kernelSize;
        const size_t byteCount = floatCount * sizeof(float);
        EXPECT_TRUE(trimBytes < byteCount);
        BASE_NS::vector<uint8_t> bytes(byteCount);
        for (size_t i = 0; i < floatCount; ++i) {
            const float value = static_cast<float>(i) * 0.001f;
            std::memcpy(bytes.data() + i * sizeof(float), &value, sizeof(float));
        }
        if (trimBytes > 0) {
            bytes.resize(byteCount - trimBytes);
        }
        return bytes;
    }

private:
    CORE_NS::IFilesystem& fs_;
    BASE_NS::vector<CORE_NS::IFile::Ptr> ownedFiles_;
};

} // namespace

/**
 * Test fixture for the lightweight super-resolution (3dgs-sr) pipeline.
 * Mirrors PluginGSTest from GsTest.cpp and additionally re-registers the
 * "OhosRawFile" protocol as an in-memory filesystem for SR asset synthesis.
 */
class PluginGSSrTest : public testing::Test {
public:
    CORE_NS::IEngine::Ptr engine;
    RENDER_NS::IRenderContext::Ptr renderContext;
    CORE3D_NS::IGraphicsContext::Ptr graphicsContext;

    Core::IEcs::Ptr ecs;
    void* libHandle_ { nullptr };

    CORE_NS::IFilesystem::Ptr memFs_;
    CORE3D_NS::ISceneNode* rootNode_ { nullptr };
    BASE_NS::unique_ptr<SrAssetKit> srAssets_;

    void Init()
    {
        if (ecs) {
            return;
        }

        graphicsContext->Init();
        engine->Init();
        ecs = engine->CreateEcs();
        ecs->Initialize();
    }

    void TickOnce()
    {
        ASSERT_TRUE(ecs);
        auto* ecsRawPtr = ecs.get();
        engine->TickFrame(BASE_NS::array_view(&ecsRawPtr, 1));
    }

    // "assets://" sources have no backing file system in this harness, so the
    // plain banana model never reaches a primitive and isLoaded never reports
    // ready. The tests using this helper only need GsSystem to have run enough
    // updates to create the GS data store and its render data.
    void AwaitGsStoreReady(const uint32_t maxTicks = 100u)
    {
        ASSERT_TRUE(ecs);
        for (uint32_t i = 0; i < maxTicks; ++i) {
            TickOnce();
            if (auto* store = GetDataStore(); store && store->GetGsRenderData()) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }

    void AwaitAsyncGsLoad(const CORE_NS::Entity entity, const uint64_t timeoutSeconds = 60u)
    {
        GS::IGsComponentManager* gsComponentManager = CORE_NS::GetManager<GS::IGsComponentManager>(*ecs);
        ASSERT_TRUE(gsComponentManager);

        const auto timeout = std::chrono::seconds(timeoutSeconds);
        const auto start = std::chrono::steady_clock::now();

        ASSERT_TRUE(CORE_NS::EntityUtil::IsValid(entity));
        ASSERT_TRUE(gsComponentManager->HasComponent(entity));

        while (std::chrono::steady_clock::now() - start < timeout) {
            if (gsComponentManager->Read(entity)->isLoaded) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            TickOnce();
        }

        // tick once more to flip the render data storage
        TickOnce();
    }

    GS::IRenderDataStoreDefaultGs* GetDataStore()
    {
        return static_cast<GS::IRenderDataStoreDefaultGs*>(
            renderContext->GetRenderDataStoreManager().GetRenderDataStore("RenderDataStoreDefaultGs").get());
    }

    // Waits until the store reports the lightweight SR pipeline as active
    // (flags live in the ping-pong render data and flip one frame after load).
    bool AwaitLightweightSrActive(GS::IRenderDataStoreDefaultGs* dataStore, uint32_t maxTicks = 20)
    {
        for (uint32_t i = 0; i < maxTicks; ++i) {
            if (dataStore->IsLightweightSrActive()) {
                return true;
            }
            TickOnce();
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        return dataStore->IsLightweightSrActive();
    }

    // Waits until the lightweight SR LR/attrs render targets exist after the
    // render target re-sync pass has run in GsSystem::Update.
    bool AwaitSrRenderTargets(const GS::IRenderDataStoreDefaultGs* dataStore, uint32_t maxTicks = 20)
    {
        for (uint32_t i = 0; i < maxTicks; ++i) {
            TickOnce();
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            const GS::GsRenderData* rd = dataStore->GetGsRenderData();
            if (rd && RENDER_NS::RenderHandleUtil::IsValid(rd->lrColorTargetHandle.GetHandle()) &&
                RENDER_NS::RenderHandleUtil::IsValid(rd->attrsTargetHandle.GetHandle())) {
                return true;
            }
        }
        return false;
    }

    // Standard scene: root node + render configuration + 512x512 main camera.
    void CreateScene()
    {
        ASSERT_TRUE(ecs);
        CORE3D_NS::INodeSystem* nodeSystem = CORE_NS::GetSystem<CORE3D_NS::INodeSystem>(*ecs);
        ASSERT_TRUE(nodeSystem);

        auto renderConfigMgr = CORE_NS::GetManager<CORE3D_NS::IRenderConfigurationComponentManager>(*ecs);
        auto cameraManager = CORE_NS::GetManager<CORE3D_NS::ICameraComponentManager>(*ecs);
        ASSERT_TRUE(renderConfigMgr);
        ASSERT_TRUE(cameraManager);

        rootNode_ = nodeSystem->CreateNode();
        ASSERT_TRUE(rootNode_);

        CORE_NS::Entity rootEntity = rootNode_->GetEntity();
        renderConfigMgr->Create(rootEntity);

        const auto& sceneUtil = graphicsContext->GetSceneUtil();

        CORE3D_NS::INameComponentManager* nameManager = CORE_NS::GetManager<CORE3D_NS::INameComponentManager>(*ecs);
        ASSERT_TRUE(nameManager);

        CORE_NS::Entity cameraEntity =
            sceneUtil.CreateCamera(*ecs, Math::Vec3(0, 0, 0), Math::Quat(0, 0, 0, 1), 0.1f, 100.0f, 60.0f);
        nameManager->Set(cameraEntity, { "SrMainCamera" });

        auto node = nodeSystem->GetNode(cameraEntity);
        ASSERT_TRUE(node);
        node->SetParent(*rootNode_);

        float yfov = 60.0f;
        if (auto cameraHandle = cameraManager->Write(cameraEntity); cameraHandle) {
            cameraHandle->sceneFlags |= CORE3D_NS::CameraComponent::SceneFlagBits::MAIN_CAMERA_BIT;
            cameraHandle->pipelineFlags |= CORE3D_NS::CameraComponent::PipelineFlagBits::CLEAR_COLOR_BIT |
                                           CORE3D_NS::CameraComponent::PipelineFlagBits::DEPTH_OUTPUT_BIT;
            cameraHandle->renderingPipeline = CORE3D_NS::CameraComponent::RenderingPipeline::LIGHT_FORWARD;
            cameraHandle->clearColorValue = { 0.0f, 0.0f, 0.0f, 0.0f };
            cameraHandle->layerMask = CORE3D_NS::LayerConstants::ALL_LAYER_MASK;
            yfov = cameraHandle->yFov;
        }

        sceneUtil.UpdateCameraViewport(*ecs, cameraEntity, { 512, 512 }, true, yfov, 1.0f);
    }

    // Creates a GS component with the given model URI and SR settings.
    CORE_NS::Entity AddGsObject(const BASE_NS::string& gsPath, bool enableSr, const BASE_NS::string& srKernelPath = "")
    {
        CORE3D_NS::INodeSystem* nodeSystem = CORE_NS::GetSystem<CORE3D_NS::INodeSystem>(*ecs);
        EXPECT_TRUE(nodeSystem);
        EXPECT_TRUE(rootNode_);
        if (!nodeSystem || !rootNode_) {
            return {};
        }

        CORE3D_NS::ISceneNode* splatsNode = nodeSystem->CreateNode();
        EXPECT_TRUE(splatsNode);
        splatsNode->SetParent(*rootNode_);
        CORE_NS::Entity gsEntity = splatsNode->GetEntity();

        CORE_NS::IComponentManager* gsComponentManager = ecs->GetComponentManager(GS::IGsComponentManager::UID);
        EXPECT_TRUE(gsComponentManager);
        gsComponentManager->Create(gsEntity);

        if (auto data = CORE_NS::ScopedHandle<GS::GsComponent>(gsComponentManager->GetData(gsEntity))) {
            data->gsPath = gsPath;
            data->useFadeAnimation = false;
            data->gsScaleFactor = 2;
            data->maxShDegreeOverride = 3;
            data->computeLods = false;
            data->enableSr = enableSr;
            if (!srKernelPath.empty()) {
                data->srKernelPath = srKernelPath;
            }
        }
        return gsEntity;
    }

    void SetUp() override
    {
        // Load Engine DLL (function pointers are shared with GsTest.cpp)
        libHandle_ = dlopen(LIB_ENGINE_CORE, RTLD_LAZY | RTLD_NODELETE);
        ASSERT_TRUE(libHandle_);
        ASSERT_TRUE(LoadSrFunc(
            CORE_NS::CreatePluginRegistry, "_ZN4Core20CreatePluginRegistryERKNS_18PlatformCreateInfoE", libHandle_));
        ASSERT_TRUE(LoadSrFunc(CORE_NS::GetPluginRegister, "_ZN4Core17GetPluginRegisterEv", libHandle_));
        ASSERT_TRUE(LoadSrFunc(CORE_NS::IsDebugBuild, "_ZN4Core12IsDebugBuildEv", libHandle_));
        ASSERT_TRUE(LoadSrFunc(CORE_NS::GetVersion, "_ZN4Core13GetVersionRevEv", libHandle_));

        // Setup
#define TO_STRING(name) #name
#define PLATFORM_PATH_NAME(name) TO_STRING(name)
        CORE_NS::PlatformCreateInfo platformCreateInfo {
            PLATFORM_PATH_NAME(PLATFORM_CORE_ROOT_PATH),
            PLATFORM_PATH_NAME(PLATFORM_CORE_PLUGIN_PATH),
            PLATFORM_PATH_NAME(PLATFORM_APP_ROOT_PATH),
            PLATFORM_PATH_NAME(PLATFORM_APP_PLUGIN_PATH)
        };
#undef TO_STRING
#undef PLATFORM_PATH_NAME

        CORE_NS::CreatePluginRegistry(platformCreateInfo);

        auto factory = CORE_NS::GetInstance<CORE_NS::IEngineFactory>(CORE_NS::UID_ENGINE_FACTORY);
        engine = factory->Create({ platformCreateInfo, { "GsSrApiTests", 0, 1, 0 }, {} });
        engine->Init();

        registerTestFileProtocol(engine->GetFileManager());

        InstallOhosRawFileMemFs();

        constexpr BASE_NS::Uid plugins[] = {
            RENDER_NS::UID_RENDER_PLUGIN,
            CORE3D_NS::UID_3D_PLUGIN,
            SCENE_NS::UID_SCENE_PLUGIN, // GsNode
            GS::UID_GS_PLUGIN,
        };
        ASSERT_TRUE(CORE_NS::GetPluginRegister().LoadPlugins(plugins));

        renderContext = BASE_NS::refcnt_ptr<RENDER_NS::IRenderContext>(
            engine->GetInterface<CORE_NS::IClassFactory>()->CreateInstance(RENDER_NS::UID_RENDER_CONTEXT));

        RENDER_NS::DeviceCreateInfo deviceCreateInfo;
#if RENDER_HAS_VULKAN_BACKEND
        RENDER_NS::BackendExtraVk vkExtra;
        deviceCreateInfo.backendType = RENDER_NS::DeviceBackendType::VULKAN;
        deviceCreateInfo.backendConfiguration = &vkExtra;
#elif RENDER_HAS_GLES_BACKEND
        RENDER_NS::BackendExtraGLES glesExtra;
        glesExtra.applicationContext = EGL_NO_CONTEXT;
        glesExtra.sharedContext = EGL_NO_CONTEXT;
        glesExtra.MSAASamples = 0;
        glesExtra.depthBits = 24; // 24: bits of depth
        deviceCreateInfo.backendType = RENDER_NS::DeviceBackendType::OPENGLES;
        deviceCreateInfo.backendConfiguration = &glesExtra;
#elif RENDER_HAS_GL_BACKEND
        RENDER_NS::BackendExtraGL glExtra;
        glExtra.MSAASamples = 0;
        glExtra.depthBits = 24; // 24: bits of depth
        glExtra.alphaBits = 8; // 8: bits of alpha
        glExtra.stencilBits = 0;
        deviceCreateInfo.backendType = RENDER_NS::DeviceBackendType::OPENGL;
        deviceCreateInfo.backendConfiguration = &glExtra;
#endif
        auto rrc = renderContext->Init({ { "GsSrTUnitTests", 1, 0, 0 }, deviceCreateInfo });
        ASSERT_EQ(rrc, RenderResultCode::RENDER_SUCCESS);

        graphicsContext = CORE_NS::CreateInstance<CORE3D_NS::IGraphicsContext>(
            *renderContext->GetInterface<CORE_NS::IClassFactory>(), CORE3D_NS::UID_GRAPHICS_CONTEXT);
    }

    // Re-registers "OhosRawFile" as an in-memory filesystem so the hardcoded
    // engine SR paths ("OhosRawFile://assets/...") resolve to synthesized data.
    void InstallOhosRawFileMemFs()
    {
        // IFileSystemApi is a global-registry singleton (createInterface is null
        // for its UID): fetch via GetInstance, the same way the engine does.
        auto fsApi = CORE_NS::GetInstance<CORE_NS::IFileSystemApi>(CORE_NS::UID_FILESYSTEM_API_FACTORY);
        ASSERT_TRUE(fsApi);
        memFs_ = fsApi->CreateMemFileSystem();
        ASSERT_TRUE(memFs_);
        srAssets_ = BASE_NS::make_unique<SrAssetKit>(*memFs_);

        auto& fileManager = engine->GetFileManager();
        fileManager.UnregisterFilesystem("OhosRawFile"); // drop any platform registration (no-op if absent)
        // Ownership of the filesystem is transferred to the engine file manager.
        ASSERT_TRUE(fileManager.RegisterFilesystem("OhosRawFile", BASE_NS::move(memFs_)));
    }

    void TearDown() override
    {
        if (renderContext) {
            renderContext->GetDevice().DestroySwapchain();
            renderContext->GetRenderer().RenderFrame({});
        }

        graphicsContext = nullptr;
        renderContext = nullptr;
        ecs = nullptr;
        srAssets_ = nullptr; // release in-memory file handles
        memFs_ = nullptr; // no-op: ownership was transferred to the engine file manager
        engine = nullptr;

        // Flush coverage counters before the (crashing) process exit path.
        FlushCoverageCounters();
    }
};

/**
 * @tc.name: GsSrStoreFlagsTest
 * @tc.desc: Verify SR runtime flag API on the GS render data store
 * @tc.type: FUNC
 */
HWTEST_F(PluginGSSrTest, GsSrStoreFlagsTest, TestSize.Level1)
{
    Init();

    // The GS data store is created by GsSystem on the first update.
    GS::IRenderDataStoreDefaultGs* dataStore = nullptr;
    for (int i = 0; i < 10 && !dataStore; ++i) {
        TickOnce();
        dataStore = GetDataStore();
    }
    ASSERT_TRUE(dataStore);

    // Default state: disabled and inactive.
    EXPECT_FALSE(dataStore->GetLightweightSrEnabled());
    EXPECT_FALSE(dataStore->IsLightweightSrActive());

    // Enabling the flag alone must not report an active pipeline:
    // kernel and SR params still need to be loaded.
    dataStore->SetLightweightSrEnabled(true);
    EXPECT_TRUE(dataStore->GetLightweightSrEnabled());
    EXPECT_FALSE(dataStore->IsLightweightSrActive());

    dataStore->SetLightweightSrEnabled(false);
    EXPECT_FALSE(dataStore->GetLightweightSrEnabled());
    EXPECT_FALSE(dataStore->IsLightweightSrActive());

    // const overloads: GetGsRenderData() const and flag getters.
    const GS::IRenderDataStoreDefaultGs* constDataStore = dataStore;
    ASSERT_TRUE(constDataStore);
    const GS::GsRenderData* constRd = constDataStore->GetGsRenderData();
    ASSERT_TRUE(constRd);
    EXPECT_FALSE(constRd->lightweightSrEnabled);
    EXPECT_FALSE(constRd->srParamsLoaded);
    EXPECT_FALSE(constRd->foldedKernelLoaded);
}

/**
 * @tc.name: GsSrLoadFoldedKernelTest
 * @tc.desc: Verify IGsSystem::LoadFoldedKernel loads kernel metadata and binary
 * @tc.type: FUNC
 */
HWTEST_F(PluginGSSrTest, GsSrLoadFoldedKernelTest, TestSize.Level1)
{
    Init();
    CreateScene();

    // Load a plain model first: LoadFoldedKernel requires the GS data store
    // (created during GsSystem updates) and its render data.
    auto banana = AddGsObject("assets://banana.ply", false);
    ASSERT_TRUE(CORE_NS::EntityUtil::IsValid(banana));
    TickOnce();
    AwaitGsStoreReady();

    // sr_scale=2 makes the JSON parsing observable (default is 4):
    // expected bin size = 2*2 * 4ch * 1*1 * 4B = 64B.
    srAssets_->AddTextFile(SR_KERNEL_JSON_KEY, SrAssetKit::MakeKernelJson(4, 1, 2, SR_KERNEL_BIN_NAME));
    srAssets_->AddFile(SR_KERNEL_BIN_KEY, SrAssetKit::MakeKernelBin(4, 1, 2));

    auto dataStore = GetDataStore();
    ASSERT_TRUE(dataStore);
    GS::IGsSystem* gsSystem = CORE_NS::GetSystem<GS::IGsSystem>(*ecs);
    ASSERT_TRUE(gsSystem);

    GS::GsRenderData* renderData = dataStore->GetGsRenderData();
    ASSERT_TRUE(renderData);
    EXPECT_FALSE(renderData->foldedKernelLoaded);

    EXPECT_TRUE(gsSystem->LoadFoldedKernel("OhosRawFile://assets/gs3d_sr_kernel_gen.json", SR_SCENE_NAME, renderData));

    // Runtime metadata is stored on the render data.
    EXPECT_TRUE(renderData->foldedKernelLoaded);
    EXPECT_EQ(renderData->srInChannels, 4u);
    EXPECT_EQ(renderData->srKernelSize, 1u);
    EXPECT_EQ(renderData->srScale, 2u);

    // Kernel SSBO is created with the exact payload size.
    EXPECT_TRUE(RENDER_NS::RenderHandleUtil::IsValid(renderData->foldedKernelHandle.GetHandle()));
    auto& gpuResourceMgr = renderContext->GetDevice().GetGpuResourceManager();
    const auto kernelDesc = gpuResourceMgr.GetBufferDescriptor(renderData->foldedKernelHandle);
    EXPECT_EQ(kernelDesc.byteSize, 64u);
}

/**
 * @tc.name: GsSrLoadFoldedKernelNegativeTest
 * @tc.desc: Verify LoadFoldedKernel failure paths (missing/invalid inputs)
 * @tc.type: FUNC
 */
HWTEST_F(PluginGSSrTest, GsSrLoadFoldedKernelNegativeTest, TestSize.Level1)
{
    Init();
    CreateScene();

    auto banana = AddGsObject("assets://banana.ply", false);
    ASSERT_TRUE(CORE_NS::EntityUtil::IsValid(banana));
    TickOnce();
    AwaitGsStoreReady();

    auto dataStore = GetDataStore();
    ASSERT_TRUE(dataStore);
    GS::IGsSystem* gsSystem = CORE_NS::GetSystem<GS::IGsSystem>(*ecs);
    ASSERT_TRUE(gsSystem);
    GS::GsRenderData* renderData = dataStore->GetGsRenderData();
    ASSERT_TRUE(renderData);

    // 1) JSON missing.
    EXPECT_FALSE(gsSystem->LoadFoldedKernel("OhosRawFile://assets/gs3d_sr_kernel_missing.json", SR_SCENE_NAME,
        renderData));

    // 2) Kernel binary size mismatch (4 bytes short).
    srAssets_->AddTextFile("assets/gs3d_sr_kernel_bad.json",
        SrAssetKit::MakeKernelJson(4, 1, 4, "gs3d_sr_kernel_bad.bin"));
    srAssets_->AddFile("assets/gs3d_sr_kernel_bad.bin", SrAssetKit::MakeKernelBin(4, 1, 4, 4));
    EXPECT_FALSE(gsSystem->LoadFoldedKernel("OhosRawFile://assets/gs3d_sr_kernel_bad.json", SR_SCENE_NAME,
        renderData));

    // 3) JSON missing mandatory fields.
    srAssets_->AddTextFile("assets/gs3d_sr_kernel_partial.json", "{\"sr_scale\":4}");
    EXPECT_FALSE(gsSystem->LoadFoldedKernel("OhosRawFile://assets/gs3d_sr_kernel_partial.json", SR_SCENE_NAME,
        renderData));

    // 4) Null render data.
    EXPECT_FALSE(gsSystem->LoadFoldedKernel("OhosRawFile://assets/gs3d_sr_kernel_bad.json", SR_SCENE_NAME, nullptr));

    EXPECT_FALSE(renderData->foldedKernelLoaded);
    EXPECT_FALSE(RENDER_NS::RenderHandleUtil::IsValid(renderData->foldedKernelHandle.GetHandle()));
}

/**
 * @tc.name: GsSrLoadT3hCalibTest
 * @tc.desc: Verify IGsSystem::LoadT3hCalib loads the YUV->RGB calibration matrix
 * @tc.type: FUNC
 */
HWTEST_F(PluginGSSrTest, GsSrLoadT3hCalibTest, TestSize.Level1)
{
    Init();
    CreateScene();

    auto banana = AddGsObject("assets://banana.ply", false);
    ASSERT_TRUE(CORE_NS::EntityUtil::IsValid(banana));
    TickOnce();
    AwaitGsStoreReady();

    auto dataStore = GetDataStore();
    ASSERT_TRUE(dataStore);
    GS::IGsSystem* gsSystem = CORE_NS::GetSystem<GS::IGsSystem>(*ecs);
    ASSERT_TRUE(gsSystem);
    GS::GsRenderData* renderData = dataStore->GetGsRenderData();
    ASSERT_TRUE(renderData);

    // Default calibration is the BT.601 inverse.
    EXPECT_FLOAT_EQ(renderData->calibMrow0.x, 1.0f);
    EXPECT_FLOAT_EQ(renderData->calibMrow0.z, 1.402f);
    EXPECT_FLOAT_EQ(renderData->calibMrow0.w, -0.701f);

    // 48 bytes = 12 floats: 3x3 row-major + 3 bias values.
    const float calib[12] = { 1.5f, 0.1f, 0.2f, 0.1f, 1.6f, 0.3f, 0.05f, 0.2f, 1.7f, 0.11f, 0.22f, 0.33f };
    srAssets_->AddFile(SR_CALIB_KEY, calib, sizeof(calib));

    EXPECT_TRUE(gsSystem->LoadT3hCalib(SR_SCENE_NAME, renderData));

    // Row-major 3x3 in xyz, bias (indices 9..11) in w.
    EXPECT_FLOAT_EQ(renderData->calibMrow0.x, 1.5f);
    EXPECT_FLOAT_EQ(renderData->calibMrow0.y, 0.1f);
    EXPECT_FLOAT_EQ(renderData->calibMrow0.z, 0.2f);
    EXPECT_FLOAT_EQ(renderData->calibMrow0.w, 0.11f);
    EXPECT_FLOAT_EQ(renderData->calibMrow1.x, 0.1f);
    EXPECT_FLOAT_EQ(renderData->calibMrow1.y, 1.6f);
    EXPECT_FLOAT_EQ(renderData->calibMrow1.z, 0.3f);
    EXPECT_FLOAT_EQ(renderData->calibMrow1.w, 0.22f);
    EXPECT_FLOAT_EQ(renderData->calibMrow2.x, 0.05f);
    EXPECT_FLOAT_EQ(renderData->calibMrow2.y, 0.2f);
    EXPECT_FLOAT_EQ(renderData->calibMrow2.z, 1.7f);
    EXPECT_FLOAT_EQ(renderData->calibMrow2.w, 0.33f);

    // Negative: wrong payload size (40 bytes).
    const float badCalib[10] = {};
    srAssets_->AddFile("assets/gs3d_t3h_calib_bad.bin", badCalib, sizeof(badCalib));
    EXPECT_FALSE(gsSystem->LoadT3hCalib("bad", renderData));

    // Negative: scene without a calibration file.
    EXPECT_FALSE(gsSystem->LoadT3hCalib("nosuchscene", renderData));
}

/**
 * @tc.name: GsSrAutoLoadTest
 * @tc.desc: Verify enableSr auto-loads kernel+params and arms the SR pipeline
 * @tc.type: FUNC
 */
HWTEST_F(PluginGSSrTest, GsSrAutoLoadTest, TestSize.Level1)
{
    Init();
    CreateScene();

    // Full SR asset set for scene "gen" (derived from "gen_sr.ply").
    srAssets_->AddFile(SR_PLY_KEY, SrAssetKit::MakeSrPly(SR_TEST_NUM_GAUSSIANS));
    srAssets_->AddTextFile(SR_KERNEL_JSON_KEY, SrAssetKit::MakeKernelJson(4, 1, 4, SR_KERNEL_BIN_NAME));
    srAssets_->AddFile(SR_KERNEL_BIN_KEY, SrAssetKit::MakeKernelBin(4, 1, 4));

    auto gsEntity = AddGsObject(SR_PLY_URI, true);
    ASSERT_TRUE(CORE_NS::EntityUtil::IsValid(gsEntity));
    TickOnce();
    AwaitAsyncGsLoad(gsEntity);

    auto gsManager = CORE_NS::GetManager<GS::IGsComponentManager>(*ecs);
    ASSERT_TRUE(gsManager);
    ASSERT_TRUE(gsManager->Read(gsEntity)->isLoaded);
    EXPECT_TRUE(gsManager->Read(gsEntity)->isPrimitiveValid);

    auto dataStore = GetDataStore();
    ASSERT_TRUE(dataStore);
    EXPECT_TRUE(AwaitLightweightSrActive(dataStore));

    const GS::IRenderDataStoreDefaultGs* constDataStore = dataStore;
    const GS::GsRenderData* renderData = constDataStore->GetGsRenderData();
    ASSERT_TRUE(renderData);
    EXPECT_TRUE(renderData->lightweightSrEnabled);
    EXPECT_TRUE(renderData->srParamsLoaded);
    EXPECT_TRUE(renderData->foldedKernelLoaded);
    EXPECT_EQ(renderData->srInChannels, 4u);
    EXPECT_EQ(renderData->srKernelSize, 1u);
    EXPECT_EQ(renderData->srScale, 4u);

    // Per-gaussian SR attributes uploaded to an SSBO sized numGs * vec3.
    auto& gpuResourceMgr = renderContext->GetDevice().GetGpuResourceManager();
    EXPECT_TRUE(RENDER_NS::RenderHandleUtil::IsValid(renderData->srParamsHandle.GetHandle()));
    EXPECT_EQ(gpuResourceMgr.GetBufferDescriptor(renderData->srParamsHandle).byteSize,
        static_cast<uint32_t>(SR_TEST_NUM_GAUSSIANS * sizeof(BASE_NS::Math::Vec3)));
    EXPECT_TRUE(RENDER_NS::RenderHandleUtil::IsValid(renderData->foldedKernelHandle.GetHandle()));

    // Primitive registered and classified as full-harmonics SR format.
    const auto primitives = constDataStore->GetGsPrimitives();
    bool found = false;
    for (const auto& primitive : primitives) {
        if (primitive.gsPath == SR_PLY_URI) {
            found = true;
            EXPECT_TRUE(primitive.isValid);
            EXPECT_EQ(primitive.numGs, static_cast<uint32_t>(SR_TEST_NUM_GAUSSIANS));
            EXPECT_EQ(primitive.shDegree, 3u);
        }
    }
    EXPECT_TRUE(found);
}

/**
 * @tc.name: GsSrKernelPathOverrideTest
 * @tc.desc: Verify GsComponent::srKernelPath overrides the auto-derived path
 * @tc.type: FUNC
 */
HWTEST_F(PluginGSSrTest, GsSrKernelPathOverrideTest, TestSize.Level1)
{
    Init();
    CreateScene();

    srAssets_->AddFile(SR_PLY_KEY, SrAssetKit::MakeSrPly(SR_TEST_NUM_GAUSSIANS));
    // Only the custom kernel exists; the default gs3d_sr_kernel_gen.json is
    // intentionally NOT registered, so the override must be used.
    srAssets_->AddTextFile("assets/custom_kernel.json", SrAssetKit::MakeKernelJson(4, 1, 4, "custom_kernel.bin"));
    srAssets_->AddFile("assets/custom_kernel.bin", SrAssetKit::MakeKernelBin(4, 1, 4));

    auto gsEntity = AddGsObject(SR_PLY_URI, true, "OhosRawFile://assets/custom_kernel.json");
    ASSERT_TRUE(CORE_NS::EntityUtil::IsValid(gsEntity));
    TickOnce();
    AwaitAsyncGsLoad(gsEntity);

    auto gsManager = CORE_NS::GetManager<GS::IGsComponentManager>(*ecs);
    ASSERT_TRUE(gsManager);
    EXPECT_TRUE(gsManager->Read(gsEntity)->isPrimitiveValid);

    auto dataStore = GetDataStore();
    ASSERT_TRUE(dataStore);
    EXPECT_TRUE(AwaitLightweightSrActive(dataStore));

    const GS::GsRenderData* renderData =
        static_cast<const GS::IRenderDataStoreDefaultGs*>(dataStore)->GetGsRenderData();
    ASSERT_TRUE(renderData);
    EXPECT_TRUE(renderData->foldedKernelLoaded);
    EXPECT_TRUE(renderData->srParamsLoaded);
}

/**
 * @tc.name: GsSrAutoLoadNoAssetsTest
 * @tc.desc: Verify SR auto-load degrades gracefully when kernel assets are missing
 * @tc.type: FUNC
 */
HWTEST_F(PluginGSSrTest, GsSrAutoLoadNoAssetsTest, TestSize.Level1)
{
    Init();
    CreateScene();

    // SR PLY only: no kernel JSON/BIN registered for scene "gen".
    srAssets_->AddFile(SR_PLY_KEY, SrAssetKit::MakeSrPly(SR_TEST_NUM_GAUSSIANS));

    auto gsEntity = AddGsObject(SR_PLY_URI, true);
    ASSERT_TRUE(CORE_NS::EntityUtil::IsValid(gsEntity));
    TickOnce();
    AwaitAsyncGsLoad(gsEntity);

    // The model itself must load and stay renderable.
    auto gsManager = CORE_NS::GetManager<GS::IGsComponentManager>(*ecs);
    ASSERT_TRUE(gsManager);
    ASSERT_TRUE(gsManager->Read(gsEntity)->isLoaded);
    EXPECT_TRUE(gsManager->Read(gsEntity)->isPrimitiveValid);

    auto dataStore = GetDataStore();
    ASSERT_TRUE(dataStore);
    // Give the pipeline a few updates before asserting the degraded state.
    for (int i = 0; i < 5; ++i) {
        TickOnce();
    }
    EXPECT_FALSE(dataStore->IsLightweightSrActive());

    const GS::GsRenderData* renderData =
        static_cast<const GS::IRenderDataStoreDefaultGs*>(dataStore)->GetGsRenderData();
    ASSERT_TRUE(renderData);
    // SR params come from the PLY, but without the kernel the pipeline stays off.
    EXPECT_TRUE(renderData->srParamsLoaded);
    EXPECT_FALSE(renderData->foldedKernelLoaded);
    EXPECT_FALSE(renderData->lightweightSrEnabled);
}

/**
 * @tc.name: GsSrDisabledTest
 * @tc.desc: Verify enableSr=false skips SR auto-load entirely
 * @tc.type: FUNC
 */
HWTEST_F(PluginGSSrTest, GsSrDisabledTest, TestSize.Level1)
{
    Init();
    CreateScene();

    // Full asset set present, but the component opts out via enableSr=false.
    srAssets_->AddFile(SR_PLY_KEY, SrAssetKit::MakeSrPly(SR_TEST_NUM_GAUSSIANS));
    srAssets_->AddTextFile(SR_KERNEL_JSON_KEY, SrAssetKit::MakeKernelJson(4, 1, 4, SR_KERNEL_BIN_NAME));
    srAssets_->AddFile(SR_KERNEL_BIN_KEY, SrAssetKit::MakeKernelBin(4, 1, 4));

    auto gsEntity = AddGsObject(SR_PLY_URI, false);
    ASSERT_TRUE(CORE_NS::EntityUtil::IsValid(gsEntity));
    TickOnce();
    AwaitAsyncGsLoad(gsEntity);

    auto gsManager = CORE_NS::GetManager<GS::IGsComponentManager>(*ecs);
    ASSERT_TRUE(gsManager);
    ASSERT_TRUE(gsManager->Read(gsEntity)->isLoaded);
    EXPECT_TRUE(gsManager->Read(gsEntity)->isPrimitiveValid);

    auto dataStore = GetDataStore();
    ASSERT_TRUE(dataStore);
    for (int i = 0; i < 5; ++i) {
        TickOnce();
    }
    EXPECT_FALSE(dataStore->IsLightweightSrActive());

    const GS::GsRenderData* renderData =
        static_cast<const GS::IRenderDataStoreDefaultGs*>(dataStore)->GetGsRenderData();
    ASSERT_TRUE(renderData);
    // TryAutoLoadSrData is skipped: no kernel load, no enable.
    EXPECT_FALSE(renderData->foldedKernelLoaded);
    EXPECT_FALSE(renderData->lightweightSrEnabled);
    // PLY parsing is independent of enableSr: SR params are still collected.
    EXPECT_TRUE(renderData->srParamsLoaded);
}

/**
 * @tc.name: GsSrRtResyncTest
 * @tc.desc: Verify SR render targets are re-synced when SR activates after a plain load
 * @tc.type: FUNC
 */
HWTEST_F(PluginGSSrTest, GsSrRtResyncTest, TestSize.Level1)
{
    Init();
    CreateScene();

    // First load a plain (non-SR) model: render targets get created with the
    // gsScaleFactor downscale and no lightweight SR LR/attrs targets exist.
    auto banana = AddGsObject("assets://banana.ply", false);
    ASSERT_TRUE(CORE_NS::EntityUtil::IsValid(banana));
    TickOnce();
    AwaitGsStoreReady();

    auto dataStore = GetDataStore();
    ASSERT_TRUE(dataStore);
    EXPECT_FALSE(dataStore->IsLightweightSrActive());
    {
        const GS::GsRenderData* renderData =
            static_cast<const GS::IRenderDataStoreDefaultGs*>(dataStore)->GetGsRenderData();
        ASSERT_TRUE(renderData);
        EXPECT_FALSE(RENDER_NS::RenderHandleUtil::IsValid(renderData->lrColorTargetHandle.GetHandle()));
    }

    // Then load an SR model: SR activates after the targets were created, the
    // re-sync pass in GsSystem::Update must rebuild them at full resolution.
    srAssets_->AddFile(SR_PLY_KEY, SrAssetKit::MakeSrPly(SR_TEST_NUM_GAUSSIANS));
    srAssets_->AddTextFile(SR_KERNEL_JSON_KEY, SrAssetKit::MakeKernelJson(4, 1, 4, SR_KERNEL_BIN_NAME));
    srAssets_->AddFile(SR_KERNEL_BIN_KEY, SrAssetKit::MakeKernelBin(4, 1, 4));

    auto srEntity = AddGsObject(SR_PLY_URI, true);
    ASSERT_TRUE(CORE_NS::EntityUtil::IsValid(srEntity));
    TickOnce();
    AwaitAsyncGsLoad(srEntity);

    EXPECT_TRUE(AwaitLightweightSrActive(dataStore));
    EXPECT_TRUE(AwaitSrRenderTargets(dataStore));

    const GS::GsRenderData* renderData =
        static_cast<const GS::IRenderDataStoreDefaultGs*>(dataStore)->GetGsRenderData();
    ASSERT_TRUE(renderData);
    EXPECT_TRUE(RENDER_NS::RenderHandleUtil::IsValid(renderData->lrColorTargetHandle.GetHandle()));
    EXPECT_TRUE(RENDER_NS::RenderHandleUtil::IsValid(renderData->attrsTargetHandle.GetHandle()));

    // With lightweight SR active the main gaussian target is created at full
    // resolution (gsScaleFactor skipped): 512x512 instead of 256x256.
    auto& gpuResourceMgr = renderContext->GetDevice().GetGpuResourceManager();
    const auto rt0Desc = gpuResourceMgr.GetImageDescriptor(renderData->gaussianRenderTarget0);
    EXPECT_EQ(rt0Desc.width, 512u);
    EXPECT_EQ(rt0Desc.height, 512u);
}

/**
 * @tc.name: GsSrPlyFormatNegativeTest
 * @tc.desc: Verify a truncated SR PLY is rejected without breaking the load loop
 * @tc.type: FUNC
 */
HWTEST_F(PluginGSSrTest, GsSrPlyFormatNegativeTest, TestSize.Level1)
{
    Init();
    CreateScene();

    // 1) Declared vertex count does not match the binary body size.
    // (No non-zero-normals variant: the parser check for it is diagnostic-only,
    // gs_loading.cpp overwrites isValid at the end of a successful load.)
    srAssets_->AddFile("assets/trunc_sr.ply", SrAssetKit::MakeTruncatedSrPly(SR_TEST_NUM_GAUSSIANS, 500));
    auto truncated = AddGsObject("OhosRawFile://assets/trunc_sr.ply", true);
    ASSERT_TRUE(CORE_NS::EntityUtil::IsValid(truncated));
    TickOnce();

    // isLoaded reporting is deferred until a primitive actually reaches the
    // store (or the readiness deadline): a model whose parse always fails is
    // re-queued on every tick and must never be reported as loaded. Let the
    // retry loop run, then assert the steady state directly; the store checks
    // below are all stable without further ticks.
    for (int i = 0; i < 25; ++i) {
        TickOnce();
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    {
        GS::IGsComponentManager* gsComponentManager = CORE_NS::GetManager<GS::IGsComponentManager>(*ecs);
        ASSERT_TRUE(gsComponentManager);
        const auto data = gsComponentManager->Read(truncated);
        ASSERT_TRUE(data);
        EXPECT_FALSE(data->isLoaded);
        EXPECT_FALSE(data->isPrimitiveValid);
    }

    // The invalid model must not end up in the render data store.
    auto dataStore = GetDataStore();
    ASSERT_TRUE(dataStore);
    const auto primitives = static_cast<const GS::IRenderDataStoreDefaultGs*>(dataStore)->GetGsPrimitives();
    for (const auto& primitive : primitives) {
        EXPECT_NE(primitive.gsPath, "OhosRawFile://assets/trunc_sr.ply");
    }

    // The store must still be usable: SR stays inactive for invalid models.
    EXPECT_FALSE(dataStore->IsLightweightSrActive());
}

} // namespace OHOS::Render3D
