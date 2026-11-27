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

#include "LightETS.h"

#include "SceneETS.h"

namespace OHOS::Render3D {
LightETS::LightETS(const SCENE_NS::ILight::Ptr light, LightType lightType, const std::string &name,
    const std::string &uri, std::weak_ptr<SceneETS> scene)
    : NodeETS(NodeETS::NodeType::LIGHT, interface_pointer_cast<SCENE_NS::INode>(light)), light_(light),
      scene_(std::move(scene)), lightType_(lightType)
{
    SetName(name);
    SetUri(uri);
    SCENE_NS::LightType sceneLightType;
    switch (lightType) {
        case LightETS::LightType::DIRECTIONAL:
            sceneLightType = SCENE_NS::LightType::DIRECTIONAL;
            break;
        case LightETS::LightType::SPOT:
            sceneLightType = SCENE_NS::LightType::SPOT;
            break;
        case LightETS::LightType::POINT:
            sceneLightType = SCENE_NS::LightType::POINT;
            break;
        case LightETS::LightType::RECT:
            sceneLightType = SCENE_NS::LightType::RECT;
            break;
        default:
            sceneLightType = SCENE_NS::LightType::DIRECTIONAL;
            break;
    }
    if (auto light = light_.lock()) {
        light->Type()->SetValue(sceneLightType);
    }
}

LightETS::LightETS(const SCENE_NS::ILight::Ptr light)
    : NodeETS(NodeETS::NodeType::LIGHT, interface_pointer_cast<SCENE_NS::INode>(light)), light_(light)
{
    SCENE_NS::LightType type = light->Type()->GetValue();
    switch (type) {
        case SCENE_NS::LightType::DIRECTIONAL:
            lightType_ = LightType::DIRECTIONAL;
            break;
        case SCENE_NS::LightType::SPOT:
            lightType_ = LightType::SPOT;
            break;
        case SCENE_NS::LightType::POINT:
            lightType_ = LightType::POINT;
            break;
        case SCENE_NS::LightType::RECT:
            lightType_ = LightType::RECT;
            break;
        default:
            lightType_ = LightType::DIRECTIONAL;
            break;
    }
}

LightETS::~LightETS()
{
    light_.reset();
    colorProxy_.reset();
}

LightETS::LightType LightETS::GetLightType()
{
    if (auto light = light_.lock()) {
        return lightType_;
    } else {
        CORE_LOG_E("no light object");
        return lightType_;
    }
}

std::shared_ptr<ColorProxy> LightETS::GetColor()
{
    if (auto light = light_.lock()) {
        if (colorProxy_ == nullptr) {
            colorProxy_ = std::make_shared<ColorProxy>(light->Color());
        }
        return colorProxy_;
    } else {
        CORE_LOG_E("no light object");
        return nullptr;
    }
}

void LightETS::SetColor(const BASE_NS::Color &color)
{
    if (auto light = light_.lock()) {
        if (colorProxy_ == nullptr) {
            colorProxy_ = std::make_shared<ColorProxy>(light->Color());
        }
        colorProxy_->SetValue(color);
    } else {
        CORE_LOG_E("no light object");
    }
}

float LightETS::GetIntensity()
{
    if (auto light = light_.lock()) {
        return light->Intensity()->GetValue();
    } else {
        CORE_LOG_E("no light object");
        return 0.0f;
    }
}

void LightETS::SetIntensity(float intensity)
{
    if (auto light = light_.lock()) {
        light->Intensity()->SetValue(intensity);
    } else {
        CORE_LOG_E("no light object");
    }
}

bool LightETS::GetShadowEnabled()
{
    if (auto light = light_.lock()) {
        return light->ShadowEnabled()->GetValue();
    } else {
        CORE_LOG_E("no light object");
        return false;
    }
}

void LightETS::SetShadowEnabled(bool enabled)
{
    if (auto light = light_.lock()) {
        light->ShadowEnabled()->SetValue(enabled);
    } else {
        CORE_LOG_E("no light object");
    }
}

bool LightETS::GetEnabled()
{
    if (auto light = interface_pointer_cast<SCENE_NS::INode>(light_.lock())) {
        return light->Enabled()->GetValue();
    } else {
        CORE_LOG_E("no light object");
        return false;
    }
}

void LightETS::SetEnabled(bool enable)
{
    auto light = interface_pointer_cast<SCENE_NS::INode>(light_.lock());
    if (!light) {
        CORE_LOG_E("no light object");
        return;   
    }
    if (enable && !light->Enabled()->GetValue()) {
        const auto scene = scene_.lock();
        if (scene && !scene->CanEnableLight()) {
            CORE_LOG_E("Light enable rejected: enabled light count reches the limit (%u)",
                static_cast<unsigned>(SceneETS::MAX_ENABLED_LIGHT_COUNT));
            return;
        }
    }
    light->Enabled()->SetValue(enable);
}

float LightETS::GetInnerAngle()
{
    if (auto light = light_.lock()) {
        return META_NS::GetValue(light->SpotInnerAngle());
    } else {
        CORE_LOG_E("no light object");
        return 0.0f;
    }
}

void LightETS::SetInnerAngle(float innerAngle)
{
    if (auto light = light_.lock()) {
        META_NS::SetValue(light->SpotInnerAngle(), innerAngle);
    } else {
        CORE_LOG_E("no light object");
    }
}

float LightETS::GetOuterAngle()
{
    if (auto light = light_.lock()) {
        return META_NS::GetValue(light->SpotOuterAngle());
    } else {
        CORE_LOG_E("no light object");
        return 0.0f;
    }
}

void LightETS::SetOuterAngle(float outerAngle)
{
    if (auto light = light_.lock()) {
        META_NS::SetValue(light->SpotOuterAngle(), outerAngle);
    } else {
        CORE_LOG_E("no light object");
    }
}

float LightETS::GetRange()
{
    if (auto light = light_.lock()) {
        return META_NS::GetValue(light->Range());
    } else {
        CORE_LOG_E("no light object");
        return 0.0f;
    }
}

void LightETS::SetRange(float range)
{
    if (auto light = light_.lock()) {
        META_NS::SetValue(light->Range(), range);
    } else {
        CORE_LOG_E("no light object");
    }
}

float LightETS::GetWidth()
{
    if (auto light = light_.lock()) {
        return META_NS::GetValue(light->RectWidth());
    } else {
        CORE_LOG_E("no light object");
        return 0.0f;
    }
}

void LightETS::SetWidth(float width)
{
    if (auto light = light_.lock()) {
        META_NS::SetValue(light->RectWidth(), width);
    } else {
        CORE_LOG_E("no light object");
    }
}

float LightETS::GetHeight()
{
    if (auto light = light_.lock()) {
        return META_NS::GetValue(light->RectHeight());
    } else {
        CORE_LOG_E("no light object");
        return 0.0f;
    }
}

void LightETS::SetHeight(float height)
{
    if (auto light = light_.lock()) {
        META_NS::SetValue(light->RectHeight(), height);
    } else {
        CORE_LOG_E("no light object");
    }
}

bool LightETS::GetTwoSided()
{
    if (auto light = light_.lock()) {
        return META_NS::GetValue(light->RectTwoSided());
    } else {
        CORE_LOG_E("no light object");
        return false;
    }
}

void LightETS::SetTwoSided(bool twoSided)
{
    if (auto light = light_.lock()) {
        META_NS::SetValue(light->RectTwoSided(), twoSided);
    } else {
        CORE_LOG_E("no light object");
    }
}
}  // namespace OHOS::Render3D