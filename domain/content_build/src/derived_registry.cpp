// The registry capabilities add their derived steps to (content_build.h, "derived steps a capability
// supplies"), and what a manifest asks for that no step of this build reads.
#include <core/base/assert.h>
#include <core/json/json.h>
#include <domain/content_build/content_build.h>
#include <foundation/io/vfs.h>

#include <algorithm>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace engine::content_build {

namespace {

// The manifest's own array, which `read_manifest` reads.
constexpr std::string_view k_meshes = "meshes";

}  // namespace

DerivedStepRegistry& DerivedStepRegistry::global() {
  // A function-local static, so a registrar in another translation unit's static initialization
  // finds it constructed whatever the order the linker put them in.
  static DerivedStepRegistry registry;
  return registry;
}

bool DerivedStepRegistry::add(const DerivedStep& step) noexcept {
  if (step.name == nullptr || step.name[0] == '\0' || step.manifest_array == nullptr ||
      step.manifest_array[0] == '\0' || step.accepts == nullptr || step.build_key == nullptr ||
      step.cache_path == nullptr || step.identity == nullptr || step.build == nullptr) {
    return false;
  }
  const std::string_view name(step.name);
  const std::string_view array(step.manifest_array);
  if (array == k_meshes) return false;
  for (const DerivedStep* held : steps_) {
    if (held == &step) return true;
    if (name == held->name || array == held->manifest_array) return false;
  }
  steps_.push_back(&step);
  std::sort(steps_.begin(), steps_.end(), [](const DerivedStep* a, const DerivedStep* b) {
    return std::string_view(a->name) < std::string_view(b->name);
  });
  return true;
}

std::span<const DerivedStep* const> derived_steps() noexcept {
  return DerivedStepRegistry::global().steps();
}

DerivedStepRegistrar::DerivedStepRegistrar(const DerivedStep& step) noexcept {
  ENGINE_VERIFY(DerivedStepRegistry::global().add(step),
                "content_build: a derived step with no name, manifest array or function, or a "
                "second one under a name or an array another holds");
}

Vector<Diagnostic> unbuilt_step_arrays(const std::string& manifest) {
  Vector<Diagnostic> out;
  std::string text;
  if (io::read_file(manifest, text) != io::Status::Ok) return out;
  JsonValue document;
  if (!parse_json(text, document).ok || !document.is_object()) return out;
  for (const auto& [key, value] : document.as_object()) {
    if (!value.is_array() || value.size() == 0) continue;
    const std::string_view array(key);
    bool read = array == k_meshes;
    for (const DerivedStep* step : derived_steps())
      read = read || array == step->manifest_array;
    if (read) continue;
    Diagnostic warning;
    warning.rule = k_rule_step_not_built;
    warning.message = "the manifest's \"" + std::string(array) +
                      "\" are not built: this build has no step that reads them (a step comes "
                      "with the capability it belongs to)";
    out.push_back(std::move(warning));
  }
  return out;
}

}  // namespace engine::content_build
