/*
 * Copyright (c) 2025 Huawei Device Co., Ltd.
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

#include "gsedit_shader_default_actions.h"

#include <plugin_gs/render/intf_render_data_store_gs_edit.h>

#include <base/containers/byte_array.h>
#include <base/math/mathf.h>
#include <base/util/hash.h>
#include <core/log.h>
#include <render/device/intf_shader_manager.h>
#include <render/nodecontext/intf_node_context_descriptor_set_manager.h>
#include <render/nodecontext/intf_node_context_pso_manager.h>
#include <render/nodecontext/intf_pipeline_descriptor_set_binder.h>
#include <render/nodecontext/intf_render_command_list.h>
#include <render/nodecontext/intf_render_node_context_manager.h>

#include "util/gs_utils.h"

using namespace GS;

// executor for box selection
SelectBoxExecutor::SelectBoxExecutor(RENDER_NS::IRenderNodeContextManager* contextMgr)
    : ShaderActionExecutor(contextMgr, {
                                           "gsshaders://computeshader/gsedit/gsedit_select_box.shader",
                                           "gspipelinelayouts://gsedit_generic.shaderpl",
                                           false,  // does not modify splat buffer
                                           true,   // is a select action
                                           false,  // requires selection clear
                                       })
{}

void SelectBoxExecutor::PrepareCustomPushConstantData(const GsEditAction& action, GsEditPushConstantData& pcData)
{
    const auto* boxParams = static_cast<GS_EDIT_PARAMS::SelectBox*>(action.params.get());
    if (boxParams) {
        pcData.data[0u] = BitCast<uint32_t>(boxParams->min.x);
        pcData.data[1u] = BitCast<uint32_t>(boxParams->min.y);
        pcData.data[2u] = BitCast<uint32_t>(boxParams->max.x);
        pcData.data[3u] = BitCast<uint32_t>(boxParams->max.y);
    } else {
        CORE_LOG_E("SelectBoxExecutor: Failed to get SelectBox params!");
    }
}

// executor for remove selected
RemoveSelectedExecutor::RemoveSelectedExecutor(RENDER_NS::IRenderNodeContextManager* contextMgr)
    : ShaderActionExecutor(contextMgr, {
                                           "gsshaders://computeshader/gsedit/gsedit_remove_selection.shader",
                                           "gspipelinelayouts://gsedit_generic.shaderpl",
                                           true,   // modifies splat buffer data
                                           false,  // is not a select action
                                           false,  // does not require selection clear
                                       })
{}

void RemoveSelectedExecutor::PrepareCustomBindings(RENDER_NS::IDescriptorSetBinder& set0Binder,
    const GsEditAction& action, GsEditPushConstantData& pcData, const ActionExecutionContext& context)
{
    (void)action;
    set0Binder.BindBuffer(5u, context.gsOrigIdBuffer.GetHandle(), 0);
    // compaction index and half capacity, see gsedit_remove_selection.comp
    pcData.data[0] = context.compactionIdx;
    pcData.data[1] = context.gsOrigIdBufferCapacity;
}

// executor for selection inverse
InvertSelectionExecutor::InvertSelectionExecutor(RENDER_NS::IRenderNodeContextManager* contextMgr)
    : ShaderActionExecutor(contextMgr, {
                                           "gsshaders://computeshader/gsedit/gsedit_select_invert.shader",
                                           "gspipelinelayouts://gsedit_generic.shaderpl",
                                           false,  // does not modify the splat buffer
                                           true,   // is a select action
                                           false   // does not require selection clear
                                       })
{}

// executor for transform selected
TransformSelectedExecutor::TransformSelectedExecutor(RENDER_NS::IRenderNodeContextManager* contextMgr)
    : ShaderActionExecutor(contextMgr, {
                                           "gsshaders://computeshader/gsedit/gsedit_transform_selection.shader",
                                           "gspipelinelayouts://gsedit_generic.shaderpl",
                                           true,   // modifies splat buffer data
                                           false,  // is not a select action
                                           false,  // does not require selection clear
                                       })
{}

void TransformSelectedExecutor::PrepareCustomPushConstantData(
    const GsEditAction& action, GsEditPushConstantData& pcData)
{
    const auto* tParams = static_cast<GS_EDIT_PARAMS::Transform*>(action.params.get());
    if (tParams) {
        for (size_t ii = 0; ii < 16u; ii++) {
            pcData.data[ii] = BitCast<uint32_t>(tParams->transform.data[ii]);
        }
    } else {
        CORE_LOG_E("TransformSelectedExecutor: Failed to get Transform params!");
    }
}

// executor for coloring the selected splats
ColorSelectedExecutor::ColorSelectedExecutor(RENDER_NS::IRenderNodeContextManager* contextMgr)
    : ShaderActionExecutor(contextMgr, {
                                           "gsshaders://computeshader/gsedit/gsedit_color_selection.shader",
                                           "gspipelinelayouts://gsedit_generic.shaderpl",
                                           true,   // modifies splat buffer data
                                           false,  // is not a select action
                                           false,  // does not require selection clear
                                       })
{}

void ColorSelectedExecutor::PrepareCustomPushConstantData(const GsEditAction& action, GsEditPushConstantData& pcData)
{
    const auto* cParams = static_cast<GS_EDIT_PARAMS::ColorSelection*>(action.params.get());
    if (cParams) {
        pcData.data[0u] = BitCast<uint32_t>(cParams->color.x);
        pcData.data[1u] = BitCast<uint32_t>(cParams->color.y);
        pcData.data[2u] = BitCast<uint32_t>(cParams->color.z);
        pcData.data[3u] = BitCast<uint32_t>(cParams->color.w);
        pcData.data[4u] = cParams->colorMode;
    } else {
        CORE_LOG_E("ColorSelectedExecutor: Failed to get Transform params!");
    }
}

ClearSelectedExecutor::ClearSelectedExecutor(RENDER_NS::IRenderNodeContextManager* contextMgr)
    : ShaderActionExecutor(contextMgr, {
                                           "gsshaders://computeshader/gsedit/gsedit_clear_selection.shader",
                                           "gspipelinelayouts://gsedit_generic.shaderpl",
                                           false,  // does not modify the splat buffer
                                           true,   // is a select action
                                           true    // requires selection clear
                                       })
{}

void ClearSelectedExecutor::Execute(
    RENDER_NS::IRenderCommandList& cmdList, const GsEditAction& action, const ActionExecutionContext& context)
{}

Select3DBoxExecutor::Select3DBoxExecutor(RENDER_NS::IRenderNodeContextManager* contextMgr)
    : ShaderActionExecutor(contextMgr, {
                                           "gsshaders://computeshader/gsedit/gsedit_select_3d_box.shader",
                                           "gspipelinelayouts://gsedit_generic.shaderpl",
                                           false,  // does not modify splat buffer
                                           true,   // is a select action
                                           false,  // requires selection clear
                                       })
{}

void Select3DBoxExecutor::PrepareCustomPushConstantData(const GsEditAction& action, GsEditPushConstantData& pcData)
{
    const auto* cParams = static_cast<GS_EDIT_PARAMS::Select3DBox*>(action.params.get());
    if (cParams) {
        pcData.data[0u] = BitCast<uint32_t>(cParams->min.x);
        pcData.data[1u] = BitCast<uint32_t>(cParams->min.y);
        pcData.data[2u] = BitCast<uint32_t>(cParams->min.z);
        pcData.data[3u] = BitCast<uint32_t>(cParams->max.x);
        pcData.data[4u] = BitCast<uint32_t>(cParams->max.y);
        pcData.data[5u] = BitCast<uint32_t>(cParams->max.z);
    } else {
        CORE_LOG_E("Select3DBoxExecutor: Failed to get Transform params!");
    }
}

// The apply pass (marks the live slots); the clear and build passes use the
// executor's own shaders, see SelectByIndexExecutor::Execute.
SelectByIndexExecutor::SelectByIndexExecutor(RENDER_NS::IRenderNodeContextManager* contextMgr)
    : ShaderActionExecutor(contextMgr, {
                                           "gsshaders://computeshader/gsedit/gsedit_select_index.shader",
                                           "gspipelinelayouts://gsedit_generic.shaderpl",
                                           false,  // does not modify the splat buffer
                                           true,   // is a select action
                                           false   // requires selection clear
                                       })
{}

SelectByMaskExecutor::SelectByMaskExecutor(RENDER_NS::IRenderNodeContextManager* contextMgr)
    : ShaderActionExecutor(contextMgr, {
                                           "gsshaders://computeshader/gsedit/gsedit_select_mask.shader",
                                           "gspipelinelayouts://gsedit_mask_selection.shaderpl",
                                           false,  // does not modify the splat buffer
                                           true,   // is a select action
                                           false   // requires selection clear
                                       })
{}

void SelectByMaskExecutor::Execute(
    RENDER_NS::IRenderCommandList& cmdList, const GsEditAction& action, const ActionExecutionContext& context)
{
    if (!set0Binder_) {
        CORE_LOG_E("SelectByMaskExecutor::Execute: Descriptor set binder not created!");
        return;
    }

    const PsoData psoData = GetPsoData(0xFFFFffff);
    cmdList.BindPipeline(psoData.psoHandle);

    // push constant data
    GsEditPushConstantData pcData{};
    pcData.editCommon.bufferFlipIndex = context.bufferPingPong ? 1u : 0u;
    pcData.editCommon.editPassIndex = context.modifyingPassIdx;
    pcData.editCommon.actionIndex = context.actionIndex;

    PrepareCustomPushConstantData(action, pcData);

    set0Binder_->BindBuffer(0u, context.immutableSplatData.GetHandle(), 0);
    set0Binder_->BindBuffer(1u, context.gsEditSplatData0.GetHandle(), 0);
    set0Binder_->BindBuffer(2u, context.gsEditSplatData1.GetHandle(), 0);
    set0Binder_->BindBuffer(3u, context.gsSelectionIndexBuffer.GetHandle(), 0);
    set0Binder_->BindBuffer(4u, context.indirectDispatchBuffer.GetHandle(), 0);
    set0Binder_->BindBuffer(5u, context.perActionDataBuffer.GetHandle(), 0);
    set0Binder_->BindBuffer(6u, context.cameraUniformBuffer.GetHandle(), 0);
    set0Binder_->BindBuffer(7u, context.gsDynamicDataBuffer.GetHandle(), 0);

    auto& gpuResourceMgr = contextMgr_->GetGpuResourceManager();

    const auto cParams = static_pointer_cast<GS_EDIT_PARAMS::SelectByMask>(action.params);
    if (!cParams) {
        CORE_LOG_E("SelectByMaskExecutor::Execute: parms is null!");
        return;
    }

    auto sampler = gpuResourceMgr.GetSamplerHandle("CORE_DEFAULT_SAMPLER_LINEAR_CLAMP");

    set0Binder_->BindImage(8u, cParams->image.GetHandle(), sampler);

    const auto& set0Handle = set0Binder_->GetDescriptorSetHandle();
    cmdList.UpdateDescriptorSet(set0Handle, set0Binder_->GetDescriptorSetLayoutBindingResources());
    cmdList.BindDescriptorSet(0, set0Handle);

    BASE_NS::ByteArray pushConstantData(GS_EDIT_PUSH_CONSTANT_MAX_SIZE);
    BASE_NS::CloneData(
        &pushConstantData.GetData()[0], GS_EDIT_PUSH_CONSTANT_MAX_SIZE, &pcData, GS_EDIT_PUSH_CONSTANT_MAX_SIZE);

    cmdList.PushConstant(psoData.pushConstant, &pushConstantData.GetData()[0]);

    cmdList.DispatchIndirect(context.indirectDispatchBuffer.GetHandle(), 0);
}

// FloaterRemoval no-op executor: actual removal is handled by RenderNodeGsFloaterV21.
FloaterRemovalExecutor::FloaterRemovalExecutor(RENDER_NS::IRenderNodeContextManager* contextMgr)
    : IActionExecutor()
{
    (void)contextMgr;
}

void FloaterRemovalExecutor::Execute(
    RENDER_NS::IRenderCommandList& cmdList, const GsEditAction& action, const ActionExecutionContext& context)
{
    (void)cmdList;
    (void)action;
    (void)context;
}

void FloaterRemovalExecutor::CalculateDescriptorCounts(
    RENDER_NS::IRenderNodeContextManager& contextMgr, RENDER_NS::DescriptorCounts& dc)
{
    (void)contextMgr;
    (void)dc;
}

void FloaterRemovalExecutor::CreateDescriptorSets(RENDER_NS::IRenderNodeContextManager& contextMgr)
{
    (void)contextMgr;
}

void FloaterRemovalExecutor::PreparePushConstantData(const GsEditAction& action, GsEditPushConstantData& pcData)
{
    (void)action;
    (void)pcData;
}

namespace {
inline void GetDescriptorCountsFromLayout(const RENDER_NS::PipelineLayout& pl, const uint32_t setIdx,
    const uint32_t setCount, RENDER_NS::DescriptorCounts& descriptorCounts)
{
    const auto& bindings = pl.descriptorSetLayouts[setIdx].bindings;
    descriptorCounts.counts.reserve(descriptorCounts.counts.size() + bindings.size());
    for (const auto& bindingRef : bindings) {
        descriptorCounts.counts.emplace_back(
            RENDER_NS::DescriptorCounts::TypedCount {
                bindingRef.descriptorType, bindingRef.descriptorCount * setCount });
    }
}

// Barriers between the sub-dispatches of the multi-pass gsedit executors,
// same pattern as the inter-action barriers in GsEditor::ExecuteStack.
constexpr RENDER_NS::GeneralBarrier FUSED_COMPUTE_WRITE{
    RENDER_NS::AccessFlagBits::CORE_ACCESS_SHADER_WRITE_BIT,
    RENDER_NS::PipelineStageFlagBits::CORE_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
};
constexpr RENDER_NS::GeneralBarrier FUSED_COMPUTE_READ_WRITE{
    RENDER_NS::AccessFlagBits::CORE_ACCESS_SHADER_READ_BIT | RENDER_NS::AccessFlagBits::CORE_ACCESS_SHADER_WRITE_BIT,
    RENDER_NS::PipelineStageFlagBits::CORE_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
};

// Push constant of gsedit_floater_prep.comp / gsedit_floater_build_mask.comp.
struct FloaterPrepPushData {
    uint32_t numInitialSplats;  // > 0 on the first modifying pass, else 0
    uint32_t maxNumSplats;      // immutable splat count
    uint32_t pad0;
    uint32_t pad1;
};
struct FloaterBuildPushData {
    uint32_t listCount;      // frozen index list length
    uint32_t maxNumSplats;   // immutable splat count
    uint32_t pad0;
    uint32_t pad1;
};
static_assert(sizeof(FloaterPrepPushData) == 16u);
static_assert(sizeof(FloaterBuildPushData) == 16u);
}  // namespace

FloaterRemovalRemoveExecutor::FloaterRemovalRemoveExecutor(RENDER_NS::IRenderNodeContextManager* contextMgr)
    : contextMgr_(contextMgr)
{}

FloaterRemovalRemoveExecutor::~FloaterRemovalRemoveExecutor()
{
    removeMaskBuffer_ = {};
}

FloaterRemovalRemoveExecutor::PsoData& FloaterRemovalRemoveExecutor::ResolvePso(Pass& pass)
{
    if (pass.psoResolved) {
        return pass.pso;
    }
    const auto& shaderMgr = contextMgr_->GetShaderManager();
    constexpr size_t maxSpecializationFlagCount { 4u };
    uint32_t specializationFlags[maxSpecializationFlagCount] = {};
    const auto& sscv = shaderMgr.GetReflectionSpecialization(pass.shader);
    const size_t maxSpecializations = BASE_NS::Math::min(maxSpecializationFlagCount, sscv.constants.size());
    for (size_t idx = 0; idx < maxSpecializations; ++idx) {
        const auto& ref = sscv.constants[idx];
        const uint32_t constantId = ref.offset / sizeof(uint32_t);
        if (ref.id == 0u && constantId < maxSpecializationFlagCount) {
            specializationFlags[constantId] = 0xFFFFffff;
        }
    }
    const RENDER_NS::ShaderSpecializationConstantDataView spec{
        { sscv.constants.data(), maxSpecializations }, { specializationFlags, maxSpecializations }};
    pass.pso.psoHandle = contextMgr_->GetPsoManager().GetComputePsoHandle(pass.shader, pass.pipelineLayout, spec);
    pass.pso.pushConstant = pass.pipelineLayout.pushConstant;
    pass.psoResolved = true;
    return pass.pso;
}

void FloaterRemovalRemoveExecutor::CalculateDescriptorCounts(
    RENDER_NS::IRenderNodeContextManager& contextMgr, RENDER_NS::DescriptorCounts& dc)
{
    auto& shaderMgr = contextMgr.GetShaderManager();

    // Dedicated floater-removal shaders; no gsedit select/remove/indirect
    // shader is reused, so none of their selection semantics can leak in.
    // prep + build share the two-storage-buffer floater layout (16B push),
    // compact uses the generic one (128B push).
    prepPass_.shader = shaderMgr.GetShaderHandle("gsshaders://computeshader/gsedit/gsedit_floater_prep.shader");
    prepPass_.pipelineLayout = shaderMgr.GetPipelineLayout(
        shaderMgr.GetPipelineLayoutHandle("gspipelinelayouts://gsedit_floater.shaderpl"));
    GetDescriptorCountsFromLayout(prepPass_.pipelineLayout, 0u, 1u, dc);

    buildPass_.shader = shaderMgr.GetShaderHandle("gsshaders://computeshader/gsedit/gsedit_floater_build_mask.shader");
    buildPass_.pipelineLayout = shaderMgr.GetPipelineLayout(
        shaderMgr.GetPipelineLayoutHandle("gspipelinelayouts://gsedit_floater.shaderpl"));
    // one set per floater removal op of a replay, see buildBinders_
    GetDescriptorCountsFromLayout(buildPass_.pipelineLayout, 0u, GSEDIT_MAX_PER_OP_SET_COUNT, dc);

    compactPass_.shader = shaderMgr.GetShaderHandle("gsshaders://computeshader/gsedit/gsedit_floater_compact.shader");
    compactPass_.pipelineLayout =
        shaderMgr.GetPipelineLayout(shaderMgr.GetPipelineLayoutHandle("gspipelinelayouts://gsedit_generic.shaderpl"));
    GetDescriptorCountsFromLayout(compactPass_.pipelineLayout, 0u, 1u, dc);

}

void FloaterRemovalRemoveExecutor::CreateDescriptorSets(RENDER_NS::IRenderNodeContextManager& contextMgr)
{
    auto& descriptorSetMgr = contextMgr.GetDescriptorSetManager();
    const auto createBinder = [&descriptorSetMgr](const Pass& pass) {
        const RENDER_NS::RenderHandle setDescHandle = descriptorSetMgr.CreateDescriptorSet(0u, pass.pipelineLayout);
        return descriptorSetMgr.CreateDescriptorSetBinder(
            setDescHandle, pass.pipelineLayout.descriptorSetLayouts[0u].bindings);
    };
    prepBinder_ = createBinder(prepPass_);
    compactBinder_ = createBinder(compactPass_);
    buildBinders_.clear();
    buildBinders_.reserve(GSEDIT_MAX_PER_OP_SET_COUNT);
    for (uint32_t idx = 0u; idx < GSEDIT_MAX_PER_OP_SET_COUNT; ++idx) {
        buildBinders_.emplace_back(createBinder(buildPass_));
    }
}

bool FloaterRemovalRemoveExecutor::EnsureRemoveMaskBuffer(
    const ActionExecutionContext& context, uint32_t numSplats)
{
    (void)context;
    auto& gpuResourceMgr = contextMgr_->GetGpuResourceManager();
    const uint32_t maskBytes = (numSplats + 1u) * sizeof(uint32_t);
    if (removeMaskBuffer_) {
        const uint32_t currentBytes = gpuResourceMgr.GetBufferDescriptor(removeMaskBuffer_.GetHandle()).byteSize;
        if (currentBytes >= maskBytes) {
            return true;
        }
        // Model with more splats was loaded: recreate. The prep pass clears
        // the full range every replay, so stale bits cannot leak either way.
        removeMaskBuffer_ = {};
    }
    // Zero-initialized: the prep pass re-clears the full range before every
    // build, this only covers the very first replay.
    BASE_NS::vector<uint8_t> zeros(maskBytes, 0u);
    RENDER_NS::GpuBufferDesc desc;
    // TRANSFER_DST is required: the creation-time initial-data upload is a
    // deferred vkCmdCopyBuffer into this buffer (VVL: VUID-vkCmdCopyBuffer-dstBuffer-00120).
    desc.usageFlags = RENDER_NS::BufferUsageFlagBits::CORE_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                      RENDER_NS::BufferUsageFlagBits::CORE_BUFFER_USAGE_TRANSFER_DST_BIT;
    desc.memoryPropertyFlags = RENDER_NS::MemoryPropertyFlagBits::CORE_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    desc.engineCreationFlags = RENDER_NS::EngineBufferCreationFlagBits::CORE_ENGINE_BUFFER_CREATION_DYNAMIC_BARRIERS;
    desc.byteSize = maskBytes;
    removeMaskBuffer_ = gpuResourceMgr.Create(
        BASE_NS::string("GsEditFloaterRemoveMask_") + BASE_NS::to_string(removeMaskGeneration_++), desc, zeros);
    if (!removeMaskBuffer_) {
        CORE_LOG_E("FloaterRemovalRemoveExecutor: failed to create the private remove mask buffer");
        return false;
    }
    return true;
}

void FloaterRemovalRemoveExecutor::Execute(
    RENDER_NS::IRenderCommandList& cmdList, const GsEditAction& action, const ActionExecutionContext& context)
{
    if (!contextMgr_ || !prepBinder_ || !compactBinder_ || buildBinders_.empty()) {
        CORE_LOG_E("FloaterRemovalRemoveExecutor::Execute: Descriptor set binders not created!");
        return;
    }
    // static_pointer_cast lives in the global namespace in LumeBase, NOT in
    // BASE_NS (shared_ptr.h defines it after BASE_END_NAMESPACE()).
    const auto params = static_pointer_cast<GS_EDIT_PARAMS::FloaterRemovalRemove>(action.params);
    if (!params || !params->indices) {
        CORE_LOG_E("FloaterRemovalRemoveExecutor::Execute: params is null!");
        return;
    }

    const uint32_t numSplats =
        context.renderData ? static_cast<uint32_t>(context.renderData->gaussianPositions.size()) : 0u;
    if (numSplats == 0u) {
        CORE_LOG_E("FloaterRemovalRemoveExecutor::Execute: no splats in the edit context!");
        return;
    }
    // the frozen list holds absolute indices: they are resolved against the
    // current slot order through the original-index buffer
    if (!context.gsOrigIdBuffer || context.gsOrigIdBufferCapacity == 0u) {
        CORE_LOG_E("FloaterRemovalRemoveExecutor::Execute: original index buffer missing!");
        return;
    }
    if (!EnsureRemoveMaskBuffer(context, numSplats)) {
        return;
    }

    const RENDER_NS::RenderHandle indirectHandle = context.indirectDispatchBuffer.GetHandle();
    const RENDER_NS::RenderHandle maskHandle = removeMaskBuffer_.GetHandle();

    // Pass 1: dedicated prep shader -- clears the PRIVATE remove mask over
    // its full range (so stale bits from undone runs cannot leak) and turns
    // the indirect counter into a consuming pass (prevCounter = live count,
    // counter = 0). It never touches the shared selection buffer.
    {
        const PsoData& pso = ResolvePso(prepPass_);
        cmdList.BindPipeline(pso.psoHandle);
        prepBinder_->BindBuffer(0u, indirectHandle, 0);
        prepBinder_->BindBuffer(1u, maskHandle, 0);
        const auto& setHandle = prepBinder_->GetDescriptorSetHandle();
        cmdList.UpdateDescriptorSet(setHandle, prepBinder_->GetDescriptorSetLayoutBindingResources());
        cmdList.BindDescriptorSet(0, setHandle);
        const FloaterPrepPushData prepPc {
            context.modifyingPassIdx == 0u ? numSplats : 0u, numSplats, 0u, 0u };
        cmdList.PushConstant(pso.pushConstant, reinterpret_cast<const uint8_t*>(&prepPc));
        cmdList.Dispatch((numSplats + 1u + GS_EDIT_WORKGROUP_SIZE - 1u) / GS_EDIT_WORKGROUP_SIZE, 1u, 1u);
    }
    cmdList.CustomMemoryBarrier(FUSED_COMPUTE_WRITE, FUSED_COMPUTE_READ_WRITE);
    cmdList.AddCustomBarrierPoint();

    // Pass 2: build the private remove mask from the frozen index list
    // ([0] = count, [1..count] = ABSOLUTE splat indices). Every op binds its
    // own list, so it also uses its own descriptor set.
    if (params->count > 0u) {
        if (context.repeatIdx >= buildBinders_.size()) {
            // Beyond GSEDIT_MAX_PER_OP_SET_COUNT ops in one replay. Skipping the mask
            // build keeps every other op correct; this one removes nothing.
            CORE_LOG_ONCE_E("gsedit_floater_remove_build_set_overflow",
                "FloaterRemovalRemoveExecutor::Execute: more than %u floater removal ops in one replay, the "
                "removal of op %u is skipped",
                static_cast<uint32_t>(buildBinders_.size()), context.repeatIdx);
        } else {
            auto& buildBinder = *buildBinders_[context.repeatIdx];
            const PsoData& pso = ResolvePso(buildPass_);
            cmdList.BindPipeline(pso.psoHandle);
            buildBinder.BindBuffer(0u, maskHandle, 0);
            buildBinder.BindBuffer(1u, params->indices.GetHandle(), 0);
            const auto& setHandle = buildBinder.GetDescriptorSetHandle();
            cmdList.UpdateDescriptorSet(setHandle, buildBinder.GetDescriptorSetLayoutBindingResources());
            cmdList.BindDescriptorSet(0, setHandle);
            const FloaterBuildPushData buildPc { params->count, numSplats, 0u, 0u };
            cmdList.PushConstant(pso.pushConstant, reinterpret_cast<const uint8_t*>(&buildPc));
            cmdList.Dispatch((params->count + GS_EDIT_WORKGROUP_SIZE - 1u) / GS_EDIT_WORKGROUP_SIZE, 1u, 1u);
            cmdList.CustomMemoryBarrier(FUSED_COMPUTE_WRITE, FUSED_COMPUTE_READ_WRITE);
            cmdList.AddCustomBarrierPoint();
        }
    }

    // Pass 3: dedicated compaction shader -- drops splats flagged in the
    // private mask and counts survivors. The mask is NOT consumed here (the
    // prep pass clears it before the next build) and the shared selection
    // buffer is neither read nor written, so a preceding selectByMask or
    // selectByRect survives this op.
    {
        const PsoData& pso = ResolvePso(compactPass_);
        cmdList.BindPipeline(pso.psoHandle);
        compactBinder_->BindBuffer(0u, context.immutableSplatData.GetHandle(), 0);
        compactBinder_->BindBuffer(1u, context.gsEditSplatData0.GetHandle(), 0);
        compactBinder_->BindBuffer(2u, context.gsEditSplatData1.GetHandle(), 0);
        compactBinder_->BindBuffer(3u, maskHandle, 0);
        compactBinder_->BindBuffer(4u, indirectHandle, 0);
        // binding 5 is the per-action camera data in the generic layout; the
        // compaction does not use it and takes the original-index buffer
        compactBinder_->BindBuffer(5u, context.gsOrigIdBuffer.GetHandle(), 0);
        compactBinder_->BindBuffer(6u, context.cameraUniformBuffer.GetHandle(), 0);
        compactBinder_->BindBuffer(7u, context.gsDynamicDataBuffer.GetHandle(), 0);
        const auto& setHandle = compactBinder_->GetDescriptorSetHandle();
        cmdList.UpdateDescriptorSet(setHandle, compactBinder_->GetDescriptorSetLayoutBindingResources());
        cmdList.BindDescriptorSet(0, setHandle);

        GsEditPushConstantData pcData {};
        pcData.editCommon.bufferFlipIndex = context.bufferPingPong ? 1u : 0u;
        pcData.editCommon.editPassIndex = context.modifyingPassIdx;
        pcData.editCommon.actionIndex = context.actionIndex;
        // compaction index and half capacity, see gsedit_floater_compact.comp
        pcData.data[0] = context.compactionIdx;
        pcData.data[1] = context.gsOrigIdBufferCapacity;

        BASE_NS::ByteArray pushConstantData(GS_EDIT_PUSH_CONSTANT_MAX_SIZE);
        BASE_NS::CloneData(
            &pushConstantData.GetData()[0], GS_EDIT_PUSH_CONSTANT_MAX_SIZE, &pcData, GS_EDIT_PUSH_CONSTANT_MAX_SIZE);
        cmdList.PushConstant(pso.pushConstant, &pushConstantData.GetData()[0]);

        cmdList.DispatchIndirect(context.indirectDispatchBuffer.GetHandle(), 0);
    }
}

void FloaterRemovalRemoveExecutor::PreparePushConstantData(const GsEditAction& action, GsEditPushConstantData& pcData)
{
    (void)action;
    (void)pcData;
}

// trailing return type: the base class PsoData is in scope only after the
// member name
auto SelectByIndexExecutor::ResolvePso(Pass& pass) -> PsoData&
{
    if (pass.psoResolved) {
        return pass.pso;
    }
    const auto& shaderMgr = contextMgr_->GetShaderManager();
    constexpr size_t maxSpecializationFlagCount { 4u };
    uint32_t specializationFlags[maxSpecializationFlagCount] = {};
    const auto& sscv = shaderMgr.GetReflectionSpecialization(pass.shader);
    const size_t maxSpecializations = BASE_NS::Math::min(maxSpecializationFlagCount, sscv.constants.size());
    for (size_t idx = 0; idx < maxSpecializations; ++idx) {
        const auto& ref = sscv.constants[idx];
        const uint32_t constantId = ref.offset / sizeof(uint32_t);
        if (ref.id == 0u && constantId < maxSpecializationFlagCount) {
            specializationFlags[constantId] = 0xFFFFffff;
        }
    }
    const RENDER_NS::ShaderSpecializationConstantDataView spec{
        { sscv.constants.data(), maxSpecializations }, { specializationFlags, maxSpecializations }};
    pass.pso.psoHandle = contextMgr_->GetPsoManager().GetComputePsoHandle(pass.shader, pass.pipelineLayout, spec);
    pass.pso.pushConstant = pass.pipelineLayout.pushConstant;
    pass.psoResolved = true;
    return pass.pso;
}

void SelectByIndexExecutor::CalculateDescriptorCounts(
    RENDER_NS::IRenderNodeContextManager& contextMgr, RENDER_NS::DescriptorCounts& dc)
{
    // the apply pass: base class shader and layout (generic)
    ShaderActionExecutor::CalculateDescriptorCounts(contextMgr, dc);

    auto& shaderMgr = contextMgr.GetShaderManager();

    clearPass_.shader = shaderMgr.GetShaderHandle("gsshaders://computeshader/gsedit/gsedit_select_index_clear.shader");
    clearPass_.pipelineLayout = shaderMgr.GetPipelineLayout(
        shaderMgr.GetPipelineLayoutHandle("gspipelinelayouts://gsedit_clear_selection.shaderpl"));
    GetDescriptorCountsFromLayout(clearPass_.pipelineLayout, 0u, 1u, dc);

    buildPass_.shader = shaderMgr.GetShaderHandle("gsshaders://computeshader/gsedit/gsedit_select_index_build.shader");
    buildPass_.pipelineLayout = shaderMgr.GetPipelineLayout(
        shaderMgr.GetPipelineLayoutHandle("gspipelinelayouts://gsedit_index_selection.shaderpl"));
    // one set per select by index action, see buildBinders_
    GetDescriptorCountsFromLayout(buildPass_.pipelineLayout, 0u, GSEDIT_MAX_PER_OP_SET_COUNT, dc);
}

void SelectByIndexExecutor::CreateDescriptorSets(RENDER_NS::IRenderNodeContextManager& contextMgr)
{
    // the apply pass binder (set0Binder_)
    ShaderActionExecutor::CreateDescriptorSets(contextMgr);

    auto& descriptorSetMgr = contextMgr.GetDescriptorSetManager();
    const auto createBinder = [&descriptorSetMgr](const Pass& pass) {
        const RENDER_NS::RenderHandle setDescHandle = descriptorSetMgr.CreateDescriptorSet(0u, pass.pipelineLayout);
        return descriptorSetMgr.CreateDescriptorSetBinder(
            setDescHandle, pass.pipelineLayout.descriptorSetLayouts[0u].bindings);
    };
    clearPass_.binder = createBinder(clearPass_);
    buildBinders_.clear();
    buildBinders_.reserve(GSEDIT_MAX_PER_OP_SET_COUNT);
    for (uint32_t idx = 0u; idx < GSEDIT_MAX_PER_OP_SET_COUNT; ++idx) {
        buildBinders_.emplace_back(createBinder(buildPass_));
    }
}

bool SelectByIndexExecutor::EnsureMaskBuffer(uint32_t numSplats)
{
    auto& gpuResourceMgr = contextMgr_->GetGpuResourceManager();
    const uint32_t maskBytes = numSplats * sizeof(uint32_t);
    if (maskBuffer_) {
        const uint32_t currentBytes = gpuResourceMgr.GetBufferDescriptor(maskBuffer_.GetHandle()).byteSize;
        if (currentBytes >= maskBytes) {
            return true;
        }
        // Model with more splats was loaded: recreate. The clear pass resets
        // the full range before every build, so stale bits cannot leak either
        // way.
        maskBuffer_ = {};
    }
    BASE_NS::vector<uint8_t> zeros(maskBytes, 0u);
    RENDER_NS::GpuBufferDesc desc;
    // TRANSFER_DST is required: the creation-time initial-data upload is a
    // deferred vkCmdCopyBuffer into this buffer (VVL: VUID-vkCmdCopyBuffer-dstBuffer-00120).
    desc.usageFlags = RENDER_NS::BufferUsageFlagBits::CORE_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                      RENDER_NS::BufferUsageFlagBits::CORE_BUFFER_USAGE_TRANSFER_DST_BIT;
    desc.memoryPropertyFlags = RENDER_NS::MemoryPropertyFlagBits::CORE_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    desc.engineCreationFlags = RENDER_NS::EngineBufferCreationFlagBits::CORE_ENGINE_BUFFER_CREATION_DYNAMIC_BARRIERS;
    desc.byteSize = maskBytes;
    maskBuffer_ = gpuResourceMgr.Create(
        BASE_NS::string("GsEditSelectByIndexMask_") + BASE_NS::to_string(maskGeneration_++), desc, zeros);
    if (!maskBuffer_) {
        CORE_LOG_E("SelectByIndexExecutor: failed to create the private select by index mask buffer");
        return false;
    }
    return true;
}

void SelectByIndexExecutor::Execute(
    RENDER_NS::IRenderCommandList& cmdList, const GsEditAction& action, const ActionExecutionContext& context)
{
    if (!set0Binder_ || !clearPass_.binder || buildBinders_.empty()) {
        CORE_LOG_E("SelectByIndexExecutor::Execute: Descriptor set binders not created!");
        return;
    }
    const auto cParams = static_pointer_cast<GS_EDIT_PARAMS::SelectByIndex>(action.params);
    if (!cParams || !cParams->buffer) {
        CORE_LOG_E("SelectByIndexExecutor::Execute: parms is null!");
        return;
    }
    const uint32_t numSplats =
        context.renderData ? static_cast<uint32_t>(context.renderData->gaussianPositions.size()) : 0u;
    // the list holds absolute indices: they are resolved against the current
    // slot order through the original-index buffer
    if (numSplats == 0u || !context.gsOrigIdBuffer || context.gsOrigIdBufferCapacity == 0u) {
        CORE_LOG_E("SelectByIndexExecutor::Execute: no splats or no original index buffer in the edit context!");
        return;
    }
    if (!EnsureMaskBuffer(numSplats)) {
        return;
    }

    const RENDER_NS::RenderHandle maskHandle = maskBuffer_.GetHandle();

    // Pass 1: reset the private bitmap over its full range. Bits left behind
    // by a previous action or replay must not select anything now, including
    // entries the apply pass never visits (removed splats that an undo can
    // bring back).
    {
        const PsoData& pso = ResolvePso(clearPass_);
        cmdList.BindPipeline(pso.psoHandle);
        clearPass_.binder->BindBuffer(0u, maskHandle, 0);
        const auto& setHandle = clearPass_.binder->GetDescriptorSetHandle();
        cmdList.UpdateDescriptorSet(setHandle, clearPass_.binder->GetDescriptorSetLayoutBindingResources());
        cmdList.BindDescriptorSet(0, setHandle);
        cmdList.Dispatch((numSplats + GS_EDIT_WORKGROUP_SIZE - 1u) / GS_EDIT_WORKGROUP_SIZE, 1u, 1u);
    }
    cmdList.CustomMemoryBarrier(FUSED_COMPUTE_WRITE, FUSED_COMPUTE_READ_WRITE);
    cmdList.AddCustomBarrierPoint();

    // Pass 2: set the bits of the action's index list
    // ([0] = count, [1..count] = ABSOLUTE splat indices). Every action of a
    // replay binds its own list, so it also uses its own descriptor set.
    const uint32_t count = static_cast<uint32_t>(cParams->bufSize);
    if (count > 0u) {
        if (context.repeatIdx >= buildBinders_.size()) {
            // Beyond GSEDIT_MAX_PER_OP_SET_COUNT actions in one replay. Skipping
            // the build keeps every other action correct; this one selects nothing.
            CORE_LOG_ONCE_E("gsedit_select_by_index_build_set_overflow",
                "SelectByIndexExecutor::Execute: more than %u select by index actions in one replay, the selection "
                "of action %u is skipped",
                static_cast<uint32_t>(buildBinders_.size()), context.repeatIdx);
        } else {
            auto& buildBinder = *buildBinders_[context.repeatIdx];
            const PsoData& pso = ResolvePso(buildPass_);
            cmdList.BindPipeline(pso.psoHandle);
            buildBinder.BindBuffer(0u, maskHandle, 0);
            buildBinder.BindBuffer(1u, cParams->buffer.GetHandle(), 0);
            const auto& setHandle = buildBinder.GetDescriptorSetHandle();
            cmdList.UpdateDescriptorSet(setHandle, buildBinder.GetDescriptorSetLayoutBindingResources());
            cmdList.BindDescriptorSet(0, setHandle);

            GsEditPushConstantData pcData {};
            // splat count of the immutable buffer, the bound for absolute indices
            pcData.data[0] = numSplats;

            BASE_NS::ByteArray pushConstantData(GS_EDIT_PUSH_CONSTANT_MAX_SIZE);
            BASE_NS::CloneData(&pushConstantData.GetData()[0], GS_EDIT_PUSH_CONSTANT_MAX_SIZE, &pcData,
                GS_EDIT_PUSH_CONSTANT_MAX_SIZE);
            cmdList.PushConstant(pso.pushConstant, &pushConstantData.GetData()[0]);

            cmdList.Dispatch((count + GS_EDIT_WORKGROUP_SIZE - 1u) / GS_EDIT_WORKGROUP_SIZE, 1u, 1u);
            cmdList.CustomMemoryBarrier(FUSED_COMPUTE_WRITE, FUSED_COMPUTE_READ_WRITE);
            cmdList.AddCustomBarrierPoint();
        }
    }

    // Pass 3: apply the bitmap to the live slots (gsedit_select_index.comp).
    // Same bindings as ShaderActionExecutor::Execute, except that binding 0
    // carries the bitmap and binding 5 the original-index buffer; neither is
    // used for its generic-layout purpose by this pass.
    const PsoData psoData = GetPsoData(0xFFFFffff);
    cmdList.BindPipeline(psoData.psoHandle);

    set0Binder_->BindBuffer(0u, maskHandle, 0);
    set0Binder_->BindBuffer(1u, context.gsEditSplatData0.GetHandle(), 0);
    set0Binder_->BindBuffer(2u, context.gsEditSplatData1.GetHandle(), 0);
    set0Binder_->BindBuffer(3u, context.gsSelectionIndexBuffer.GetHandle(), 0);
    set0Binder_->BindBuffer(4u, context.indirectDispatchBuffer.GetHandle(), 0);
    set0Binder_->BindBuffer(5u, context.gsOrigIdBuffer.GetHandle(), 0);
    set0Binder_->BindBuffer(6u, context.cameraUniformBuffer.GetHandle(), 0);
    set0Binder_->BindBuffer(7u, context.gsDynamicDataBuffer.GetHandle(), 0);

    const auto& set0Handle = set0Binder_->GetDescriptorSetHandle();
    cmdList.UpdateDescriptorSet(set0Handle, set0Binder_->GetDescriptorSetLayoutBindingResources());
    cmdList.BindDescriptorSet(0, set0Handle);

    GsEditPushConstantData pcData {};
    pcData.editCommon.bufferFlipIndex = context.bufferPingPong ? 1u : 0u;
    pcData.editCommon.editPassIndex = context.modifyingPassIdx;
    pcData.editCommon.actionIndex = context.actionIndex;
    // compaction count and half capacity, see gsedit_select_index.comp
    pcData.data[0] = context.compactionIdx;
    pcData.data[1] = context.gsOrigIdBufferCapacity;

    BASE_NS::ByteArray pushConstantData(GS_EDIT_PUSH_CONSTANT_MAX_SIZE);
    BASE_NS::CloneData(
        &pushConstantData.GetData()[0], GS_EDIT_PUSH_CONSTANT_MAX_SIZE, &pcData, GS_EDIT_PUSH_CONSTANT_MAX_SIZE);

    cmdList.PushConstant(psoData.pushConstant, &pushConstantData.GetData()[0]);

    // ExecuteUpdateIndirectDispatch sized the indirect args for the live splats
    // of this selection action before Execute was called.
    cmdList.DispatchIndirect(context.indirectDispatchBuffer.GetHandle(), 0);
}
