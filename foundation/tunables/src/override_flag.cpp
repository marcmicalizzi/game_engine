#include <foundation/tunables/override_flag.h>
#include <foundation/tunables/tunables.h>

namespace engine::tunables {

void add_override_flag(std::string& overrides, std::string_view value) {
  if (!overrides.empty()) overrides.push_back(',');
  overrides.append(value);
}

bool apply_override_flags(const char* program, std::string_view overrides, std::FILE* err) {
  std::string problem;
  if (apply_overrides(overrides, &problem)) return true;
  std::fprintf(err, "%s: --tunable: %s\n", program, problem.c_str());
  return false;
}

}  // namespace engine::tunables
