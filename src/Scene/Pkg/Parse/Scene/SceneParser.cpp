module;

#include <rstd/macro.hpp>

module wescene.pkg.parse;
import :scene_context;
import wescene.scene_ref;
import rstd;
import rstd.log;
import wescene.load_bench;
import wescene.scene_user_property;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::sync::Arc;

auto owe::SceneParser::Parse(ref<str> scene_id, ref<wpscene::SceneDocument> document,
                             mut_ref<fs::VFS> vfs, mut_ref<wavsen::audio::SoundManager> sound,
                             SceneParseOptions options) -> Result<ParsedScene, SceneParseError> {
    auto&       vfs_owner   = *vfs.as_raw_ptr();
    auto&       sound_owner = *sound.as_raw_ptr();
    auto        total_span  = SceneLoadSpan(options.load_bench, &SceneLoadProbeIds::parse_total);
    const auto& metadata    = document->metadata;
    rstd_info("scene: pkg_version={} scene_json_version={}",
              static_cast<unsigned>(metadata.pkg_version),
              static_cast<unsigned>(metadata.scene_json_version));

    if (! document->objects_are_array) {
        return Err(SceneParseError {
            .kind    = SceneParseErrorKind::ObjectExpansion,
            .message = "scene objects must be an array"_Str,
        });
    }

    auto expanded = [&] {
        auto span = SceneLoadSpan(options.load_bench, &SceneLoadProbeIds::parse_expand_objects);
        return ExpandSceneObjects(document, vfs, options.user_properties);
    }();
    auto objects = rstd::move(expanded.objects);
    bool has_shadow_caster { false };
    for (const auto& object : objects) {
        if (object.is_Model()) has_shadow_caster |= object.as_Model().value.castshadow;
    }
    auto shadows = owe::SceneRef<ShadowAtlasLayout>::make();
    if (options.capabilities.directional_shadow && has_shadow_caster) {
        for (auto type : { SceneLightType::Spot, SceneLightType::Directional }) {
            u32        count {};
            const auto limit = type == SceneLightType::Spot
                                   ? metadata.general.lightconfig.spotshadow
                                   : metadata.general.lightconfig.directionalshadow;
            for (const auto& object : objects) {
                if (! object.is_Light()) continue;
                const auto& light = object.as_Light().value;
                const bool  matches =
                    type == SceneLightType::Spot
                        ? (light.light == "spot"_str || light.light == "lspot"_str)
                        : (light.light == "directional"_str || light.light == "ldirectional"_str);
                if (! matches || ! light.castshadow || count >= limit) continue;
                if (! shadows->Add(i32(light.id), type)) {
                    rstd_warn("shadow atlas: no viewport capacity for light '{}'", light.name);
                    continue;
                }
                ++count;
            }
        }
    }

    auto  context_span   = SceneLoadSpan(options.load_bench, &SceneLoadProbeIds::parse_context);
    auto  scene          = Box<Scene>::make();
    auto& property_state = EnsureSceneUserPropertyState(*scene);
    if (options.user_properties.is_some()) {
        (*options.user_properties)->iter().for_each([&](auto entry) {
            auto [key, value] = entry;
            property_state.Set(key->as_str(), *value);
        });
    }
    auto context =
        BuildContext(*scene,
                     vfs_owner,
                     scene_id,
                     metadata,
                     ResolveOrthoProjectionExtent(metadata, objects.as_slice()),
                     Some(property_state.Values()),
                     rstd::move(options.shader_cache_dir),
                     rstd::move(options.script_storage_path),
                     GeometryShaderLimits {
                         .max_output_vertices = options.capabilities.max_geometry_output_vertices,
                         .max_total_output_components =
                             options.capabilities.max_geometry_total_output_components,
                     },
                     rstd::move(shadows),
                     options.capabilities.geometry_shader_supported,
                     rstd::move(options.image_ready),
                     rstd::move(options.texture_memory));
    context.load_bench       = options.load_bench;
    context.general_settings = options.general_settings;
    auto& shader_environment = context.layer_resources->shader_environment;
    if (metadata.general.lightconfig.spotcookie > u32() &&
        shader_environment.lighting.spot > u32()) {
        for (const auto& object : objects) {
            if (! object.is_Light()) continue;
            const auto& light = object.as_Light().value;
            if (! light.usecookie || light.cookie.is_empty() ||
                (light.light != "spot"_str && light.light != "lspot"_str))
                continue;
            // LightingV1 assets declare a single cookie sampler.
            if (shader_environment.lighting.spot_cookie_light.is_some()) {
                rstd_warn("additional projected spotlight {} is not supported", light.id);
                break;
            }
            shader_environment.lighting.spot_cookie_light = Some(i32(light.id));
            shader_environment.spot_cookie_texture        = light.cookie.clone();
        }
    }
    for (const auto& record : document->objects) {
        const auto& object = record.metadata;
        if (object.has_id || (object.kind != wpscene::SceneObjectKind::Unknown &&
                              object.kind != wpscene::SceneObjectKind::Container))
            context.synthetic_object_ids.reserved.insert(object.id);
    }
    context.layer_resources->sound_unmount = rstd::move(options.sound_unmount);
    context.layer_resources->sound_mount   = rstd::move(options.sound_mount);
    auto runtime_input =
        Box<UniformRuntimeInput>::make(context.layer_resources->uniform_state.clone());
    context.layer_resources->hidden_link_source_ids = rstd::move(expanded.hidden_link_source_ids);
    context.layer_resources->linked_source_ids      = rstd::move(expanded.linked_source_ids);
    IndexSceneDocument(context, document, objects.as_slice());
    ProcessContainers(context, objects.as_mut_slice().as_mut_ref());
    (void)context_span.finish();

    {
        auto span = SceneLoadSpan(options.load_bench, &SceneLoadProbeIds::parse_objects);
        ProcessObjects(
            context, objects.as_mut_slice().as_mut_ref(), &sound_owner, {}, options.load_bench);
    }
    {
        auto span = SceneLoadSpan(options.load_bench, &SceneLoadProbeIds::parse_post_process);
        BuildVolumetricPostProcess(context, vfs_owner);
        if (metadata.general.bloom) BuildBloomPostProcess(context, vfs_owner, metadata.general);
    }

    auto finalize_span = SceneLoadSpan(options.load_bench, &SceneLoadProbeIds::parse_finalize);
    FinalizeScene(context);
    return Ok(ParsedScene {
        .scene         = rstd::move(scene),
        .runtime_input = rstd::move(runtime_input),
    });
}
