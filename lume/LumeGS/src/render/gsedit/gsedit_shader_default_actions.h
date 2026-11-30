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

#ifndef GS_SHADER_DEFAULT_ACTIONS_H
#define GS_SHADER_DEFAULT_ACTIONS_H

#include <base/containers/vector.h>

#include "gsedit_shader_action_executor.h"

namespace GS {

// executors for the default shader action

// Descriptor sets a multi-pass executor reserves for a pass whose bindings
// differ per action of the same type. An action beyond it skips that pass and
// logs once.
constexpr uint32_t GSEDIT_MAX_PER_OP_SET_COUNT { 64u };

class SelectBoxExecutor : public ShaderActionExecutor {
public:
    explicit SelectBoxExecutor(RENDER_NS::IRenderNodeContextManager* contextMgr);

protected:
    void PrepareCustomPushConstantData(const GsEditAction& action, GsEditPushConstantData& pcData) override;
};

// executor for remove selected: a compaction, so it also carries each
// survivor's absolute splat index (see gsedit_remove_selection.comp)
class RemoveSelectedExecutor : public ShaderActionExecutor {
public:
    explicit RemoveSelectedExecutor(RENDER_NS::IRenderNodeContextManager* contextMgr);

    bool ReordersSplats() const override
    {
        return true;
    }

protected:
    // binding 5 is the original-index buffer here (the per-action camera data
    // is not used by the compaction)
    void PrepareCustomBindings(RENDER_NS::IDescriptorSetBinder& set0Binder, const GsEditAction& action,
        GsEditPushConstantData& pcData, const ActionExecutionContext& context) override;
};

class InvertSelectionExecutor : public ShaderActionExecutor {
public:
    explicit InvertSelectionExecutor(RENDER_NS::IRenderNodeContextManager* contextMgr);
};

class TransformSelectedExecutor : public ShaderActionExecutor {
public:
    explicit TransformSelectedExecutor(RENDER_NS::IRenderNodeContextManager* contextMgr);

protected:
    void PrepareCustomPushConstantData(const GsEditAction& action, GsEditPushConstantData& pcData) override;
};

class ColorSelectedExecutor : public ShaderActionExecutor {
public:
    explicit ColorSelectedExecutor(RENDER_NS::IRenderNodeContextManager* contextMgr);

protected:
    void PrepareCustomPushConstantData(const GsEditAction& action, GsEditPushConstantData& pcData) override;
};

class ClearSelectedExecutor : public ShaderActionExecutor {
public:
    explicit ClearSelectedExecutor(RENDER_NS::IRenderNodeContextManager* contextMgr);

protected:
    void Execute(RENDER_NS::IRenderCommandList& cmdList, const GsEditAction& action,
        const ActionExecutionContext& context) override;
};

class Select3DBoxExecutor : public ShaderActionExecutor {
public:
    explicit Select3DBoxExecutor(RENDER_NS::IRenderNodeContextManager* contextMgr);

protected:
    void PrepareCustomPushConstantData(const GsEditAction& action, GsEditPushConstantData& pcData) override;
};

// Selects splats by ABSOLUTE (immutable-buffer) index. Three passes: clear a
// private bitmap over absolute indices, set the bits the action lists, then
// mark every live slot whose absolute index (looked up in the original-index
// buffer) is set. The shared selection mask stays slot based; it is rebuilt
// from the absolute list on every replay, so the selection does not depend on
// how earlier compactions ordered the slots.
class SelectByIndexExecutor : public ShaderActionExecutor {
public:
    explicit SelectByIndexExecutor(RENDER_NS::IRenderNodeContextManager* contextMgr);

    void CalculateDescriptorCounts(
        RENDER_NS::IRenderNodeContextManager& contextMgr, RENDER_NS::DescriptorCounts& dc) override;
    void CreateDescriptorSets(RENDER_NS::IRenderNodeContextManager& contextMgr) override;

protected:
    // the apply pass; the clear and build passes run first
    void Execute(RENDER_NS::IRenderCommandList& cmdList, const GsEditAction& action,
        const ActionExecutionContext& context) override;

private:
    struct Pass {
        RENDER_NS::RenderHandle shader;
        RENDER_NS::PipelineLayout pipelineLayout;
        RENDER_NS::IDescriptorSetBinder::Ptr binder;
        PsoData pso {};
        bool psoResolved { false };
    };

    PsoData& ResolvePso(Pass& pass);
    bool EnsureMaskBuffer(uint32_t numSplats);

    // clear: binding 0 = private bitmap.
    Pass clearPass_;
    // build: binding 0 = private bitmap, binding 1 = the action's index list.
    // One descriptor set per action for the same reason as the floater mask
    // build (see FloaterRemovalRemoveExecutor::buildBinders_).
    Pass buildPass_;
    BASE_NS::vector<RENDER_NS::IDescriptorSetBinder::Ptr> buildBinders_;

