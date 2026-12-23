module;

#include <rstd/macro.hpp>

module wescene.vulkan_render;
import rstd;
import rstd.log;
import wescene.resource;
import wescene.scene;

using rstd::collections::HashMap;

using namespace rstd::prelude;
using namespace rstd::literals;

namespace owe::vulkan
{

auto SceneRenderUniformFrameContext::TextureFrame(SceneDrawItemId draw, usize texture_index) const
    -> Option<SceneTextureFrameView> {
    return m_textures->TextureFrame(draw, texture_index);
}

auto SceneUniformBindingPrepareContext::ResolveDraw(SceneDrawItemId id) const
    -> Option<UniformPrepareDraw> {
    auto draw = m_scene->ResourceIndex().resolve(id);
    if (draw.is_none() || draw->node == nullptr || draw->material == nullptr) return None();
    auto node_id = m_scene->ResourceIndex().nodeId(*draw->node);
    if (node_id.is_none()) return None();
    return Some(UniformPrepareDraw {
        .draw_item = id,
        .node_id   = *node_id,
        .node      = ref<SceneNode>::from_raw_parts(draw->node),
        .material  = ref<SceneMaterial>::from_raw_parts(draw->material),
    });
}

auto SceneUniformBindingPrepareContext::DrawItemFor(ref<SceneNode> node, u32 submesh_index) const
    -> Option<SceneDrawItemId> {
    auto node_id = m_scene->ResourceIndex().nodeId(*node);
    if (node_id.is_none()) return None();
    return m_scene->ResourceIndex().drawItemFor(*node_id, submesh_index);
}

auto SceneUniformBindingPrepareContext::GlobalSources() const -> slice<UniformSourceAttachment> {
    return m_scene->GlobalSources();
}

auto SceneUniformBindingPrepareContext::NodeSources(SceneNodeId node) const
    -> slice<UniformSourceAttachment> {
    return m_scene->NodeSources(node);
}

auto SceneUniformBindingPrepareContext::ResolveSource(UniformSourceId source) const
    -> Option<vrento::UniformSourceOwner> {
    return m_scene->RetainUniformSource(source);
}

auto SceneUniformBindingPrepareContext::ResolveBlock(u64 identity) const
    -> Option<ref<UniformBlockDefinition>> {
    return m_scene->ResolveUniformBlock(identity);
}

namespace detail
{

class ResourceSnapshot {
public:
    ResourceSnapshot(ref<dyn<UniformBufferFrameContext>> frame, SceneDrawItemId draw,
                     slice<PreparedUniformTextureMetadata> textures)
        : m_frame(frame), m_draw(draw), m_textures(textures) {}

    auto Texture(usize index) const -> Option<UniformTextureView> {
        UniformTextureView view;
        bool               available = false;
        if (index < m_textures.len() && m_textures[index].available) {
            const auto& prepared = m_textures[index];
            view.has_extent      = true;
            view.source_extent   = prepared.source_extent;
            view.sample_extent   = prepared.sample_extent;
            view.has_mipmap      = prepared.has_mipmap;
            view.mipmap_level    = prepared.mipmap_level;
            view.revision        = prepared.revision;
            available            = true;
        }
        auto frame = m_frame->TextureFrame(m_draw, index);
        if (frame.is_some()) {
            view.has_transform = true;
            view.rotation      = frame->rotation;
            view.translation   = frame->translation;
            auto revision      = view.revision.to_primitive();
            revision ^= frame->revision.to_primitive() + 0x9e3779b97f4a7c15ULL + (revision << 6U) +
                        (revision >> 2U);
            view.revision = u64(revision);
            if (view.revision == u64()) view.revision = u64(1);
            available = true;
        }
        return available ? Some(view) : None<UniformTextureView>();
    }
    auto Viewport() const -> rstd::array<float, 2> { return m_frame->Viewport(); }
    auto TexelSize() const -> rstd::array<float, 2> {
        const auto viewport = m_frame->Viewport();
        return { viewport[usize(0)] > 0.0f ? 1.0f / viewport[usize(0)] : 0.0f,
                 viewport[usize(1)] > 0.0f ? 1.0f / viewport[usize(1)] : 0.0f };
    }

private:
    mutable ref<dyn<UniformBufferFrameContext>> m_frame;
    SceneDrawItemId                             m_draw;
    slice<PreparedUniformTextureMetadata>       m_textures;
};

class UpdateContext {
public:
    UpdateContext(ref<SceneFrame> frame, const ResourceSnapshot& resources,
                  SceneRenderViewKind render_view)
        : m_frame(frame),
          m_resources(dyn<UniformResourceView>::from_ref(resources)),
          m_render_view(render_view) {}
    UpdateContext(ref<SceneFrame> frame, ref<dyn<UniformResourceView>> resources,
                  SceneRenderViewKind render_view)
        : m_frame(frame), m_resources(resources), m_render_view(render_view) {}

