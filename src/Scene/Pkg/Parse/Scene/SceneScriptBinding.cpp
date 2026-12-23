module;

#include <rstd/enum.hpp>

module wescene.pkg.parse;
import :scene_context;
import eigen;
import wescene.load_bench;
import wescene.core;
import wescene.types;
import rstd;
import rstd.log;
import wescene.utils;
import wescene.scene;
import wescene.scene_user_property;
import wescene.text;
import wescene.script;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::collections::HashMap;
using rstd::collections::HashSet;
using rstd::slice_::sort_unstable_by;
using rstd::sync::Arc;
using namespace owe;
using namespace Eigen;

namespace owe
{

auto LoadJsonFile(fs::VFS& vfs, ref<str> path) -> Option<Json> {
    auto parsed = owe::ReadJsonFile(vfs, fs::Path(path));
    if (parsed.is_err()) {
        auto error = rstd::move(parsed).unwrap_err_unchecked();
        rstd_error("Can't load json {}: {}", path, error.message.as_str());
        return None();
    }
    return Some(rstd::move(parsed).unwrap_unchecked());
}

bool SourceWritesLayerText(ref<str> src) {
    const bool writes_text =
        src.contains(".text"_str) || src.contains("[\"text\"]"_str) || src.contains("['text']"_str);
    if (! writes_text) return false;
    return src.contains("getLayer"_str);
}

bool FieldBindingsWriteLayerText(const wpscene::FieldBindings& fb) {
    for (const auto& binding : fb.Entries()) {
        if (binding.script.is_some() && SourceWritesLayerText(binding.script->source.as_str()))
            return true;
    }
    return false;
}

const wpscene::FieldBindings& SceneObjectFieldBindings(const SceneObjectVar& object) {
    RSTD_MATCH(object) {
        RSTD_CASE(Container, value) { return value.field_bindings; }
        RSTD_CASE(Image, value) { return value.field_bindings; }
        RSTD_CASE(Shape, value) { return value.field_bindings; }
        RSTD_CASE(Particle, value) { return value.field_bindings; }
        RSTD_CASE(Sound, value) { return value.field_bindings; }
        RSTD_CASE(Light, value) { return value.field_bindings; }
        RSTD_CASE(Text, value) { return value.field_bindings; }
        RSTD_CASE(Model, value) { return value.field_bindings; }
        RSTD_CASE(Camera, value) { return value.field_bindings; }
    }
    rstd::unreachable();
}

bool SceneWritesLayerText(slice<SceneObjectVar> scene_objs) {
    for (usize index {}; index < scene_objs.len(); ++index) {
        if (FieldBindingsWriteLayerText(SceneObjectFieldBindings(scene_objs[index]))) return true;
    }
    return false;
}

bool SceneHasScripts(slice<SceneObjectVar> scene_objs) {
    for (usize index {}; index < scene_objs.len(); ++index) {
        for (const auto& binding : SceneObjectFieldBindings(scene_objs[index]).Entries()) {
            if (binding.script.is_some()) return true;
        }
        const auto& object = scene_objs[index];
        if (object.is_Particle()) {
            if (auto* bindings = object.as_Particle().value.instanceoverride.FieldBindingsView()) {
                for (const auto& binding : bindings->Entries()) {
                    if (binding.script.is_some()) return true;
                }
            }
        }
        slice<wpscene::PuppetAnimationLayer> layers;
        if (object.is_Image()) layers = object.as_Image().value.puppet_layers.as_slice();
        if (object.is_Model()) layers = object.as_Model().value.puppet_layers.as_slice();
        for (const auto& layer : layers) {
            for (const auto& binding : layer.field_bindings.Entries()) {
                if (binding.script.is_some()) return true;
            }
        }
    }
    return false;
}

bool AppendLayerCompositePassthroughEffect(fs::VFS& vfs, wpscene::ImageObject& image) {
    wpscene::Material material;
    auto              json = LoadJsonFile(vfs, "/assets/materials/util/effectpassthrough.json"_str);
    if (! json || ! material.FromJson(*json)) {
        rstd_error("parse effectpassthrough.json failed for '{}'", image.name);
        return false;
    }

    wpscene::ImageEffect effect;
    effect.name    = "linked layer composite"_Str;
    effect.visible = true;
    effect.materials.push(rstd::move(material));
    image.effects.push(rstd::move(effect));
    return true;
}

SceneRef<PuppetLayer> MakePuppetLayer(Arc<Puppet>                          puppet,
                                      slice<wpscene::PuppetAnimationLayer> layers) {
    auto                             out = SceneRef<PuppetLayer>::make(rstd::move(puppet));
    Vec<PuppetLayer::AnimationLayer> playback_layers;
    for (const auto& layer : layers) playback_layers.push(layer.playback.Clone());
    out->prepared(playback_layers.as_slice());
    return out;
}

void RegisterPuppetLayer(SceneLayerBuildContext& context, SceneNode* node,
                         SceneRef<PuppetLayer> layer) {
    if (! node) return;
    for (const auto& playback : layer->AnimationPlaybacks())
        node->RegisterAnimation(playback.clone());
    auto& registry = *context.layer_resources->puppet_layers;
    registry.has_translation_physics |= layer->HasTranslationPhysics();
    (void)registry.by_node.insert(node, rstd::move(layer));
}

Option<SceneRef<PuppetLayer>> LookupPuppetLayer(const SceneRef<PuppetLayerRegistry>& layers,
                                                SceneNode*                           node) {
    if (! node) return None();
    if (auto layer = layers->by_node.get(node); layer.is_some()) return Some((**layer).clone());
    if (auto fallback = layers->fallback_by_node.get(node); fallback.is_some()) {
        return Some((**fallback).clone());
    }
    return None();
}

SceneNode* RootOf(SceneNode* node) {
    if (! node) return nullptr;
    while (node->Parent()) node = node->Parent();
    return node;
}

void MarkHiddenLinkSource(SceneLayerBuildContext& context, i32 id) {
    if (context.layer_resources->hidden_link_source_ids.contains(i32(id)))
        context.scene->MarkLayerVisibilityElidable(WallpaperLayerId { .value = i32(id) });
}

SceneUserVisibilityBinding
ToSceneUserVisibilityBinding(const wpscene::VisibleUserBinding& binding) {
    SceneUserVisibilityBinding out;
    out.key           = binding.name.clone();
    out.condition     = binding.condition.clone();
    out.has_condition = binding.has_condition;
    return out;
}

void InstallImageAlignmentBinding(script::JsRuntime& runtime, SceneNode* node, ref<str> alignment,
                                  const SceneLayerBuildContext::ImageAlignmentSetter& setter) {
    runtime.RegisterImageAlignmentSetter(node, alignment, setter.clone());
}

void RegisterImageAlignmentBinding(SceneLayerBuildContext& context, SceneNode* node,
                                   ref<str>                                     alignment,
                                   SceneLayerBuildContext::ImageAlignmentSetter setter) {
    if (context.script_scene.is_some()) {
        InstallImageAlignmentBinding((*context.script_scene)->runtime(), node, alignment, setter);
    } else if (auto scripts = context.scene->ExtensionMut<script::ScriptScene>();
               scripts.is_some()) {
        InstallImageAlignmentBinding((**scripts).runtime(), node, alignment, setter);
    }
    context.image_alignment_bindings.push(SceneLayerBuildContext::ImageAlignmentBinding {
        .node      = node,
        .alignment = String::make(alignment),
        .setter    = rstd::move(setter),
    });
}

Option<SceneRef<PuppetLayer>> FindPuppetLayerWithBone(const SceneRef<PuppetLayerRegistry>& layers,
                                                      SceneNode* node, ref<str> name,
                                                      rstd::uint32_t& index) {
    if (! node) return None();
    if (auto layer = layers->by_node.get(node); layer.is_some()) {
        index = (**layer)->boneIndex(name);
        if (index != 0) return Some((**layer).clone());
    }
    for (auto& child : node->GetChildren()) {
        auto hit = FindPuppetLayerWithBone(layers, child.as_ptr(), name, index);
        if (hit.is_some()) return hit;
    }
    return None();
}

script::ScriptScene& EnsureScriptScene(SceneLayerBuildContext& context) {
    if (auto scripts = context.scene->ExtensionMut<script::ScriptScene>(); scripts.is_some())
        return **scripts;
    if (context.script_scene.is_none()) {
        context.script_scene = Some(Box<script::ScriptScene>::make(
            Some(context.layer_resources->audio_response_demand.clone())));
        (*context.script_scene)->runtime().SetScene(context.scene);
        if (context.script_storage_path.is_some())
            (*context.script_scene)->runtime().SetPersistence(context.script_storage_path->clone());
        auto layers = context.layer_resources->puppet_layers.clone();
        (*context.script_scene)
            ->runtime()
            .SetBoneResolvers(
                script::JsRuntime::BoneIndexResolver::make(
                    [layers = layers.clone()](SceneNode* node, ref<str> name) -> rstd::uint32_t {
                        auto           layer = LookupPuppetLayer(layers, node);
                        rstd::uint32_t index = layer.is_some() ? (*layer)->boneIndex(name) : 0;
                        if (index != 0) return index;

                        if (auto fallback =
                                FindPuppetLayerWithBone(layers, RootOf(node), name, index);
                            fallback.is_some()) {
                            (void)layers->fallback_by_node.insert(node, rstd::move(*fallback));
                            return index;
                        }
                        return 0;
                    }),
                script::JsRuntime::BoneCountResolver::make(
                    [layers = layers.clone()](SceneNode* node) -> rstd::uint32_t {
                        auto layer = LookupPuppetLayer(layers, node);
                        return layer.is_some() ? (*layer)->boneCount() : 0;
                    }),
                script::JsRuntime::BoneTransformResolver::make(
                    [layers = layers.clone()](SceneNode*     node,
                                              rstd::uint32_t index,
                                              double time) -> Option<script::BoneTransformData> {
                        auto layer = LookupPuppetLayer(layers, node);
                        if (layer.is_none()) return None();
                        auto bone = (*layer)->boneTransform(index, time);
                        if (bone.is_none()) return None();

                        node->UpdateTrans();
                        Eigen::Affine3f world         = Eigen::Affine3f::Identity();
                        world.matrix()                = node->ModelTrans().cast<float>();
                        Eigen::Matrix4f           mat = (world * *bone).matrix();
                        script::BoneTransformData data;
                        for (int col = 0; col < 4; ++col) {
                            for (int row = 0; row < 4; ++row) {
                                data.m[col * 4 + row] = mat(row, col);
                            }
                        }
                        return Some(data);
                    }),
                script::JsRuntime::BoneSetTransformResolver::make(
                    [layers = layers.clone()](SceneNode*                       node,
                                              rstd::uint32_t                   index,
                                              const script::BoneTransformData& data) {
                        auto layer = LookupPuppetLayer(layers, node);
                        if (layer.is_none()) return;

                        node->UpdateTrans();
                        Eigen::Matrix4f mat;
                        for (int col = 0; col < 4; ++col) {
                            for (int row = 0; row < 4; ++row) {
                                mat(row, col) = data.m[col * 4 + row];
                            }
                        }
                        Eigen::Affine3f world      = Eigen::Affine3f::Identity();
                        world.matrix()             = node->ModelTrans().cast<float>();
                        Eigen::Affine3f local_bone = world.inverse() * Eigen::Affine3f(mat);
                        (*layer)->setBoneTransform(index, local_bone);
                    }),
                script::JsRuntime::BoneImpulseResolver::make(
                    [layers = layers.clone()](
                        SceneNode* node, Option<u32> index, script::Vec3Value impulse) {
                        auto layer = LookupPuppetLayer(layers, node);
                        if (! layer) return;
                        node->UpdateTrans();
                        const Eigen::Vector3d direction(impulse.x, impulse.y, impulse.z);
                        const Eigen::Vector3f local =
                            (node->ModelTrans().topLeftCorner<3, 3>().inverse() * direction)
                                .cast<float>();
                        (*layer)->ApplyBoneImpulse(index, local);
                    }),
                script::JsRuntime::BoneResetPhysicsResolver::make(
                    [layers = layers.clone()](SceneNode* node, Option<u32> index) {
                        auto layer = LookupPuppetLayer(layers, node);
                        if (layer) (*layer)->ResetBonePhysics(index);
                    }));
        (*context.script_scene)
            ->runtime()
            .SetAttachmentResolvers(
                script::JsRuntime::AttachmentIndexResolver::make(
                    [layers = layers.clone()](SceneNode* node, ref<str> name) -> Option<usize> {
                        auto layer = layers->by_node.get(node);
                        return layer ? (**layer)->attachmentIndex(name) : None<usize>();
                    }),
                script::JsRuntime::AttachmentOriginResolver::make(
                    [layers = layers.clone()](
                        SceneNode* node, usize index, double time) -> Option<script::Vec3Value> {
                        auto layer = layers->by_node.get(node);
                        if (! layer) return None();
                        auto attachment = (**layer)->attachmentTransform(index, time);
                        if (! attachment) return None();
                        node->UpdateTrans();
                        const Eigen::Matrix4d world =
                            node->ModelTrans() * attachment->matrix().cast<double>();
                        return Some(script::Vec3Value {
                            .x = world(0, 3),
                            .y = world(1, 3),
                            .z = world(2, 3),
                        });
                    }));
        if (context.user_properties.is_some())
            (*context.user_properties)->iter().for_each([&](auto entry) {
                auto [entry_key, entry_value] = entry;
                auto key                      = entry_key->as_str();
                (*context.script_scene)->runtime().SetUserProperty(key, *entry_value);
            });
        for (const auto& binding : context.image_alignment_bindings) {
            InstallImageAlignmentBinding((*context.script_scene)->runtime(),
                                         binding.node,
                                         binding.alignment.as_str(),
                                         binding.setter);
        }
    }
    return **context.script_scene;
}

void SetScriptInitializationOrder(SceneLayerBuildContext& context, script::FieldScript& script,
                                  const SceneNode* node) {
    if (node == nullptr) return;
    auto order = context.script_initialization_orders.get(node->ID());
    if (order.is_none()) return;
    EnsureScriptScene(context).runtime().SetInitializationOrder(script, **order);
}

void TrackFieldScript(SceneLayerBuildContext& context, script::FieldScript* script) {
    if (script && script->initialization_deferred()) context.deferred_scripts.emplace_back(script);
    if (script && ! script->RegisteredAssets().is_empty())
        context.registered_asset_scripts.push(rstd::move(script));
}

Option<float> ScriptValueAsFloat(const script::ScriptValue& value) {
    if (auto* p = (value.is_Scalar() ? &value.as_Scalar().value : nullptr))
        return Some(static_cast<float>(p->v));
    if (auto* p = (value.is_Bool() ? &value.as_Bool().value : nullptr))
        return Some(p->v ? 1.0f : 0.0f);
    if (auto* p = (value.is_Vec2() ? &value.as_Vec2().value : nullptr))
        return Some(static_cast<float>(p->x));
    if (auto* p = (value.is_Vec3() ? &value.as_Vec3().value : nullptr))
        return Some(static_cast<float>(p->x));
    return None();
}

namespace
{
void ApplyPuppetAnimationValue(SceneAnimationLayer& state, ref<str> name, float value) {
    if (! f32(value).is_finite()) return;
    if (name == "visible"_str)
        state.SetVisible(value >= 0.5f);
    else if (name == "blend"_str)
        state.SetBlend(value);
    else if (name == "rate"_str && value > 0.0f)
        state.SetRate(value);
}
} // namespace

void WirePuppetAnimationScripts(SceneLayerBuildContext& context, SceneNode* node,
                                SceneRef<PuppetLayer>                puppet,
                                slice<wpscene::PuppetAnimationLayer> layers) {
    if (! node) return;
    Vec<SceneRef<SceneAnimationLayer>> states;
    for (usize index {}; index < layers.len(); ++index) {
        const auto& layer = layers[index];
        auto        state = SceneRef<SceneAnimationLayer>::make(layer.playback.name.clone());
        state->SetPlayback(puppet->AnimationPlaybackAt(index));
        state->SetBlend(static_cast<float>(layer.playback.blend));
        if (layer.playback.rate > 0.0) state->SetRate(static_cast<float>(layer.playback.rate));
        state->SetVisible(layer.playback.visible);
        puppet->SetRuntimeAnimationLayer(index, state.clone());
        auto bindings = BuildAnimationBindingScope(layer.field_bindings);
        for (const auto& binding : layer.field_bindings.Entries()) {
            if (binding.animation.is_none()) continue;
            auto track = bindings.Resolve(binding);
            if (track.is_none()) continue;
            node->RegisterAnimation(track->playback.clone());
            state->RegisterFieldAnimation(binding.field.clone(), rstd::move(*track));
        }
        node->RegisterAnimationLayer(state.clone());
        states.push(rstd::move(state));
    }
    for (usize index {}; index < layers.len(); ++index) {
        const auto& layer = layers[index];
        auto        state = states[index].clone();
        for (const auto& spec : layer.field_bindings.Entries()) {
            if (spec.field != "visible"_str && spec.field != "blend"_str &&
                spec.field != "rate"_str)
                continue;
            auto apply = [state = state.clone(), name = spec.field.clone()](float value) {
                ApplyPuppetAnimationValue(*state, name.as_str(), value);
            };
            Option<Json> initial_value;
            if (spec.user.is_some()) {
                auto key = CanonicalSceneUserPropertyKey(spec.user->as_str());
                if (context.user_properties.is_some()) {
                    auto property = (*context.user_properties)->get(key);
                    if (property.is_some()) {
                        auto value = ResolveSceneUserPropertyScalar(**property);
                        if (value.is_some() && f32(*value).is_finite()) {
                            apply(*value);
                            if (spec.field == "visible"_str)
                                initial_value = Some(rstd::into<Json>(state->Visible()));
                            else if (spec.field == "blend"_str)
                                initial_value = Some(rstd::into<Json>(f32(state->Blend())));
                            else
                                initial_value = Some(rstd::into<Json>(f32(state->Rate())));
                        }
                    }
                }
                context.scene->RegisterUserPropertyBinding(
                    String::make(key),
                    Box<dyn<FnMut<void(ref<Json>)>>>::make(
                        [state = state.clone(), name = spec.field.clone()](ref<Json> property) {
                            if (auto value = ResolveSceneUserPropertyScalar(*property);
                                value.is_some())
                                ApplyPuppetAnimationValue(*state, name.as_str(), *value);
                        }),
                    context.scene->RegisterNode(*node));
            }
            if (spec.script.is_none()) continue;
            auto track = state->FieldAnimation(spec.field.as_str());
            Option<SceneRef<SceneAnimationPlayback>> playback;
            if (track.is_some())
                playback = Some(track->playback.clone());
            else if (spec.field == "visible"_str)
                playback = state->Playback();
            const auto& source  = *spec.script;
            auto&       scripts = EnsureScriptScene(context);
            auto*       field   = scripts.runtime().MakeFieldScript(
                source.source.as_str(),
                utils::genSha1(rstd::as_bytes(source.source.as_str().as_bytes())).as_str(),
                spec.field == "visible"_str ? script::FieldKind::Bool : script::FieldKind::Scalar,
                spec.ScriptProperties(),
                initial_value.is_some() ? *initial_value : source.initial_value,
                script::ScriptBindingContext::ForAnimationLayer(
                    node, spec.field.as_str(), state.clone(), rstd::move(playback)),
                context.script_initialization);
            if (! field) continue;
            SetScriptInitializationOrder(context, *field, node);
            TrackFieldScript(context, field);
            scripts.AddActuator(
                { field, [apply = rstd::move(apply)](const script::ScriptValue& value) {
                     if (auto result = ScriptValueAsFloat(value); result.is_some()) apply(*result);
                 } });
        }
    }
}

Option<array<float, 2>> ScriptValueAsVec2(const script::ScriptValue& value) {
    auto* vector = (value.is_Vec2() ? &value.as_Vec2().value : nullptr);
    if (vector == nullptr) return None();
    return Some(array<float, 2> {
        static_cast<float>(vector->x),
        static_cast<float>(vector->y),
    });
}

Option<Vector3f> ScriptValueAsVec3(const script::ScriptValue& value, const Vector3f& current) {
    Vector3f next = current;
    if (auto* p = (value.is_Vec3() ? &value.as_Vec3().value : nullptr)) {
        next = Vector3f { static_cast<float>(p->x),
                          static_cast<float>(p->y),
                          static_cast<float>(p->z) };
    } else if (auto* p = (value.is_Vec2() ? &value.as_Vec2().value : nullptr)) {
        next = Vector3f { static_cast<float>(p->x), static_cast<float>(p->y), current.z() };
    } else if (auto* p = (value.is_Scalar() ? &value.as_Scalar().value : nullptr)) {
        next.x() = static_cast<float>(p->v);
    } else
        return None();
    return Some(next);
}

Json ScriptInitialValueForField(ref<str> field, const Json& value) {
    if (field != "angles"_str) return value.clone();

    constexpr float kRadToDeg = 180.0f / f32::consts::PI.to_primitive();
    if (value.is_null()) return Json::Null();
    if (value.is_number()) {
        auto number = value.as_f64();
        return number.is_some() && number->to_primitive() >= f32::MIN.to_primitive() &&
                       number->to_primitive() <= f32::MAX.to_primitive()
                   ? rstd::into<Json>(f32(static_cast<float>(number->to_primitive()) * kRadToDeg))
                   : Json::Null();
    }

    if (value.is_object()) {
        auto out = value.clone();
        for (auto axis : rstd::array<ref<str>, 3> { "x"_str, "y"_str, "z"_str }) {
            auto member = out.get_mut(axis);
            if (member.is_none()) continue;
            auto number = (*member)->as_f64();
            if (number.is_some() && number->to_primitive() >= f32::MIN.to_primitive() &&
                number->to_primitive() <= f32::MAX.to_primitive()) {
                **member =
                    rstd::into<Json>(f32(static_cast<float>(number->to_primitive()) * kRadToDeg));
            }
        }
        return out;
    }

    Vec<float> values;
    if (owe::GetJsonValue(value, values) && ! values.is_empty()) {
        for (auto& axis : values) axis *= kRadToDeg;
        auto out = rstd::json::Array::make();
        for (float axis : values) out.push(rstd::into<Json>(f32(axis)));
        return Json::Array(rstd::move(out));
    }

    return value.clone();
}

} // namespace owe

