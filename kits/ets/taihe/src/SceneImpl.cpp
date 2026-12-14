/*
 * Copyright (C) 2025 Huawei Device Co., Ltd.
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

#include "SceneImpl.h"

#include "Vec2Impl.h"
#include "CameraImpl.h"
#include "interop_js/arkts_interop_js_api.h"
#include "interop_js/arkts_esvalue.h"
#include "SceneJS.h"
#include "CheckNapiEnv.h"
#include "RenderConfigurationImpl.h"
#include "RenderContextImpl.h"
#include "TaiheErrorUtil.h"
#include "scene_adapter/scene_adapter.h"

#include <cmath>
#include <limits>

#include <meta/api/deferred_callback.h>
#include <meta/interface/intf_task_queue_registry.h>

namespace OHOS::Render3D::KITETS {

SceneImpl::SceneImpl(std::shared_ptr<SceneETS> sceneETS) : sceneETS_(std::move(sceneETS)) {}

SceneImpl::SceneImpl(SCENE_NS::IScene::Ptr scene, std::shared_ptr<OHOS::Render3D::ISceneAdapter> sceneAdapter)
{
    sceneETS_ = std::make_shared<SceneETS>(scene, sceneAdapter);
    if (!sceneETS_) {
        WIDGET_LOGE("ohos_lume loadScene fail");
    }
}

SceneImpl::~SceneImpl()
{
    destroy();
}

bool SceneImpl::renderFrame(::taihe::optional_view<::SceneTH::RenderParameters> params)
{
    if (!sceneETS_) {
        return false;
    }
    SceneETS::RenderParameters renderParams = ExtractRenderParameters(params);
    return sceneETS_->RenderFrame(renderParams);
}

::taihe::future<::taihe::expected<::taihe::array<::SceneResources::RenderTarget>, ::taihe::error>> SceneImpl::snapshot(
    ::taihe::array_view<::SceneNodes::weak::Camera> cameras,
    ::taihe::array_view<::SceneTH::RenderTargetParameters> params)
{
    using result_type = ::taihe::expected<::taihe::array<::SceneResources::RenderTarget>, ::taihe::error>;
    auto [completer, future] = taihe::make_async_pair<result_type>();

#if defined(IS_EMULATOR)
    WIDGET_LOGE("snapshot: offscreen DMA readback is not supported on the emulator");
    completer.complete(taihe::unexpected(taihe::error(
        NapiErrorUtil::ToString(ErrorCode::EMULATOR_CAPABILITY_NOT_SUPPORTED),
        static_cast<int32_t>(ErrorCode::EMULATOR_CAPABILITY_NOT_SUPPORTED))));
    return std::move(future);
#endif

    if (cameras.size() != params.size()) {
        WIDGET_LOGE("snapshot: cameras.size(%zu) != params.size(%zu)", cameras.size(), params.size());
        completer.complete(taihe::unexpected(taihe::error(
            NapiErrorUtil::ToString(ErrorCode::PARAM_MISMATCH), static_cast<int32_t>(ErrorCode::PARAM_MISMATCH))));
        return std::move(future);
    }

    if (cameras.empty() || params.empty()) {
        WIDGET_LOGE("snapshot: cameras or params is empty");
        completer.complete(taihe::unexpected(taihe::error(NapiErrorUtil::ToString(ErrorCode::PARAM_RANGE_EXCEEDED),
            static_cast<int32_t>(ErrorCode::PARAM_RANGE_EXCEEDED))));
        return std::move(future);
    }

    std::vector<SCENE_NS::ICamera::Ptr> nativeCameras;
    for (size_t i = 0; i < cameras.size(); i++) {
        auto cam = cameras[i];
        if (cam.is_error()) {
            continue;
        }
        auto camOptional = static_cast<::SceneResources::weak::SceneResource>(cam)->getImpl();
        if (!camOptional.has_value()) {
            continue;
        }
        auto camImpl = reinterpret_cast<CameraImpl*>(camOptional.value());
        if (!camImpl || !camImpl->getInternalCamera()) {
            continue;
        }
        auto cameraETS = camImpl->getInternalCamera();
        auto nativeCam = cameraETS->GetCamera().lock();
        if (nativeCam) {
            nativeCameras.push_back(nativeCam);
        }
    }

    // Extract sizes from RenderTargetParameters
    std::vector<BASE_NS::Math::UVec2> sizes;
    for (size_t i = 0; i < params.size(); i++) {
        auto sz = params[i].size;
        double x = sz->getX();
        double y = sz->getY();
        if (x <= 0.0 || y <= 0.0) {
            WIDGET_LOGE("snapshot: invalid size [%zu] x=%f y=%f", i, x, y);
            completer.complete(taihe::unexpected(taihe::error(NapiErrorUtil::ToString(ErrorCode::PARAM_RANGE_EXCEEDED),
                static_cast<int32_t>(ErrorCode::PARAM_RANGE_EXCEEDED))));
            return std::move(future);
        }
        sizes.push_back(BASE_NS::Math::UVec2(static_cast<uint32_t>(x), static_cast<uint32_t>(y)));
    }

    // Check for duplicate cameras
    for (size_t i = 0; i < nativeCameras.size(); i++) {
        for (size_t j = i + 1; j < nativeCameras.size(); j++) {
            if (nativeCameras[i].get() == nativeCameras[j].get()) {
                WIDGET_LOGE("snapshot: duplicate camera");
                completer.complete(
                    taihe::unexpected(taihe::error(NapiErrorUtil::ToString(ErrorCode::PARAM_RANGE_EXCEEDED),
                        static_cast<int32_t>(ErrorCode::PARAM_RANGE_EXCEEDED))));
                return std::move(future);
            }
        }
    }

    if (!sceneETS_) {
        WIDGET_LOGE("snapshot: sceneETS_ is null");
        completer.complete(taihe::unexpected(taihe::error(NapiErrorUtil::ToString(ErrorCode::SCENE_DESTROYED),
            static_cast<int32_t>(ErrorCode::SCENE_DESTROYED))));
        return std::move(future);
    }

    auto adapter = std::static_pointer_cast<OHOS::Render3D::SceneAdapter>(*sceneETS_->GetSceneAdapter());
    if (!adapter) {
        std::vector<::SceneResources::RenderTarget> empty;
        completer.complete(result_type(::taihe::array<::SceneResources::RenderTarget>(empty)));
        return std::move(future);
    }

    auto sharedCompleter = std::make_shared<decltype(completer)>(std::move(completer));

    const auto arkTsQ = META_NS::GetTaskQueueRegistry().GetTaskQueue(JS_THREAD_DEP);
    OHOS::Render3D::SnapshotRequest request;
    request.cameras =
        BASE_NS::vector<BASE_NS::shared_ptr<SCENE_NS::ICamera>>(nativeCameras.begin(), nativeCameras.end());
    request.sizes = BASE_NS::vector<BASE_NS::Math::UVec2>(sizes.begin(), sizes.end());
    request.callback = [sharedCompleter, arkTsQ](BASE_NS::vector<BASE_NS::shared_ptr<OffscreenCaptureData>> results,
                           int32_t errCode) mutable {
        auto buildAndComplete = [sharedCompleter, results = BASE_NS::move(results), errCode]() mutable {
            if (errCode != 0) {
                auto code = static_cast<ErrorCode>(errCode);
                sharedCompleter->complete(
                    result_type(::taihe::unexpected(taihe::error(NapiErrorUtil::ToString(code), errCode))));
                return;
            }
            std::vector<::SceneResources::RenderTarget> retVec;
            for (const auto& data : results) {
                if (!data || !data->pixelMap) {
                    continue;
                }
                auto rtETS = std::make_shared<RenderTargetETS>(data);
                retVec.emplace_back(taihe::make_holder<RenderTargetImpl, ::SceneResources::RenderTarget>(rtETS));
            }

            if (retVec.empty()) {
                std::vector<::SceneResources::RenderTarget> empty;
                sharedCompleter->complete(result_type(::taihe::array<::SceneResources::RenderTarget>(empty)));
            } else {
                sharedCompleter->complete(result_type(::taihe::array<::SceneResources::RenderTarget>(retVec)));
            }
        };
        if (arkTsQ) {
            auto resolveOnArkTs = META_NS::ITaskQueueTask::Ptr(new META_NS::QueueTask(BASE_NS::move(buildAndComplete)));
            arkTsQ->AddTask(BASE_NS::move(resolveOnArkTs));
        } else {
            buildAndComplete();
        }
    };

    adapter->RequestSnapshot(std::move(request));
    return std::move(future);
}

::SceneResources::Environment SceneImpl::getEnvironment()
{
    if (!sceneETS_) {
        return ::SceneResources::Environment({nullptr, nullptr});
    }
    InvokeReturn<std::shared_ptr<EnvironmentETS>> environemnt = sceneETS_->GetEnvironment();
    if (environemnt) {
        return taihe::make_holder<EnvironmentImpl, ::SceneResources::Environment>(environemnt.value);
    } else {
        WIDGET_LOGE("getEnvironment error: %s", environemnt.error.c_str());
        return ::SceneResources::Environment({nullptr, nullptr});
    }
}

void SceneImpl::setEnvironment(::SceneResources::weak::Environment env)
{
    if (!sceneETS_ || env.is_error()) {
        return;
    }
    auto envOptional = static_cast<::SceneResources::weak::SceneResource>(env)->getImpl();
    if (!envOptional.has_value()) {
        WIDGET_LOGE("invalid environment in taihe object");
        return;
    }
    auto envImpl = reinterpret_cast<EnvironmentImpl*>(envOptional.value());
    if (envImpl) {
        sceneETS_->SetEnvironment(envImpl->GetEnvETS());
    } else {
        WIDGET_LOGE("Invalid environment in setEnvironment");
    }
}

::taihe::array<::SceneResources::Animation> SceneImpl::getAnimations()
{
    if (!sceneETS_) {
        return {};
    }
    if (animations_) {
        return animations_.value();
    }
    std::vector<std::shared_ptr<AnimationETS>> animationETSlist =
        sceneETS_->GetAnimations();  // use unique_ptr instead in the future

    std::vector<::SceneResources::Animation> result;
    for (const auto& animationETS : animationETSlist) {
        result.emplace_back(AnimationImpl::createAnimationFromETS(animationETS));
    }

    animations_ = taihe::array<::SceneResources::Animation>(result);
    return animations_.value();
}

::SceneTH::RenderContextOrNull getDefaultRenderContext()
{
    if (!OHOS::Render3D::SceneAdapter::IsEngineInitSuccessful()) {
        return ::SceneTH::RenderContextOrNull::make_nValue();
    }
    auto rc = taihe::make_holder<RenderContextImpl, ::SceneTH::RenderContext>();
    return ::SceneTH::RenderContextOrNull::make_rc(rc);
}

::SceneTH::Scene loadScene(::taihe::optional_view<uintptr_t> uri)
{
    std::string uriStr = ExtractUri(uri);
    if (uriStr.empty()) {
        uriStr = "scene://empty";
    }
    auto sceneETS = std::make_shared<SceneETS>();
    SceneETS::SceneLoadParams sceneLoadParams;
    if (!sceneETS->Load(uriStr, sceneLoadParams)) {
        WIDGET_LOGE("loadScene fail");
        // The generated @promise wrapper converts the pending ANI error into a Promise rejection.
        taihe::set_error("Scene creation failed");
        return taihe::make_holder<SceneImpl, ::SceneTH::Scene>(nullptr, nullptr);
    }
    return taihe::make_holder<SceneImpl, ::SceneTH::Scene>(sceneETS);
}

::SceneTH::Scene loadSceneWithLoadParams(uintptr_t uri, ::SceneTH::SceneLoadParams const& params)
{
    double val = 0.0;
    if (params.offset) {
        val = params.offset.value();
    }

    // INT64_MAX is not exactly representable as a double; on IEEE 754 it rounds to 2^63.
    // Keep '>=': 2^63 itself is out of int64_t range. Validate the range before any cast,
    // because converting an out-of-range or non-finite double to int64_t is UB.
    constexpr double kInt64UpperBound = static_cast<double>(std::numeric_limits<int64_t>::max());

    const char *validationError = nullptr;
    if (!std::isfinite(val)) {
        validationError = "offset must be a finite number";
    } else if (val < 0.0) {
        validationError = "offset must not be negative";
    } else if (val >= kInt64UpperBound) {
        validationError = "offset exceeds int64 range";
    } else if (std::floor(val) != val) {
        validationError = "offset must be an integer, got a float";
    }

    if (validationError != nullptr) {
        WIDGET_LOGE("%s", validationError);
        // The generated @promise wrapper converts the pending ANI error into a Promise rejection.
        taihe::set_error(validationError);
        return taihe::make_holder<SceneImpl, ::SceneTH::Scene>(nullptr, nullptr);
    }

    std::string uriStr = ExtractUri(uri);
    if (uriStr.empty()) {
        uriStr = "scene://empty";
    }
    auto sceneETS = std::make_shared<SceneETS>();
    if (!sceneETS->Load(uriStr, ExtractSceneLoadParams(params))) {
        WIDGET_LOGE("loadSceneWithLoadParams fail");
        taihe::set_error("Scene creation failed");
        return taihe::make_holder<SceneImpl, ::SceneTH::Scene>(nullptr, nullptr);
    }
    return taihe::make_holder<SceneImpl, ::SceneTH::Scene>(sceneETS);
}

::SceneNodes::VariousNodes SceneImpl::importNode(::taihe::string_view name, ::SceneNodes::weak::Node node,
    ::SceneNodes::NodeOrNull parent)
{
    if (!sceneETS_ || node.is_error()) {
        WIDGET_LOGE("can't import node, the scene or node is invalid!");
        return SceneNodes::VariousNodes::make_node(taihe::make_holder<NodeImpl, ::SceneNodes::Node>(nullptr));
    }
    auto nodeOptional = static_cast<::SceneResources::weak::SceneResource>(node)->getImpl();
    if (!nodeOptional.has_value()) {
        WIDGET_LOGE("invalid node in taihe object");
        return SceneNodes::VariousNodes::make_node(taihe::make_holder<NodeImpl, ::SceneNodes::Node>(nullptr));
    }
    auto nodeImpl = reinterpret_cast<NodeImpl*>(nodeOptional.value());
    if (!nodeImpl) {
        WIDGET_LOGE("Invalid node in importNode");
        return SceneNodes::VariousNodes::make_node(taihe::make_holder<NodeImpl, ::SceneNodes::Node>(nullptr));
    }
    std::shared_ptr<NodeETS> res{nullptr};
    if (parent.holds_node()) {
        auto parentNodeOptional = static_cast<::SceneResources::weak::SceneResource>(parent.get_node_ref())->getImpl();
        if (!parentNodeOptional.has_value()) {
            WIDGET_LOGE("invalid node in taihe object");
            return SceneNodes::VariousNodes::make_node(taihe::make_holder<NodeImpl, ::SceneNodes::Node>(nullptr));
        }
        auto parentNodeImpl = reinterpret_cast<NodeImpl*>(parentNodeOptional.value());
        if (!parentNodeImpl) {
            WIDGET_LOGE("Invalid parent node in importNode");
            return SceneNodes::VariousNodes::make_node(taihe::make_holder<NodeImpl, ::SceneNodes::Node>(nullptr));
        }
        res = sceneETS_->ImportNode(std::string(name), nodeImpl->GetInternalNode(), parentNodeImpl->GetInternalNode());
    } else {
        res = sceneETS_->ImportNode(std::string(name), nodeImpl->GetInternalNode(), nullptr);
    }
    if (!res) {
        WIDGET_LOGE("ImportNode fail with null value");
        return SceneNodes::VariousNodes::make_node(taihe::make_holder<NodeImpl, ::SceneNodes::Node>(nullptr));
    }
    animations_ = std::nullopt;
    return NodeImpl::MakeVariousNodes(res);
}

::SceneNodes::VariousNodes SceneImpl::importScene(
    ::taihe::string_view name, ::SceneTH::weak::Scene scene, ::SceneNodes::NodeOrNull parent)
{
    if (!sceneETS_ || scene.is_error()) {
        WIDGET_LOGE("can't import scene, the scene or the scene to be imported is invalid!");
        return SceneNodes::VariousNodes::make_node(taihe::make_holder<NodeImpl, ::SceneNodes::Node>(nullptr));
    }
    ::taihe::optional<int64_t> sceneOptional = scene->getImpl();
    if (!sceneOptional.has_value()) {
        WIDGET_LOGE("Invalid scene in importScene");
        return SceneNodes::VariousNodes::make_node(taihe::make_holder<NodeImpl, ::SceneNodes::Node>(nullptr));
    }
    auto sceneImpl = reinterpret_cast<SceneImpl*>(sceneOptional.value());
    std::shared_ptr<NodeETS> res{nullptr};
    if (parent.holds_node()) {
        auto parentNodeOptional = static_cast<::SceneResources::weak::SceneResource>(parent.get_node_ref())->getImpl();
        if (!parentNodeOptional.has_value()) {
            WIDGET_LOGE("invalid node in taihe object");
            return SceneNodes::VariousNodes::make_node(taihe::make_holder<NodeImpl, ::SceneNodes::Node>(nullptr));
        }
        auto parentNodeImpl = reinterpret_cast<NodeImpl*>(parentNodeOptional.value());
        if (!parentNodeImpl) {
            WIDGET_LOGE("Invalid parent node in importNode");
            return SceneNodes::VariousNodes::make_node(taihe::make_holder<NodeImpl, ::SceneNodes::Node>(nullptr));
        }
        res =
            sceneETS_->ImportScene(std::string(name), sceneImpl->getInternalScene(), parentNodeImpl->GetInternalNode());
    } else {
        res = sceneETS_->ImportScene(std::string(name), sceneImpl->getInternalScene(), nullptr);
    }
    if (!res) {
        WIDGET_LOGE("ImportNode fail with null value");
        return SceneNodes::VariousNodes::make_node(taihe::make_holder<NodeImpl, ::SceneNodes::Node>(nullptr));
    }
    animations_ = std::nullopt;
    return NodeImpl::MakeVariousNodes(res);
}

::SceneTH::Scene sceneTransferStaticImpl(uintptr_t input)
{
    WIDGET_LOGI("sceneTransferStaticImpl");
    ani_object esValue = reinterpret_cast<ani_object>(input);
    void* nativePtr = nullptr;
    taihe::env_guard guard;
    if (guard.get_env() == nullptr) {
        WIDGET_LOGE("sceneTransferStaticImpl failed to obtain ani_env");
        return ::SceneTH::Scene({nullptr, nullptr});
    }
    if (!arkts_esvalue_unwrap(guard.get_env(), esValue, &nativePtr) || nativePtr == nullptr) {
        WIDGET_LOGE("unwrap esvalue failed");
        return ::SceneTH::Scene({nullptr, nullptr});
    }
    auto sceneJS = reinterpret_cast<SceneJS*>(nativePtr);
    if (!sceneJS) {
        WIDGET_LOGE("transfer scene failed");
        return ::SceneTH::Scene({nullptr, nullptr});
    }
    SCENE_NS::IScene::Ptr scene = sceneJS->GetNativeObject<SCENE_NS::IScene>();
    std::shared_ptr<OHOS::Render3D::ISceneAdapter> sceneAdapter = sceneJS->scene_;
    return taihe::make_holder<SceneImpl, ::SceneTH::Scene>(scene, sceneAdapter);
}

uintptr_t sceneTransferDynamicImpl(::SceneTH::weak::Scene input)
{
    WIDGET_LOGI("sceneTransferDynamicImpl");
    if (input.is_error()) {
        WIDGET_LOGE("null input scene vtbl_ptr");
        return 0;
    }
    taihe::optional<int64_t> implOp = input->getImpl();
    if (!implOp.has_value()) {
        WIDGET_LOGE("get SceneImpl failed");
        return 0;
    }
    SceneImpl* si = reinterpret_cast<SceneImpl*>(implOp.value());
    if (si == nullptr) {
        WIDGET_LOGE("can't cast to SceneImpl");
        return 0;
    }
    std::shared_ptr<SceneETS> internalScene = si->getInternalScene();
    if (!internalScene) {
        WIDGET_LOGE("get SceneETS failed");
        return 0;
    }
    SCENE_NS::IScene::Ptr nativeObj = internalScene->GetNativeScene();
    if (!nativeObj) {
        WIDGET_LOGE("get IScene failed");
        return 0;
    }
    taihe::env_guard guard;
    if (guard.get_env() == nullptr) {
        WIDGET_LOGE("sceneTransferDynamicImpl failed to obtain ani_env");
        return 0;
    }
    napi_env jsenv;
    if (!arkts_napi_scope_open(guard.get_env(), &jsenv)) {
        WIDGET_LOGE("arkts_napi_scope_open failed");
        return 0;
    }
    if (!CheckNapiEnv(jsenv)) {
        WIDGET_LOGE("CheckNapiEnv failed");
        // An error has occurred, ignoring the function call result.
        arkts_napi_scope_close_n(jsenv, 0, nullptr, nullptr);
        return 0;
    }
    auto sceneJs = CreateFromNativeInstance(jsenv, nativeObj, PtrType::STRONG, {});
    if (!sceneJs) {
        WIDGET_LOGE("CreateFromNativeInstance failed");
        // An error has occurred, ignoring the function call result.
        arkts_napi_scope_close_n(jsenv, 0, nullptr, nullptr);
        return 0;
    }
    napi_value sceneValue = sceneJs.ToNapiValue();
    ani_ref resAny;
    if (!arkts_napi_scope_close_n(jsenv, 1, &sceneValue, &resAny)) {
        WIDGET_LOGE("arkts_napi_scope_close_n failed");
        return 0;
    }
    return reinterpret_cast<uintptr_t>(resAny);
}

int64_t SceneImpl::getSceneNative()
{
    if (!sceneETS_) {
        return 0;
    }
    auto scene = sceneETS_->GetSceneAdapter();
    return static_cast<int64_t>(reinterpret_cast<uintptr_t>(scene));
}

void SceneImpl::destroy()
{
    if (sceneETS_) {
        sceneETS_->Destroy();
        sceneETS_.reset();
    }
    animations_ = std::nullopt;
}

::SceneNodes::NodeOrNull SceneImpl::getRoot()
{
    if (!sceneETS_) {
        return SceneNodes::NodeOrNull::make_nValue();
    }
    auto node = sceneETS_->GetRoot();
    return SceneNodes::NodeOrNull::make_node(taihe::make_holder<NodeImpl, SceneNodes::Node>(node.value));
}

::SceneNodes::VariousNodesOrNull SceneImpl::getNodeByPath(
    ::taihe::string_view path, ::taihe::optional_view<::SceneNodes::NodeType> type)
{
    if (!type || !type->is_valid()) {
        WIDGET_LOGE("scene.getNodeByPath invalid node type");
        // currently ignore the type
    }
    std::shared_ptr<NodeETS> node = nullptr;
    if (sceneETS_) {
        node = sceneETS_->GetNodeByPath(std::string(path));
    }
    return NodeImpl::MakeVariousNodesOrNull(node);
}

::SceneTH::SceneComponent SceneImpl::createComponentSync(::SceneNodes::weak::Node node, ::taihe::string_view name)
{
    if (!sceneETS_ || node.is_error()) {
        taihe::set_error("Invalid parameters given");
        return ::SceneTH::SceneComponent({nullptr, nullptr});
    }
    auto nodeOptional = static_cast<::SceneResources::weak::SceneResource>(node)->getImpl();
    if (!nodeOptional.has_value()) {
        taihe::set_error("invalid node in taihe object");
        return ::SceneTH::SceneComponent({nullptr, nullptr});
    }
    auto nodeImpl = reinterpret_cast<NodeImpl*>(nodeOptional.value());
    if (!nodeImpl) {
        taihe::set_error("Invalid node in createComponent");
        return ::SceneTH::SceneComponent({nullptr, nullptr});
    }
    auto component = sceneETS_->CreateComponent(nodeImpl->GetInternalNode(), std::string(name));
    if (component) {
        return taihe::make_holder<SceneComponentImpl, ::SceneTH::SceneComponent>(component.value);
    } else {
        taihe::set_error(component.error);
        return ::SceneTH::SceneComponent({nullptr, nullptr});
    }
}

::SceneTH::SceneComponentOrNull SceneImpl::getComponent(::SceneNodes::weak::Node node, ::taihe::string_view name)
{
    if (!sceneETS_ || node.is_error()) {
        return ::SceneTH::SceneComponentOrNull::make_nValue();
    }
    if (node.is_error()) {
        return ::SceneTH::SceneComponentOrNull::make_nValue();
    }
    auto nodeOptional = static_cast<::SceneResources::weak::SceneResource>(node)->getImpl();
    if (!nodeOptional.has_value()) {
        WIDGET_LOGE("invalid node in taihe object");
        return ::SceneTH::SceneComponentOrNull::make_nValue();
    }
    auto nodeImpl = reinterpret_cast<NodeImpl*>(nodeOptional.value());
    if (!nodeImpl) {
        WIDGET_LOGE("Invalid node in getComponent");
        return ::SceneTH::SceneComponentOrNull::make_nValue();
    }
    auto component = sceneETS_->GetComponent(nodeImpl->GetInternalNode(), std::string(name));
    if (component) {
        auto holder = taihe::make_holder<SceneComponentImpl, ::SceneTH::SceneComponent>(component.value);
        return ::SceneTH::SceneComponentOrNull::make_sc(holder);
    } else {
        WIDGET_LOGE("getComponent error: %s", component.error.c_str());
        return ::SceneTH::SceneComponentOrNull::make_nValue();
    }
}

::SceneNodes::VariousNodesOrNull SceneImpl::cloneNode(
    ::SceneNodes::weak::Node node, ::SceneNodes::weak::Node parent, ::taihe::string_view name)
{
    WIDGET_LOGI("SceneImpl::cloneNode");
    if (!sceneETS_) {
        return ::SceneNodes::VariousNodesOrNull::make_nValue();
    }

    if (node.is_error()) {
        return ::SceneNodes::VariousNodesOrNull::make_nValue();
    }
    auto nodeOptional = static_cast<::SceneResources::weak::SceneResource>(node)->getImpl();
    if (!nodeOptional.has_value()) {
        WIDGET_LOGE("invalid node in taihe object");
        return ::SceneNodes::VariousNodesOrNull::make_nValue();
    }
    auto nodeImpl = reinterpret_cast<NodeImpl*>(nodeOptional.value());
    if (!nodeImpl) {
        WIDGET_LOGE("Invalid node in cloneNode");
        return ::SceneNodes::VariousNodesOrNull::make_nValue();
    }

    if (parent.is_error()) {
        return ::SceneNodes::VariousNodesOrNull::make_nValue();
    }
    auto parentNodeOptional = static_cast<::SceneResources::weak::SceneResource>(parent)->getImpl();
    if (!parentNodeOptional.has_value()) {
        WIDGET_LOGE("invalid parent in taihe object");
        return ::SceneNodes::VariousNodesOrNull::make_nValue();
    }
    auto parentNodeImpl = reinterpret_cast<NodeImpl*>(parentNodeOptional.value());
    if (!parentNodeImpl) {
        WIDGET_LOGE("Invalid parent in cloneNode");
        return ::SceneNodes::VariousNodesOrNull::make_nValue();
    }

    std::shared_ptr<NodeETS> clone =
        sceneETS_->CloneNode(nodeImpl->GetInternalNode(), parentNodeImpl->GetInternalNode(), std::string(name));
    return NodeImpl::MakeVariousNodesOrNull(clone);
}

::SceneTH::RenderConfiguration SceneImpl::getRenderConfiguration()
{
    if (!sceneETS_) {
        WIDGET_LOGE("getRenderConfiguration error: Empty SceneETS");
        return taihe::make_holder<RenderConfigurationImpl, ::SceneTH::RenderConfiguration>(nullptr);
    }
    InvokeReturn<std::shared_ptr<RenderConfigurationETS>> rcETS = sceneETS_->GetRenderConfiguration();
    if (rcETS) {
        return taihe::make_holder<RenderConfigurationImpl, ::SceneTH::RenderConfiguration>(rcETS.value);
    } else {
        WIDGET_LOGE("getRenderConfiguration error: %s", rcETS.error.c_str());
        return taihe::make_holder<RenderConfigurationImpl, ::SceneTH::RenderConfiguration>(nullptr);
    }
}

::SceneTH::PCFConfig CreatePCFConfig()
{
    std::shared_ptr<PCFConfigETS> pcfConfigETS = PCFConfigETS::Create();
    return taihe::make_holder<PCFConfigImpl, ::SceneTH::PCFConfig>(pcfConfigETS);
}

}  // namespace OHOS::Render3D::KITETS

using namespace OHOS::Render3D::KITETS;
// Since these macros are auto-generate, lint will cause false positive.
// NOLINTBEGIN
TH_EXPORT_CPP_API_getDefaultRenderContext(getDefaultRenderContext);
TH_EXPORT_CPP_API_loadScene(loadScene);
TH_EXPORT_CPP_API_loadSceneWithLoadParams(::loadSceneWithLoadParams);
TH_EXPORT_CPP_API_sceneTransferStaticImpl(sceneTransferStaticImpl);
TH_EXPORT_CPP_API_sceneTransferDynamicImpl(sceneTransferDynamicImpl);
TH_EXPORT_CPP_API_CreatePCFConfig(CreatePCFConfig);
// NOLINTEND