    auto Frame() const -> ref<SceneFrame> { return m_frame; }
    auto Resources() const -> ref<dyn<UniformResourceView>> { return m_resources; }
    auto RenderView() const -> SceneRenderViewKind { return m_render_view; }

private:
    ref<SceneFrame>               m_frame;
    ref<dyn<UniformResourceView>> m_resources;
    SceneRenderViewKind           m_render_view;
};

class EmptyResourceView {
public:
    auto Texture(usize) const -> Option<UniformTextureView> { return None(); }
    auto Viewport() const -> rstd::array<float, 2> { return { 0.0f, 0.0f }; }
    auto TexelSize() const -> rstd::array<float, 2> { return { 0.0f, 0.0f }; }
};

} // namespace detail

} // namespace owe::vulkan

namespace owe::vulkan
{

UniformBufferBinding::UniformBufferBinding(
    SceneDrawItemId draw_item, resource::BufferUseHandle buffer, Arc<UniformBindingPlan> plan,
    SceneShaderDefaults defaults, ref<SceneMaterial> material,
    Vec<PreparedUniformTextureMetadata> textures, SceneRenderViewKind render_view)
    : m_draw_item(draw_item),
      m_binding(buffer, rstd::move(plan)),
      m_defaults(rstd::move(defaults)),
      m_material(material),
      m_textures(rstd::move(textures)),
      m_render_view(render_view) {}

auto UniformBufferBinding::Update(ref<dyn<UniformBufferFrameContext>>         frame_context,
                                  mut_ref<dyn<resource::BufferContentWriter>> buffers) const
    -> Result<empty, UniformBufferUpdateError> {
    const auto& material = *m_material;
    const auto  version  = material.customShader.value_version;
    if (m_parameter_version.is_none() || *m_parameter_version != version) {
        auto parameters = Vec<vrento::UniformParameter>::make();
        for (const auto& [name, value] : m_defaults.iter())
            parameters.push(vrento::UniformParameter { name->as_str(), value->View() });
        for (const auto& [name, value] : material.customShader.constValues.iter())
            parameters.push(vrento::UniformParameter { name->as_str(), value->View() });
        auto set = m_binding.SetParameters(parameters.as_slice());
        if (set.is_err()) return Err(rstd::move(set).unwrap_err_unchecked());
        m_parameter_version = Some(u64(version));
    }
    detail::ResourceSnapshot resources(frame_context, m_draw_item, m_textures.as_slice());
    detail::UpdateContext    context_impl(frame_context->Frame(), resources, m_render_view);
    auto                     context = dyn<UniformUpdateContext>::from_ref(context_impl);
    return m_binding.Update(context.as_ref(), buffers);
}

auto SharedUniformBufferBinding::Update(ref<dyn<UniformBufferFrameContext>>         frame_context,
                                        mut_ref<dyn<resource::BufferContentWriter>> buffers) const
    -> Result<empty, UniformBufferUpdateError> {
    detail::EmptyResourceView resources_impl;
    auto                      resources = dyn<UniformResourceView>::from_ref(resources_impl);
    detail::UpdateContext     context_impl(
        frame_context->Frame(), resources.as_ref(), SceneRenderViewKind::Primary);
    auto context = dyn<UniformUpdateContext>::from_ref(context_impl);
    return m_binding.Update(context.as_ref(), buffers);
}

namespace
{
struct UniformAttachments {
    slice<UniformSourceAttachment> global, local;
};

auto GetUniformAttachments(ref<dyn<UniformBindingPrepareContext>> prepare, SceneNodeId node,
                           const resource::ShaderArtifactUniformBlock& block)
    -> Result<UniformAttachments, UniformBufferUpdateError> {
    if (block.scope != resource::ShaderArtifactUniformBlock::Scope::Shared)
        return Ok(UniformAttachments { prepare->GlobalSources(), prepare->NodeSources(node) });
    auto definition = prepare->ResolveBlock(block.identity);
    if (! definition || (**definition).scope != UniformBlockScope::Shared)
        return Err(
            UniformBufferUpdateError { "shared uniform block definition is unavailable"_Str });
    return Ok(UniformAttachments { (**definition).sources.as_slice(), {} });
}

auto CompileUniformPlan(ref<dyn<UniformBindingPrepareContext>>      prepare,
                        const resource::ShaderArtifactUniformBlock& block,
                        UniformAttachments attachments, ShaderMatrixConvention convention,
                        ShaderMatrixAbi abi, slice<String> owned_parameters)
    -> Result<Arc<UniformBindingPlan>, UniformBufferUpdateError> {
    auto layout_result = CompileUniformBufferLayout(block);
    if (layout_result.is_err()) return Err(layout_result.unwrap_err());
    auto       layout  = layout_result.unwrap();
    const bool shared  = block.scope == resource::ShaderArtifactUniformBlock::Scope::Shared;
    const auto ranked  = shared ? Vec<UniformSourceAttachment>()
                                : vrento::RankUniformSources(attachments.global, attachments.local);
    const auto ordered = shared ? attachments.global : ranked.as_slice();
    auto       sources = Vec<BoundUniformSource>::with_capacity(ordered.len());
    HashMap<usize, usize> slot_sources;
    for (const auto& candidate : ordered) {
        auto source = prepare->ResolveSource(candidate.source);
        if (! source)
            return Err(
                UniformBufferUpdateError { shared ? "shared uniform source is unavailable"_Str
                                                  : "scene uniform source is unavailable"_Str });
        auto prepared = vrento::PrepareUniformSource(
            layout, rstd::move(*source), candidate.priority, convention, abi);
        if (prepared.is_err()) return Err(prepared.unwrap_err());
        auto value = prepared.unwrap();
        if (! value) continue;
        auto bound = value.unwrap();
        if (! shared) {
            if (! owned_parameters.is_empty()) {
                bound.outputs.retain([&](const auto& output) {
                    const auto& name = layout.slots[output.slot_index].name;
                    for (const auto& parameter : owned_parameters)
                        if (name == parameter) return false;
                    return true;
                });
                if (bound.outputs.is_empty()) continue;
            }
            const auto ordinal = sources.len();
            for (const auto& output : bound.outputs) {
                auto previous = slot_sources.get(output.slot_index);
                if (! previous)
                    (void)slot_sources.insert(output.slot_index, ordinal);
                else if (**previous != ordinal)
                    rstd_warn("uniform slot {} has multiple sources {} and {}",
                              layout.slots[output.slot_index].name.as_str(),
                              **previous,
                              ordinal);
            }
        }
        sources.push(rstd::move(bound));
    }
    return Ok(Arc<UniformBindingPlan>::make(
        UniformBindingPlan { rstd::move(layout), rstd::move(sources), convention, abi }));
}

bool SameAttachments(slice<UniformSourceAttachment> cached, slice<UniformSourceAttachment> sources,
                     Option<UniformSourceAttachment> extra = {}) {
    if (cached.len() != sources.len() + (extra ? usize(1) : usize())) return false;
    for (usize i {}; i < cached.len(); ++i) {
        const auto& source = i < sources.len() ? sources[i] : *extra;
        if (cached[i].source != source.source || cached[i].priority != source.priority)
            return false;
    }
    return true;
}

auto CopyAttachments(slice<UniformSourceAttachment> attachments) -> Vec<UniformSourceAttachment> {
    auto result = Vec<UniformSourceAttachment>::with_capacity(attachments.len());
    for (auto attachment : attachments) result.push(UniformSourceAttachment(attachment));
    return result;
}

auto PrepareUniformPlan(ref<dyn<UniformBindingPrepareContext>> prepare, SceneNodeId node,
                        const resource::ShaderArtifactUniformBlock& block,
                        ShaderMatrixConvention convention, ShaderMatrixAbi abi,
                        slice<String> owned_parameters = {})
    -> Result<Arc<UniformBindingPlan>, UniformBufferUpdateError> {
    auto attachments = GetUniformAttachments(prepare, node, block);
    if (attachments.is_err()) return Err(attachments.unwrap_err());
    return CompileUniformPlan(prepare, block, *attachments, convention, abi, owned_parameters);
}
} // namespace

void SceneUniformPreparationCache::begin(u32 scene_generation) {
    if (m_scene_generation != scene_generation) {
        clear();
        m_scene_generation = scene_generation;
    }
    ++m_use;
}

auto SceneUniformPreparationCache::prepare(ref<dyn<UniformBindingPrepareContext>>   prepare,
                                           SceneNodeId                              node,
                                           const resource_registry::PreparedShader& shader,
                                           usize block_index, slice<String> owned_parameters,
                                           Option<UniformSourceAttachment> draw_source)
    -> Result<Arc<UniformBindingPlan>, UniformBufferUpdateError> {
    const auto& artifact = shader.physical->artifact;
    if (block_index >= artifact.uniform_blocks.len())
        return Err(UniformBufferUpdateError { "uniform block index is unavailable"_Str });
    const auto& block = artifact.uniform_blocks[block_index];
    if (block.scope == resource::ShaderArtifactUniformBlock::Scope::Shared) {
        owned_parameters = {};
        draw_source      = None();
    }
    auto attachments = GetUniformAttachments(prepare, node, block);
    if (attachments.is_err()) return Err(attachments.unwrap_err());
    const auto key =
        block.scope == resource::ShaderArtifactUniformBlock::Scope::Shared ? u32::MAX : node.index;
    auto entries = m_nodes.get_mut(key);
    if (entries) {
        for (auto& entry : **entries) {
            if (entry.block_index != block_index ||
                ! Arc<resource_registry::ShaderPhysical>::ptr_eq(entry.shader, shader.physical) ||
                ! SameAttachments(entry.global.as_slice(), attachments->global) ||
                ! SameAttachments(entry.local.as_slice(), attachments->local, draw_source) ||
                entry.owned_parameters.as_slice() != owned_parameters)
                continue;
            entry.used = m_use;
            ++m_stats.hits;
            return Ok(entry.plan.clone());
        }
    }
    ++m_stats.misses;
    auto local = CopyAttachments(attachments->local);
    if (draw_source) local.push(UniformSourceAttachment(*draw_source));
    attachments->local = local.as_slice();
    auto compiled      = CompileUniformPlan(prepare,
                                            block,
                                            *attachments,
                                            artifact.matrix_convention,
                                            artifact.matrix_abi,
                                            owned_parameters);
    if (compiled.is_err()) return Err(compiled.unwrap_err());
    auto plan       = compiled.unwrap();
    auto parameters = Vec<String>::with_capacity(owned_parameters.len());
    for (const auto& parameter : owned_parameters) parameters.push(parameter.clone());
    Entry entry { shader.physical.clone(),
                  block_index,
                  CopyAttachments(attachments->global),
                  rstd::move(local),
                  rstd::move(parameters),
                  plan.clone(),
                  m_use };
    if (entries) {
        (**entries).push(rstd::move(entry));
    } else {
        Vec<Entry> bucket;
        bucket.push(rstd::move(entry));
        (void)m_nodes.insert(key, rstd::move(bucket));
    }
    return Ok(rstd::move(plan));
}

void SceneUniformPreparationCache::prune() {
    m_nodes.retain([&](const u32&, Vec<Entry>& entries) {
        entries.retain([&](const Entry& entry) {
            return entry.used == m_use;
        });
        return ! entries.is_empty();
    });
}

void SceneUniformPreparationCache::clear() {
    m_nodes.clear();
    m_scene_generation = u32();
    m_use              = u64();
    m_stats            = {};
}

auto MakeSharedUniformBufferBinding(ref<dyn<UniformBindingPrepareContext>>      prepare,
                                    resource::BufferUseHandle                   buffer,
                                    const resource::ShaderArtifactUniformBlock& block,
                                    ShaderMatrixConvention                      matrix_convention,
                                    ShaderMatrixAbi                             matrix_abi)
    -> Result<Box<dyn<UniformBufferUpdate>>, UniformBufferUpdateError> {
    auto resolved = PrepareUniformPlan(prepare, {}, block, matrix_convention, matrix_abi);
    if (resolved.is_err()) return Err(resolved.unwrap_err());
    return Ok(
        Box<dyn<UniformBufferUpdate>>::make(SharedUniformBufferBinding(buffer, resolved.unwrap())));
}

auto MakeUniformBufferBinding(ref<dyn<UniformBindingPrepareContext>> prepare,
                              SceneDrawItemId draw_item, resource::BufferUseHandle buffer,
                              const resource::ShaderArtifactUniformBlock& block,
                              Vec<PreparedUniformTextureMetadata>         textures,
                              SceneRenderViewKind                         render_view,
                              ShaderMatrixConvention matrix_convention, ShaderMatrixAbi matrix_abi,
                              Option<ref<SceneMaterial>> material_override)
    -> Result<Box<dyn<UniformBufferUpdate>>, UniformBufferUpdateError> {
    auto draw = prepare->ResolveDraw(draw_item);
    if (! draw)
        return Err(UniformBufferUpdateError { "uniform binding scene data is unavailable"_Str });
    const auto material = material_override.unwrap_or(draw->material);
    auto       plan     = PrepareUniformPlan(prepare,
                                             draw->node_id,
                                             block,
                                             matrix_convention,
                                             matrix_abi,
                                             material->customShader.owned_parameters.as_slice());
    if (plan.is_err()) return Err(plan.unwrap_err());
    return BindUniformBuffer(
        *draw, buffer, plan.unwrap(), rstd::move(textures), render_view, material_override);
}

auto BindUniformBuffer(const UniformPrepareDraw& draw, resource::BufferUseHandle buffer,
                       Arc<UniformBindingPlan> plan, Vec<PreparedUniformTextureMetadata> textures,
                       SceneRenderViewKind        render_view,
                       Option<ref<SceneMaterial>> material_override)
    -> Result<Box<dyn<UniformBufferUpdate>>, UniformBufferUpdateError> {
    auto material = material_override.unwrap_or(draw.material);
    if (! material->customShader.shader)
        return Err(
            UniformBufferUpdateError { "uniform binding shader metadata is unavailable"_Str });
    const auto& shader = **material->customShader.shader;
    return Ok(
        Box<dyn<UniformBufferUpdate>>::make(UniformBufferBinding(draw.draw_item,
                                                                 buffer,
                                                                 rstd::move(plan),
                                                                 shader.default_uniforms.clone(),
                                                                 material,
                                                                 rstd::move(textures),
                                                                 render_view)));
}

} // namespace owe::vulkan