    // [absolute index] = 1 for the indices of the action being executed.
    RENDER_NS::RenderHandleReference maskBuffer_;
    uint32_t maskGeneration_ { 0u };
};

class SelectByMaskExecutor : public ShaderActionExecutor {
public:
    explicit SelectByMaskExecutor(RENDER_NS::IRenderNodeContextManager* contextMgr);

protected:
    void Execute(RENDER_NS::IRenderCommandList& cmdList, const GsEditAction& action,
        const ActionExecutionContext& context) override;
};

// No-op executor for a pending FloaterRemoval request while the detection
// RenderNodeGsFloaterV21 pipeline is running; actual removal is handled there.
class FloaterRemovalExecutor : public IActionExecutor {
public:
    explicit FloaterRemovalExecutor(RENDER_NS::IRenderNodeContextManager* contextMgr);
    ~FloaterRemovalExecutor() override = default;

    void Execute(RENDER_NS::IRenderCommandList& cmdList, const GsEditAction& action,
        const ActionExecutionContext& context) override;

    void CalculateDescriptorCounts(
        RENDER_NS::IRenderNodeContextManager& contextMgr, RENDER_NS::DescriptorCounts& dc) override;

    void CreateDescriptorSets(RENDER_NS::IRenderNodeContextManager& contextMgr) override;

    bool ModifiesSplatBuffer() const override
    {
        return false;
    }
    bool IsSelectionAction() const override
    {
        return false;
    }
    bool RequiresSelectionClear() const override
    {
        return false;
    }
    bool NeedsIndirectDispatchSetup() const override
    {
        return false;
    }

    void PreparePushConstantData(const GsEditAction& action, GsEditPushConstantData& pcData) override;
};

// Decayed "remove floaters by index" op (one per completed detection run).
// Runs three DEDICATED shaders (gsedit_floater_prep / gsedit_floater_build_mask
// / gsedit_floater_compact) against the action's frozen index list and a
// private remove mask owned by this executor. No gsedit select/remove/
// update-indirect shader is reused, so none of their selection semantics can
// leak in: the shared selection buffer is neither read nor written and the
// private mask is fully cleared by the prep pass before every build.
// The list holds ABSOLUTE (immutable-buffer) indices: the compaction looks up
// each slot's absolute index in the original-index buffer, so the op removes
// the same splats no matter how earlier compactions ordered the slots.
class FloaterRemovalRemoveExecutor : public IActionExecutor {
public:
    explicit FloaterRemovalRemoveExecutor(RENDER_NS::IRenderNodeContextManager* contextMgr);
    ~FloaterRemovalRemoveExecutor() override;

    void Execute(RENDER_NS::IRenderCommandList& cmdList, const GsEditAction& action,
        const ActionExecutionContext& context) override;

    void CalculateDescriptorCounts(
        RENDER_NS::IRenderNodeContextManager& contextMgr, RENDER_NS::DescriptorCounts& dc) override;

    void CreateDescriptorSets(RENDER_NS::IRenderNodeContextManager& contextMgr) override;

    bool ModifiesSplatBuffer() const override
    {
        return true;
    }
    bool IsSelectionAction() const override
    {
        return false;
    }
    bool RequiresSelectionClear() const override
    {
        return false;
    }
    // The executor runs its own prep pass (clear private mask + turn the
    // indirect counter into a consuming pass) before the compaction, so the
    // generic indirect setup must be skipped.
    bool NeedsIndirectDispatchSetup() const override
    {
        return false;
    }
    bool ReordersSplats() const override
    {
        return true;
    }

    void PreparePushConstantData(const GsEditAction& action, GsEditPushConstantData& pcData) override;

private:
    struct PsoData {
        RENDER_NS::RenderHandle psoHandle;
        RENDER_NS::PushConstant pushConstant;
    };

    struct Pass {
        RENDER_NS::RenderHandle shader;
        RENDER_NS::PipelineLayout pipelineLayout;
        PsoData pso {};
        bool psoResolved { false };
    };

    PsoData& ResolvePso(Pass& pass);
    bool EnsureRemoveMaskBuffer(const ActionExecutionContext& context, uint32_t numSplats);

    RENDER_NS::IRenderNodeContextManager* contextMgr_ { nullptr };

    // prep: binding 0 = counter buffer, binding 1 = private mask.
    Pass prepPass_;
    RENDER_NS::IDescriptorSetBinder::Ptr prepBinder_;
    // mask build: binding 0 = private mask, binding 1 = the op's absolute
    // index list. Every op of a replay binds a different list into the same
    // command list, and a descriptor set only ever holds its last written
    // bindings there, so each op needs a set of its own (picked by
    // ActionExecutionContext::repeatIdx).
    Pass buildPass_;
    BASE_NS::vector<RENDER_NS::IDescriptorSetBinder::Ptr> buildBinders_;
    // compaction: generic 8-binding layout, binding 3 = private mask,
    // binding 5 = original-index buffer.
    Pass compactPass_;
    RENDER_NS::IDescriptorSetBinder::Ptr compactBinder_;

    RENDER_NS::RenderHandleReference removeMaskBuffer_;
    uint32_t removeMaskGeneration_ { 0u };
};

}  // namespace GS

#endif  // GS_SHADER_DEFAULT_ACTIONS_H
