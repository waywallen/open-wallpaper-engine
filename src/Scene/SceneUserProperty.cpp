module;

#include <rstd/macro.hpp>

module wescene.scene_user_property;

import eigen;
import wescene.scene_ref;
import rstd;
import rstd.log;
import wescene.fs;
import wescene.pkg.parse;
import wescene.script;
import wescene.pkg.spec_names;

using namespace rstd::prelude;
using namespace rstd::literals;

namespace owe
{

void SceneUserPropertyState::Set(ref<str> key, const Json& property) {
    (void)m_values.insert(String::make(key), property.clone());
}

auto SceneUserPropertyState::Values() const -> ref<rstd::json::Map> {
    return ref<rstd::json::Map>::from_raw_parts(rstd::addressof(m_values));
}

auto EnsureSceneUserPropertyState(Scene& scene) -> SceneUserPropertyState& {
    auto state = scene.ExtensionMut<SceneUserPropertyState>();
    if (state.is_some()) return **state;
    auto  owned = Box<SceneUserPropertyState>::make();
    auto* raw   = owned.get();
    scene.InstallExtension(rstd::move(owned));
    return *raw;
}

namespace
{

constexpr auto kSchemeColorKey          = "schemecolor"_str;
constexpr auto kWaywallenSchemeColorKey = "waywallen.scheme_color"_str;

bool ParseFloatList(ref<str> input, Vec<float>& out) {
    auto source = input.as_bytes();
    out.clear();
    usize offset {};
    while (offset < source.len()) {
        while (offset < source.len() && (source[offset] == u8(' ') || source[offset] == u8('\t')))
            ++offset;
        if (offset >= source.len()) break;
        const auto start = offset;
        while (offset < source.len() && source[offset] != u8(' ') && source[offset] != u8('\t'))
            ++offset;
        auto token = input.get(start, offset).unwrap();
        auto value = ParseJsonFloat(token);
        if (value.is_err()) return false;
        out.push(rstd::move(value).unwrap());
    }
    return ! out.is_empty();
}

struct UserPropertyCoerceResult {
    bool        ok { false };
    ShaderValue value;
    const char* skip_reason { nullptr };
};

UserPropertyCoerceResult CoerceUserPropertyValue(const Json& property) {
    UserPropertyCoerceResult result;

    auto type = ""_str;
    if (auto member = property.get("type"_str); member.is_some()) {
        auto string = (*member)->as_str();
        if (string.is_some()) type = *string;
    }

    if (type == "combo"_str) {
        result.skip_reason = "shader graph mutation is not a uniform update";
        return result;
    }
    if (type == "texture"_str || type == "replacetexture"_str || type == "file"_str ||
        type == "textinput"_str) {
        result.skip_reason = "non-uniform property type";
        return result;
    }

    auto        value = property.get("value"_str);
    const Json& raw   = value.is_some() ? **value : property;
    if (type == "color"_str) {
        Vec<float> values;
        auto       string = raw.as_str();
        if (string.is_some() && ParseFloatList(*string, values) && values.len() >= usize(3)) {
            result.ok    = true;
            result.value = ShaderValue(values.as_slice());
            return result;
        }
        result.skip_reason = "color value not a 'r g b[ a]' float string";
        return result;
    }

    if (raw.is_boolean()) {
        result.ok    = true;
        result.value = ShaderValue(*raw.as_bool() ? 1.0f : 0.0f);
        return result;
    }
    if (raw.is_number()) {
        auto number = raw.as_f64();
        if (number.is_some()) {
            const double native = number->to_primitive();
            result.ok = native >= f32::MIN.to_primitive() && native <= f32::MAX.to_primitive();
            if (result.ok) result.value = ShaderValue(static_cast<float>(native));
        }
        return result;
    }
    if (raw.is_string()) {
        Vec<float> values;
        if (ParseFloatList(*raw.as_str(), values)) {
            result.ok    = true;
            result.value = values.len() == usize(1) ? ShaderValue(values.first().unwrap().get())
                                                    : ShaderValue(values.as_slice());
            return result;
        }
        result.skip_reason = "string value isn't parseable as float list";
        return result;
    }
    result.skip_reason = "unsupported JSON value shape";
    return result;
}

bool IsShaderGraphUserProperty(const Json& property) {
    auto type = property.get("type"_str);
    if (type.is_none()) return false;
    auto string = (*type)->as_str();
    return string.is_some() && *string == "combo"_str;
}

Option<array<float, 3>> ApplyClear(Scene& scene, ref<str> key, const Json& property) {
    auto user_key = scene.ClearColorUserKey();
    if (user_key.is_empty() || CanonicalSceneUserPropertyKey(user_key) != key) return None();
    auto color = ResolveSceneUserPropertyColor(property);
    if (color.is_none()) return None();
    scene.SetClearColor(*color);
    return color;
}

void ApplyShaderUniforms(Scene& scene, ref<str> key, const Json& property) {
    auto bindings = scene.ShaderUserBindings(key);
    if (bindings.is_empty()) return;
    if (IsShaderGraphUserProperty(property)) {
        rstd_warn("user property '{}' skipped: shader graph mutation is not a uniform update", key);
        return;
    }

    auto coerced = CoerceUserPropertyValue(property);
    if (! coerced.ok) {
        rstd_warn("user property '{}' skipped: {}",
                  key,
                  coerced.skip_reason ? coerced.skip_reason : "unknown");
        return;
    }
    for (usize index {}; index < bindings.len(); ++index) {
        const auto& binding = bindings[index];
        if (binding.material) {
            scene.SetMaterialShaderValue(
                *binding.material, binding.uniform.as_str(), coerced.value);
        }
    }
}

Option<String> ResolveTextureProperty(const Json& property) {
    if (property.is_string()) return Some(String::make(*property.as_str()));
    if (! property.is_object()) return None();

    auto type = ""_str;
    if (auto member = property.get("type"_str); member.is_some()) {
        auto string = (*member)->as_str();
        if (string.is_some()) type = *string;
    }
    if (! type.is_empty() && type != "scenetexture"_str && type != "texture"_str &&
        type != "replacetexture"_str)
        return None();
    auto value = property.get("value"_str);
    if (value.is_none()) return None();
    auto string = (*value)->as_str();
    return string.is_some() ? Some(String::make(*string)) : None();
}

bool SameMaterialId(SceneMaterialId lhs, SceneMaterialId rhs) {
    return lhs.index == rhs.index && lhs.generation == rhs.generation;
}

void PushUniqueMaterial(Vec<SceneMaterialId>& materials, SceneMaterialId id) {
    for (usize index {}; index < materials.len(); ++index) {
        if (SameMaterialId(materials[index], id)) return;
    }
    materials.push(rstd::move(id));
}

bool MaterialHasUniform(const SceneMaterial& material, ref<str> uniform_name) {
    if (material.customShader.constValues.contains_key(uniform_name)) return true;
    if (material.customShader.shader &&
        (*material.customShader.shader)->default_uniforms.contains_key(uniform_name))
        return true;
    return material.customShader.variant.is_some() &&
           material.customShader.variant->Description().default_uniforms.contains_key(uniform_name);
}

void SyncSolidLayerTextureColor(Scene& scene, const Scene::MaterialTextureUserBinding& binding) {
    if (binding.solid_color_node.is_none() || ! binding.material || binding.slot != u32() ||
        binding.fallback.as_str() != "util/white"_str)
        return;

    const auto& material         = *binding.material;
    const bool  replaced         = ! material.textures.is_empty() &&
                                   ! material.textures[usize()].is_empty() &&
                                   material.textures[usize()].as_str() != binding.fallback.as_str();
    const Eigen::Vector3f target = replaced ? Eigen::Vector3f::Ones()
                                            : Eigen::Vector3f(binding.solid_base_color[usize()],
                                                              binding.solid_base_color[usize(1)],
                                                              binding.solid_base_color[usize(2)]);
    SceneNode&            node   = **binding.solid_color_node;
    node.SetBaseColor(target, node.BaseAlpha());
    if (node.IsColorOverridden()) return;

    float alpha = node.BaseAlpha();
    if (auto existing = material.customShader.constValues.get(G_COLOR4);
        existing.is_some() && (**existing).size() >= usize(4)) {
        alpha = (**existing)[usize(3)];
    }
    array<float, 3> color3 { target.x(), target.y(), target.z() };
    array<float, 4> color4 { target.x(), target.y(), target.z(), alpha };
    if (MaterialHasUniform(material, G_COLOR4))
        scene.SetMaterialShaderValue(*binding.material, G_COLOR4, color4);
    if (MaterialHasUniform(material, G_COLOR))
        scene.SetMaterialShaderValue(*binding.material, G_COLOR, color3);
}

void SyncUserPictureCoverUv(Scene& scene, const Scene::MaterialTextureUserBinding& binding) {
    if (binding.cover_uv.is_none() || ! binding.material || binding.slot != u32()) return;

    const auto& material = *binding.material;
    const auto& cover_uv = *binding.cover_uv;
    if (! cover_uv.mesh) return;

    const auto current =
        material.textures.is_empty() ? ""_str : material.textures[usize()].as_str();
    const bool user_picture = ! current.is_empty() && current != binding.fallback.as_str();

    array<float, 2> uv_extent { 1.0f, 1.0f };
    array<float, 2> uv_origin { 0.0f, 0.0f };
    if (! current.is_empty()) {
        auto parsed = scene.ParseImageHeader(current);
        if (parsed.is_ok()) {
            const auto& header = *parsed;
            bool        atlas_sprite {};
            if (material.hasSprite && header.isSprite && header.spriteAnim.numFrames() != usize() &&
                material.customShader.variant.is_some()) {
                auto spritesheet = material.customShader.variant->Description().resolved_combos.get(
                    WE_CB_SPRITESHEET);
                atlas_sprite = spritesheet.is_some() && (**spritesheet).as_str() == "1"_str;
            }
            if (! cover_uv.nopadding && ! atlas_sprite && header.mipmap_larger &&
                header.width > 0 && header.height > 0) {
                uv_extent = {
                    static_cast<float>(header.mapWidth) / static_cast<float>(header.width),
                    static_cast<float>(header.mapHeight) / static_cast<float>(header.height),
                };
            }
            if (user_picture) {
                float width {};
                float height {};
                if (header.isSprite && header.spriteAnim.numFrames() != usize()) {
                    const auto& frame = header.spriteAnim.GetCurFrame();
                    width             = frame.width;
                    height            = frame.height;
                } else {
                    width = static_cast<float>(header.width > 0 ? header.width : header.mapWidth);
                    height =
                        static_cast<float>(header.height > 0 ? header.height : header.mapHeight);
                }
                if (width > 0.0f && height > 0.0f) {
                    const auto cover = CoverUvExtent(cover_uv.layer_size, { width, height });
                    for (usize axis {}; axis < usize(2); ++axis) {
                        uv_origin[axis] = uv_extent[axis] * (1.0f - cover[axis]) / 2.0f;
                        uv_extent[axis] *= cover[axis];
                    }
                }
            }
        }
    }
    (void)cover_uv.mesh->SetCardTexCoords(uv_origin, uv_extent);
}

Vec<SceneMaterialId> ApplyTextureProperty(Scene& scene, ref<str> key, const Json& property) {
    Vec<SceneMaterialId> changed;
    auto                 bindings = scene.MaterialTextureUserBindings(key);
    if (bindings.is_empty()) return changed;

    auto texture = ResolveTextureProperty(property);
    if (texture.is_none()) return changed;
    for (usize binding_index {}; binding_index < bindings.len(); ++binding_index) {
        const auto& binding = bindings[binding_index];
        if (! binding.material) continue;
        auto next     = texture->is_empty() ? binding.fallback.as_str() : texture->as_str();
        auto mutation = scene.SetMaterialTextureSlot(*binding.material, binding.slot, next);
        SyncSolidLayerTextureColor(scene, binding);
        SyncUserPictureCoverUv(scene, binding);
        if (mutation.changed && mutation.material.is_some()) {
            PushUniqueMaterial(changed, *mutation.material);
        }
    }
    return changed;
}

Option<String> ResolveShaderComboValue(const Json&                          property,
                                       const Scene::ShaderComboUserBinding& binding) {
    auto        member = property.get("value"_str);
    const auto& value  = member.is_some() ? **member : property;
    if (value.is_null()) return Some(binding.fallback.clone());
    if (value.is_boolean()) return Some(String::make(*value.as_bool() ? "1"_str : "0"_str));
    if (value.is_number()) {
        auto number = value.as_f64();
        if (number.is_some()) {
            const double native = number->to_primitive();
            if (native >= rstd::i32::MIN.to_primitive() && native <= rstd::i32::MAX.to_primitive())
                return Some(rstd::format("{}", static_cast<int>(native)));
        }
        return None();
    }
    if (! value.is_string()) return None();

    auto text = *value.as_str();
    if (text.is_empty()) return Some(binding.fallback.clone());
    auto option = binding.options.get(text);
    if (option.is_some()) return Some((*option)->clone());
    if (text == "true"_str) return Some("1"_Str);
    if (text == "false"_str) return Some("0"_Str);
    auto number = rstd::from_str<i32>(text);
    if (number.is_ok()) return Some(rstd::format("{}", *number));
    return None();
}

void RecordShaderComboDiagnostic(Scene& scene, ref<str> key, SceneUserPropertyDiagnosticCode code,
                                 ref<str> material, ref<str> combo, ref<str> message) {
    scene.AddUserPropertyDiagnostic(SceneUserPropertyDiagnostic {
        .key      = String::make(key),
        .code     = code,
        .material = String::make(material),
        .combo    = into(combo),
        .message  = into(message),
    });
}

bool ApplyShaderCombos(Scene& scene, ref<str> key, const Json& property) {
    auto bindings = scene.ShaderComboUserBindings(key);
    if (bindings.is_empty()) return false;
    scene.ClearUserPropertyDiagnostics(key);

    ShaderCache* shader_cache = nullptr;
    if (auto cache = scene.ExtensionMut<SceneRef<ShaderCache>>(); cache.is_some()) {
        shader_cache = (**cache).as_ptr();
    }
    auto vfs = scene.ExtensionMut<fs::VFS>();
    if (vfs.is_none()) {
        rstd_warn("user property '{}' skipped: scene VFS is not available", key);
        RecordShaderComboDiagnostic(scene,
                                    key,
                                    SceneUserPropertyDiagnosticCode::SceneVfsUnavailable,
                                    ""_str,
                                    ""_str,
                                    "scene VFS is not available"_str);
        return false;
    }

    bool graph_changed = false;
    for (usize binding_index {}; binding_index < bindings.len(); ++binding_index) {
        const auto& binding = bindings[binding_index];
        if (! binding.material) continue;
        auto next = ResolveShaderComboValue(property, binding);
        if (next.is_none()) {
            rstd_warn("user property '{}' skipped: combo '{}' value is unsupported",
                      key,
                      binding.combo.as_str());
            RecordShaderComboDiagnostic(
                scene,
                key,
                SceneUserPropertyDiagnosticCode::UnsupportedShaderComboValue,
                binding.material->name.as_str(),
                binding.combo.as_str(),
                "shader combo value is unsupported"_str);
            continue;
        }
        auto& material = *binding.material;
        if (material.customShader.variant.is_none()) {
            rstd_warn("user property '{}' skipped: material '{}' has no shader variant descriptor",
                      key,
                      material.name);
            RecordShaderComboDiagnostic(
                scene,
                key,
                SceneUserPropertyDiagnosticCode::MissingShaderVariantDescriptor,
                material.name.as_str(),
                binding.combo.as_str(),
                "material has no shader variant descriptor"_str);
            continue;
        }
        const auto& current_variant = material.customShader.variant->Description();
        auto        combo           = binding.combo.as_str();
        if (auto current = current_variant.resolved_combos.get(binding.combo.as_str());
            current.is_some() && (**current).as_str() == next->as_str())
            continue;

        Combos overrides;
        (void)overrides.insert(binding.combo.clone(), next->clone());
        auto compiled = ShaderParser::CompileSceneShaderVariant(
            current_variant, **vfs, overrides, shader_cache);
        if (! compiled.ok || ! compiled.shader) {
            rstd_warn("user property '{}' skipped: shader combo '{}' compile failed: {}",
                      key,
                      binding.combo.as_str(),
                      compiled.error);
            RecordShaderComboDiagnostic(scene,
                                        key,
                                        SceneUserPropertyDiagnosticCode::ShaderComboCompileFailed,
                                        material.name.as_str(),
                                        combo,
                                        compiled.error.as_str());
            continue;
        }
        auto mutation = scene.SetMaterialShaderVariant(
            material,
            SceneShaderVariantMutation {
                .shader  = rstd::move(compiled.shader),
                .variant = SceneShaderVariant::from(rstd::move(compiled.variant)),
            });
        graph_changed |= mutation.changed && (material.DirtyFlags() & SceneMaterialDirtyGraph) != 0;
    }
    return graph_changed;
}

float CurrentImageAlpha(SceneNode& node) {
    return node.IsAlphaOverridden() ? node.EffectiveAlpha() : node.BaseAlpha();
}

Eigen::Vector3f CurrentImageColor(SceneNode& node) {
    return node.IsColorOverridden() ? node.Color() : node.BaseColor();
}

void ApplyImageColor(Scene& scene, ref<str> key, const Json& property,
                     const SceneNode* owner = nullptr) {
    auto bindings = owner ? scene.ImageColorUserBindings(key, owner->Identity())
                          : scene.ImageColorUserBindings(key);
    if (bindings.is_empty()) return;
    auto coerced = CoerceUserPropertyValue(property);
    if (! coerced.ok || coerced.value.size() < usize(3)) return;

    Eigen::Vector3f color { coerced.value[usize()],
                            coerced.value[usize(1)],
                            coerced.value[usize(2)] };
    for (usize binding_index {}; binding_index < bindings.len(); ++binding_index) {
        const auto& binding = bindings[binding_index];
        SceneNode&  node    = *binding.node;
        node.SetColor(color);
        array<float, 3> color3 { color.x(), color.y(), color.z() };
        for (usize material_index {}; material_index < binding.materials.len(); ++material_index) {
            const auto& material = binding.materials[material_index];
            if (! material) continue;
            const bool      has_user_alpha = ! material->customShader.OwnsParameter(G_USERALPHA) &&
                                             MaterialHasUniform(*material, G_USERALPHA);
            const float     alpha = has_user_alpha ? node.BaseAlpha() : CurrentImageAlpha(node);
            array<float, 4> color4 { color.x(), color.y(), color.z(), alpha };
            if (MaterialHasUniform(*material, G_COLOR4))
                scene.SetMaterialShaderValue(*material, G_COLOR4, color4);
            if (MaterialHasUniform(*material, G_COLOR))
                scene.SetMaterialShaderValue(*material, G_COLOR, color3);
        }
    }
}

void ApplyImageAlpha(Scene& scene, ref<str> key, const Json& property,
                     const SceneNode* owner = nullptr) {
    auto bindings = owner ? scene.ImageAlphaUserBindings(key, owner->Identity())
                          : scene.ImageAlphaUserBindings(key);
    if (bindings.is_empty()) return;
    auto coerced = CoerceUserPropertyValue(property);
    if (! coerced.ok || coerced.value.size() < usize(1)) return;

    const float alpha = rstd::cmp::min(1.0f, rstd::cmp::max(0.0f, coerced.value[usize()]));
    for (usize binding_index {}; binding_index < bindings.len(); ++binding_index) {
        const auto& binding = bindings[binding_index];
        SceneNode&  node    = *binding.node;
        node.SetUserAlpha(alpha);
        auto            color = CurrentImageColor(node);
        array<float, 4> color4 { color.x(), color.y(), color.z(), alpha };
        for (usize material_index {}; material_index < binding.materials.len(); ++material_index) {
            const auto& material = binding.materials[material_index];
            if (! material) continue;
            const bool has_user_alpha = ! material->customShader.OwnsParameter(G_USERALPHA) &&
                                        MaterialHasUniform(*material, G_USERALPHA);
            if (has_user_alpha) scene.SetMaterialShaderValue(*material, G_USERALPHA, alpha);
            if (MaterialHasUniform(*material, G_ALPHA))
                scene.SetMaterialShaderValue(*material, G_ALPHA, alpha);
            if (! has_user_alpha && MaterialHasUniform(*material, G_COLOR4))
                scene.SetMaterialShaderValue(*material, G_COLOR4, color4);
        }
    }
}

void ApplyParticles(Scene& scene, ref<str> key, const Json& property) {
    auto controls = scene.ParticleOverrideBindings(key);
    if (controls.is_empty()) return;
    auto coerced = CoerceUserPropertyValue(property);
    if (! coerced.ok) return;
    auto values = slice<float>::from_raw_parts(coerced.value.data(), coerced.value.size());
    for (usize index {}; index < controls.len(); ++index) controls[index]->Apply(values);
}

void ApplySoundVolume(Scene& scene, ref<str> key, const Json& property) {
    auto controls = scene.SoundVolumeBindings(key);
    if (controls.is_empty()) return;
    auto value = ResolveSceneUserPropertyScalar(property);
    if (value.is_none()) return;
    const float volume = rstd::cmp::min(1.0f, rstd::cmp::max(0.0f, *value));
    for (usize index {}; index < controls.len(); ++index) controls[index]->SetVolume(volume);
}

SceneUserPropertyMutation ApplyNativeBindings(Scene& scene, ref<str> key, const Json& property,
                                              bool initial = false) {
    SceneUserPropertyMutation mutation;
    mutation.diagnostics_changed = ! scene.ShaderComboUserBindings(key).is_empty();
    scene.ApplyUserLightVisibilityBindings(key, property);
    mutation.clear_color = ApplyClear(scene, key, property);
    ApplyShaderUniforms(scene, key, property);
    mutation.texture_materials = ApplyTextureProperty(scene, key, property);
    mutation.graph_changed     = ApplyShaderCombos(scene, key, property);
    ApplyImageColor(scene, key, property);
    ApplyImageAlpha(scene, key, property);
    scene.ApplyUserTextBindings(key, property);
    ApplyParticles(scene, key, property);
    ApplySoundVolume(scene, key, property);
    scene.ApplyUserPropertyBindings(key, property);
    scene.ApplyUserCameraPathVisibilityBindings(key, property);
    mutation.graph_changed =
        scene.ApplyUserNodeVisibilityBindings(key, property, initial) || mutation.graph_changed;
    mutation.graph_changed =
        scene.ApplyUserImageEffectVisibilityBindings(key, property) || mutation.graph_changed;
    mutation.graph_changed =
        scene.ApplyUserPostProcessBindings(key, property) || mutation.graph_changed;
    return mutation;
}

} // namespace

void SceneUserPropertyApplier::ApplyImageBinding(Scene& scene, const SceneNode& owner, ref<str> key,
                                                 const Json& property) {
    ApplyImageColor(scene, key, property, rstd::addressof(owner));
    ApplyImageAlpha(scene, key, property, rstd::addressof(owner));
}

ref<str> CanonicalSceneUserPropertyKey(ref<str> key) {
    return key == kWaywallenSchemeColorKey ? kSchemeColorKey : key;
}

Option<float> ResolveSceneUserPropertyScalar(const Json& property) {
    auto coerced = CoerceUserPropertyValue(property);
    if (! coerced.ok || coerced.value.size() < usize(1)) return None();
    return Some(coerced.value[usize()]);
}

Option<array<float, 3>> ResolveSceneUserPropertyScale(const Json&     property,
                                                      array<float, 3> current) {
    auto coerced = CoerceUserPropertyValue(property);
    if (! coerced.ok || coerced.value.size() < usize(1)) return None();
    if (coerced.value.size() >= usize(3)) {
        const float x = coerced.value[usize(0)];
        const float y = coerced.value[usize(1)];
        const float z = coerced.value[usize(2)];
        if (! f32(x).is_finite() || ! f32(y).is_finite() || ! f32(z).is_finite()) return None();
        return Some(array<float, 3> { x, y, z });
    }
    if (coerced.value.size() == usize(2)) {
        const float x = coerced.value[usize(0)];
        const float y = coerced.value[usize(1)];
        if (! f32(x).is_finite() || ! f32(y).is_finite()) return None();
        return Some(array<float, 3> { x, y, current[usize(2)] });
    }
    const float s = coerced.value[usize(0)];
    if (! f32(s).is_finite()) return None();
    return Some(array<float, 3> { s, s, s });
}

Option<array<float, 3>> ResolveSceneUserPropertyColor(const Json& property) {
    auto coerced = CoerceUserPropertyValue(property);
    if (! coerced.ok || coerced.value.size() < usize(3)) return None();
    auto clamp01 = [](float value) {
        return rstd::cmp::min(1.0f, rstd::cmp::max(0.0f, value));
    };
    return Some(array<float, 3> { clamp01(coerced.value[usize()]),
                                  clamp01(coerced.value[usize(1)]),
                                  clamp01(coerced.value[usize(2)]) });
}

SceneUserPropertyMutation SceneUserPropertyApplier::Apply(Scene& scene, ref<str> raw_key,
                                                          const Json& property) {
    auto key     = CanonicalSceneUserPropertyKey(raw_key);
    auto payload = property.clone();
    EnsureSceneUserPropertyState(scene).Set(key, payload);
    // Scripts run after the bindings: a field bound to a property may also have an
    // applyUserProperties handler that decides the final value (e.g. inverting a bool).
    auto mutation = ApplyNativeBindings(scene, key, payload);
    script::SetSceneUserProperty(scene, key, payload);
    return mutation;
}

SceneUserPropertyMutation
SceneUserPropertyApplier::ApplyInitialBindings(Scene& scene, const rstd::json::Map& properties) {
    SceneUserPropertyMutation result;
    properties.iter().for_each([&](auto entry) {
        auto [key, property] = entry;
        // Scripts already ran while parsing; keep what they decided.
        auto mutation = ApplyNativeBindings(
            scene, CanonicalSceneUserPropertyKey(key->as_str()), *property, true);
        result.graph_changed |= mutation.graph_changed;
        result.diagnostics_changed |= mutation.diagnostics_changed;
        if (mutation.clear_color.is_some()) result.clear_color = mutation.clear_color;
        for (auto material : mutation.texture_materials) {
            PushUniqueMaterial(result.texture_materials, material);
        }
    });
    return result;
}

Vec<SceneMaterialId> SceneUserPropertyApplier::ApplyTexture(Scene& scene, ref<str> raw_key,
                                                            const Json& property) {
    return ApplyTextureProperty(scene, CanonicalSceneUserPropertyKey(raw_key), property);
}

Vec<SceneUserPropertyDiagnostic> CollectSceneUserPropertyDiagnostics(const Scene& scene,
                                                                     ref<str>     raw_key) {
    Vec<SceneUserPropertyDiagnostic> out;
    auto                             key         = CanonicalSceneUserPropertyKey(raw_key);
    auto                             diagnostics = scene.UserPropertyDiagnostics();
    for (usize index {}; index < diagnostics.len(); ++index) {
        const auto& diagnostic = diagnostics[index];
        if (diagnostic.key == key) out.push(diagnostic.Clone());
    }
    return out;
}

} // namespace owe