namespace owe
{

void WireFieldScripts(SceneLayerBuildContext& context, const SceneRef<SceneNode>& node_sp,
                      const wpscene::FieldBindings&                          fb,
                      Option<Arc<dyn<Fn<void(const script::ScriptValue&)>>>> origin_apply,
                      Option<Arc<dyn<Fn<void(const script::ScriptValue&)>>>> scale_apply) {
    SceneNode* node = node_sp.as_ptr();

    auto parallax_binding = fb.Get("parallaxDepth"_str);
    if (parallax_binding.is_some() && (**parallax_binding).user.is_some() && node->ID() != i32() &&
        ! context.parallax_depth_user_binding_ids.contains(node->ID())) {
        context.parallax_depth_user_binding_ids.insert(node->ID());
        auto state = context.layer_resources->uniform_state.clone();
        context.scene->RegisterUserPropertyBinding(
            (**parallax_binding).user->clone(),
            Box<dyn<FnMut<void(ref<Json>)>>>::make(
                [state = state.clone(), object_id = node->ID()](ref<Json> property) mutable {
                    (void)state->ApplyObjectParallaxDepth(object_id, *property);
                }),
            context.scene->RegisterNode(*node));
    }
    auto scale_binding = fb.Get("scale"_str);
    if (scale_binding.is_some() && (**scale_binding).user.is_some() &&
        (**scale_binding).script.is_none()) {
        context.scene->RegisterUserPropertyBinding(
            (**scale_binding).user->clone(),
            Box<dyn<FnMut<void(ref<Json>)>>>::make(
                [node = node_sp.clone()](ref<Json> property) mutable {
                    const auto current = node->Scale();
                    auto       next    = ResolveSceneUserPropertyScale(
                        *property, { current.x(), current.y(), current.z() });
                    if (next.is_none()) return;
                    node->SetScale(
                        Eigen::Vector3f((*next)[usize()], (*next)[usize(1)], (*next)[usize(2)]));
                }),
            context.scene->RegisterNode(*node));
    }
    auto& ss = EnsureScriptScene(context);
    auto& rt = ss.runtime();

    for (const auto& binding : fb.Entries()) {
        if (binding.script.is_none()) continue;
        const auto&                 sb    = *binding.script;
        auto                        field = binding.field.as_str();
        script::NodeTransformTarget tgt   = script::NodeTransformTarget::Translate;
        script::FieldKind           kind;
        bool                        is_visible  = false;
        bool                        is_alpha    = false;
        bool                        is_color    = false;
        bool                        is_volume   = false;
        bool                        is_parallax = false;
        if (field == "origin"_str) {
            tgt  = script::NodeTransformTarget::Translate;
            kind = script::FieldKind::Vec3;
        } else if (field == "scale"_str) {
            tgt  = script::NodeTransformTarget::Scale;
            kind = script::FieldKind::Vec3;
        } else if (field == "angles"_str) {
            tgt  = script::NodeTransformTarget::Rotation;
            kind = script::FieldKind::Vec3;
        } else if (field == "visible"_str) {
            kind       = script::FieldKind::Bool;
            is_visible = true;
        } else if (field == "alpha"_str) {
            kind     = script::FieldKind::Scalar;
            is_alpha = true;
        } else if (field == "color"_str) {
            kind     = script::FieldKind::Vec3;
            is_color = true;
        } else if (field == "volume"_str) {
            kind      = script::FieldKind::Scalar;
            is_volume = true;
        } else if (field == "parallaxDepth"_str) {
            kind        = script::FieldKind::Vec2;
            is_parallax = true;
        } else {
            // text/rate/intensity/... are wired elsewhere or not yet supported.
            continue;
        }
        auto sha           = utils::genSha1(rstd::as_bytes(sb.source.as_str().as_bytes()));
        auto initial_value = ScriptInitialValueForField(field, sb.initial_value);
        Option<SceneRef<SceneAnimationPlayback>> animation;
        if (binding.animation.is_some())
            animation = Some(ResolveAnimationTrack(context, binding).playback.clone());
        auto* fs = rt.MakeFieldScript(sb.source.as_str(),
                                      sha.as_str(),
                                      kind,
                                      binding.ScriptProperties(),
                                      initial_value,
                                      script::ScriptBindingContext::ForLayer(
                                          node, binding.field.as_str(), rstd::move(animation)),
                                      context.script_initialization);
        if (! fs) continue;
        SetScriptInitializationOrder(context, *fs, node);
        TrackFieldScript(context, fs);
        if (is_visible)
            ss.AddActuator({ fs,
                             [scene = context.scene,
                              node  = node_sp.clone()](const script::ScriptValue& value) {
                                 // Empty returns leave direct script property writes intact.
                                 if (value.is_Bool())
                                     scene->SetNodeVisible(*node, value.as_Bool().value.v);
                             } });
        else if (is_alpha)
            ss.AddActuator({ fs, script::MakeNodeAlphaApply(node_sp.clone()) });
        else if (is_color)
            ss.AddActuator({ fs, script::MakeNodeColorApply(node_sp.clone()) });
        else if (is_volume)
            ss.AddActuator({ fs, script::MakeNodeVolumeApply(node_sp.clone()) });
        else if (is_parallax) {
            auto state = context.layer_resources->uniform_state.clone();
            ss.AddActuator({ fs,
                             [state     = state.clone(),
                              object_id = node->ID()](const script::ScriptValue& value) mutable {
                                 auto depth = ScriptValueAsVec2(value);
                                 if (depth.is_some())
                                     (void)state->SetObjectParallaxDepth(object_id, *depth);
                             } });
        } else if (field == "origin"_str && origin_apply)
            ss.AddActuator({ fs, [apply = origin_apply->clone()](const script::ScriptValue& value) {
                                apply->operator()(value);
                            } });
        else if (field == "scale"_str && scale_apply)
            ss.AddActuator({ fs, [apply = scale_apply->clone()](const script::ScriptValue& value) {
                                apply->operator()(value);
                            } });
        else
            ss.AddActuator({ fs, script::MakeNodeTransformApply(node_sp.clone(), tgt) });
    }
}

void WireLightParameterBindings(SceneLayerBuildContext& context, const SceneRef<SceneNode>& node,
                                SceneLight& light, const wpscene::FieldBindings& fields) {
    using Parameters = SceneLight::Parameters;
    struct ScalarField {
        ref<str> name;
        float Parameters::* member;
    };
    const array<ScalarField, 3> scalars {
        ScalarField { "intensity"_str, &Parameters::intensity },
        ScalarField { "radius"_str, &Parameters::radius },
        ScalarField { "exponent"_str, &Parameters::exponent },
    };
    auto state = light.ParametersOwner();
    for (const auto& scalar : scalars) {
        auto spec = fields.Get(scalar.name);
        if (spec.is_none()) continue;
        const auto& binding = **spec;
        if (binding.user.is_some()) {
            context.scene->RegisterUserPropertyBinding(
                binding.user->clone(),
                Box<dyn<FnMut<void(ref<Json>)>>>::make(
                    [state = state.clone(), member = scalar.member](ref<Json> value) {
                        float next {};
                        if (GetJsonValue(SceneUserPropertyPayload(*value), next) &&
                            f32(next).is_finite())
                            (*state).*member = next;
                    }),
                context.scene->RegisterNode(*node));
        }
        if (binding.script.is_none()) continue;
        const auto& source  = *binding.script;
        auto&       scripts = EnsureScriptScene(context);
        auto*       field   = scripts.runtime().MakeFieldScript(
            source.source.as_str(),
            utils::genSha1(rstd::as_bytes(source.source.as_str().as_bytes())).as_str(),
            script::FieldKind::Scalar,
            binding.ScriptProperties(),
            source.initial_value,
            script::ScriptBindingContext::ForLayer(
                node.as_ptr(), scalar.name, node->FieldAnimation(scalar.name)),
            context.script_initialization);
        if (! field) continue;
        SetScriptInitializationOrder(context, *field, node.as_ptr());
        TrackFieldScript(context, field);
        scripts.AddActuator(
            { field,
              [state = state.clone(), member = scalar.member](const script::ScriptValue& value) {
                  auto next = ScriptValueAsFloat(value);
                  if (next.is_some() && f32(*next).is_finite()) (*state).*member = *next;
              } });
    }
}

// An effect's `visible` can be driven by a script, the same way a layer's
// can. The effect is already registered with the scene, so the actuator
// only has to flip its runtime visibility; the render graph rebuild is
// handled by Scene::SetImageEffectRuntimeVisible.
void WireImageEffectVisibilityScript(SceneLayerBuildContext& context, SceneNode* node,
                                     const wpscene::ImageEffect& effect, SceneEffectId effect_id) {
    const auto* binding = effect.visible_binding();
    if (binding == nullptr || binding->script.is_none() || ! effect_id.Valid()) return;
    const auto& sb = *binding->script;

    auto& ss  = EnsureScriptScene(context);
    auto& rt  = ss.runtime();
    auto  sha = utils::genSha1(rstd::as_bytes(sb.source.as_str().as_bytes()));
    Option<SceneRef<SceneAnimationPlayback>> animation;
    if (binding->animation.is_some()) {
        auto track = ResolveAnimationTrack(context, *binding);
        node->RegisterAnimation(track.playback.clone());
        animation = Some(rstd::move(track.playback));
    }
    auto* fs =
        rt.MakeFieldScript(sb.source.as_str(),
                           sha.as_str(),
                           script::FieldKind::Bool,
                           binding->ScriptProperties(),
                           sb.initial_value,
                           script::ScriptBindingContext::ForEffect(
                               node, { .id = effect_id }, "visible"_str, rstd::move(animation)),
                           context.script_initialization);
    if (! fs) return;
    SetScriptInitializationOrder(context, *fs, node);
    TrackFieldScript(context, fs);

    auto* scene = context.scene;
    ss.AddActuator({ fs, [scene, effect_id](const script::ScriptValue& value) {
                        auto flag = ScriptValueAsFloat(value);
                        if (! flag) return;
                        (void)scene->SetImageEffectRuntimeVisible({ .id = effect_id },
                                                                  *flag >= 0.5f);
                    } });
}

void WireGeneralFieldScripts(SceneLayerBuildContext& context, const wpscene::FieldBindings& fb) {
    auto& ss = EnsureScriptScene(context);
    auto& rt = ss.runtime();
    struct ColorField {
        ref<str> name;
        array<float, 3> (UniformSceneState::*read)() const;
        void (UniformSceneState::*write)(array<float, 3>);
    };
    const array<ColorField, 4> color_fields {
        ColorField { "ambientcolor"_str,
                     &UniformSceneState::AmbientColor,
                     &UniformSceneState::SetAmbientColor },
        ColorField { "skylightcolor"_str,
                     &UniformSceneState::SkylightColor,
                     &UniformSceneState::SetSkylightColor },
        ColorField { "fogdistancecolor"_str,
                     &UniformSceneState::FogDistanceColor,
                     &UniformSceneState::SetFogDistanceColor },
        ColorField { "fogheightcolor"_str,
                     &UniformSceneState::FogHeightColor,
                     &UniformSceneState::SetFogHeightColor },
    };

    for (const auto& binding : fb.Entries()) {
        if (binding.script.is_none()) continue;
        const auto&        sb    = *binding.script;
        auto               field = binding.field.as_str();
        Option<ColorField> color_field;
        for (const auto& color : color_fields)
            if (field == color.name) color_field = Some(ColorField(color));
        script::FieldKind kind = script::FieldKind::Scalar;
        if (field == "camerashake"_str) {
            kind = script::FieldKind::Bool;
        } else if (color_field.is_some()) {
            kind = script::FieldKind::Vec3;
        } else if (field != "fov"_str && field != "camerashakeamplitude"_str &&
                   field != "camerashakespeed"_str && field != "camerashakeroughness"_str) {
            continue;
        }

        auto sha = utils::genSha1(rstd::as_bytes(sb.source.as_str().as_bytes()));
        Option<SceneRef<SceneAnimationPlayback>> animation;
        if (binding.animation.is_some()) {
            auto track = ResolveAnimationTrack(context, binding);
            if (context.global_camera_node.is_some())
                (**context.global_camera_node).RegisterAnimation(track.playback.clone());
            animation = Some(rstd::move(track.playback));
        }
        auto* fs = rt.MakeFieldScript(sb.source.as_str(),
                                      sha.as_str(),
                                      kind,
                                      binding.ScriptProperties(),
                                      sb.initial_value,
                                      script::ScriptBindingContext::ForLayer(
                                          nullptr, binding.field.as_str(), rstd::move(animation)),
                                      context.script_initialization);
        if (! fs) continue;
        TrackFieldScript(context, fs);

        auto  state      = context.layer_resources->uniform_state.clone();
        auto  field_name = binding.field.clone();
        auto* scene      = context.scene;
        if (color_field.is_some()) {
            const auto color = *color_field;
            ss.AddActuator({ fs, [state = state.clone(), color](const script::ScriptValue& value) {
                                const auto current = ((*state).*color.read)();
                                auto next = ScriptValueAsVec3(value, Vector3f(current.data()));
                                if (next.is_some() && next->allFinite())
                                    ((*state).*color.write)({ next->x(), next->y(), next->z() });
                            } });
            continue;
        }
        ss.AddActuator({ fs,
                         [state = state.clone(), scene, field_name = rstd::move(field_name)](
                             const script::ScriptValue& value) mutable {
                             auto scalar = ScriptValueAsFloat(value);
                             if (! scalar) return;
                             if (field_name == "fov"_str) {
                                 auto camera = scene->CameraHandle("global_perspective"_str);
                                 if (camera.is_some() && f32(*scalar).is_finite() &&
                                     *scalar > 0.0f && *scalar < 180.0f &&
                                     (**camera).Fov() != *scalar) {
                                     (**camera).SetFov(*scalar);
                                     (**camera).Update();
                                     scene->UpdateLinkedCamera("global_perspective"_str);
                                 }
                                 return;
                             }
                             auto& shake = state->CameraShake();
                             if (field_name == "camerashake"_str)
                                 shake.enable = *scalar >= 0.5f;
                             else if (field_name == "camerashakeamplitude"_str)
                                 shake.amplitude = *scalar;
                             else if (field_name == "camerashakespeed"_str)
                                 shake.speed = *scalar;
                             else if (field_name == "camerashakeroughness"_str)
                                 shake.roughness = *scalar;
                         } });
    }
}

void WireCameraFieldScripts(SceneLayerBuildContext& context, const SceneRef<SceneNode>& node_sp,
                            const SceneRef<SceneCameraPath>& camera_path,
                            const wpscene::FieldBindings&    fb) {
    SceneNode* node                  = node_sp.as_ptr();
    auto&      ss                    = EnsureScriptScene(context);
    auto&      rt                    = ss.runtime();
    using Field                      = script::JsRuntime::NodeTransformField;
    static constexpr float kRadToDeg = 180.0f / f32::consts::PI.to_primitive();
    static constexpr float kDegToRad = f32::consts::PI.to_primitive() / 180.0f;

    // Direct layer writes must update the same base that camera tracks evaluate.
    rt.RegisterNodeTransformAccessors(
        node,
        script::JsRuntime::NodeTransformGetter::make([path = camera_path.clone()](Field field) {
            Vector3f value = field == Field::Angles ? path->Rotation() : path->Origin();
            if (field == Field::Angles) value *= kRadToDeg;
            return script::Vec3Value { value.x(), value.y(), value.z() };
        }),
        script::JsRuntime::NodeTransformSetter::make(
            [path = camera_path.clone()](Field field, script::Vec3Value value) {
                Vector3f vector { float(value.x), float(value.y), float(value.z) };
                if (field == Field::Angles)
                    path->SetRotation(vector * kDegToRad);
                else
                    path->SetOrigin(vector);
            }));

    for (const auto& binding : fb.Entries()) {
        if (binding.script.is_none()) continue;
        const auto&       sb    = *binding.script;
        auto              field = binding.field.as_str();
        script::FieldKind kind  = script::FieldKind::Vec3;
        if (field == "visible"_str) {
            kind = script::FieldKind::Bool;
        } else if (field != "origin"_str && field != "angles"_str) {
            continue;
        }

        auto  sha           = utils::genSha1(rstd::as_bytes(sb.source.as_str().as_bytes()));
        auto  initial_value = ScriptInitialValueForField(field, sb.initial_value);
        auto* fs            = rt.MakeFieldScript(
            sb.source.as_str(),
            sha.as_str(),
            kind,
            binding.ScriptProperties(),
            initial_value,
            script::ScriptBindingContext::ForLayer(
                node, binding.field.as_str(), node->FieldAnimation(binding.field.as_str())),
            context.script_initialization);
        if (! fs) continue;
        SetScriptInitializationOrder(context, *fs, node);
        TrackFieldScript(context, fs);

        if (field == "visible"_str) {
            auto path = camera_path.clone();
            ss.AddActuator({ fs, [node, path = rstd::move(path)](const script::ScriptValue& value) {
                                if (! value.is_Bool()) return;
                                const bool visible = value.as_Bool().value.v;
                                node->SetVisible(visible);
                                path->SetEnabled(visible);
                            } });
        } else if (field == "origin"_str) {
            ss.AddActuator({ fs, [path = camera_path.clone()](const script::ScriptValue& value) {
                                auto next = ScriptValueAsVec3(value, path->origin_base);
                                if (next) path->SetOrigin(*next);
                            } });
        } else if (field == "angles"_str) {
            ss.AddActuator({ fs, [path = camera_path.clone()](const script::ScriptValue& value) {
                                auto next =
                                    ScriptValueAsVec3(value, path->rotation_base * kRadToDeg);
                                if (next) path->SetRotation(*next * kDegToRad);
                            } });
        }
    }
}

} // namespace owe
