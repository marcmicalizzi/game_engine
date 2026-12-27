#include <core/json/json_value.h>
#include <core/schema/json_reflect.h>
#include <core/schema/type_info.h>
#include <domain/protocol/paths.h>
#include <domain/protocol/record_paths.h>

#include <string>

namespace engine::protocol {

namespace {

void add(void* context, std::string_view where, std::string_view path) {
  StoredPath& p = static_cast<Vector<StoredPath>*>(context)->emplace_back();
  p.field = std::string(where);
  p.path = std::string(path);
}

std::string hex_of(doc::ObjectId id) {
  char text[33];
  id.to_hex(text);
  return std::string(text);
}

// The record's type as this build knows it, when any field of it can hold a path: the fields are
// walked in its declaration order, so the first path refused is the same one whatever order the
// properties are held in.
const schema::TypeInfo* path_type(std::string_view type) noexcept {
  const schema::TypeInfo* info = schema::Registry::global().resolve(type);
  return info != nullptr && schema::has_path_fields(*info) ? info : nullptr;
}

}  // namespace

bool holds_stored_paths(std::string_view type) noexcept { return path_type(type) != nullptr; }

void stored_paths(const doc::ResolvedObject& object, Vector<StoredPath>& out) {
  out.clear();
  if (object.deleted) return;
  const schema::TypeInfo* type = path_type(object.type);
  if (type == nullptr) return;
  const schema::PathVisitor visitor{&add, &out};
  for (const schema::FieldInfo& field : type->fields) {
    const JsonValue* const* found = object.properties.find_value(std::string_view(field.name));
    if (found != nullptr) schema::visit_path_field(*type, field.name, **found, visitor);
  }
}

void stored_paths(const doc::ObjectRecord& own, std::string_view composed_type,
                  Vector<StoredPath>& out) {
  out.clear();
  if (own.deleted) return;
  const schema::TypeInfo* type =
      path_type(!own.type.empty() ? std::string_view(own.type) : composed_type);
  if (type == nullptr) return;
  const schema::PathVisitor visitor{&add, &out};
  for (const schema::FieldInfo& field : type->fields) {
    const JsonValue* found = own.properties.find_value(std::string_view(field.name));
    if (found != nullptr) schema::visit_path_field(*type, field.name, *found, visitor);
  }
}

namespace {

bool check_paths(const io::Roots* roots, doc::ObjectId id, std::string_view document_dir,
                 const Vector<StoredPath>& paths, RpcError& error) {
  for (const StoredPath& p : paths) {
    io::Admitted admitted;
    io::Refusal why = io::Refusal::none;
    const bool ok = roots != nullptr
                        ? io::admit_stored_path(*roots, p.path, document_dir, admitted, why)
                        : io::check_stored_path_form(p.path) == io::Refusal::none;
    if (ok) continue;
    error = path_not_found(p.field, p.path, io::Access::read);
    error.data.set("object", JsonValue(hex_of(id)));
    return false;
  }
  return true;
}

}  // namespace

bool check_stored_paths(const io::Roots* roots, const doc::Document& document, u32 layer,
                        std::span<const doc::ObjectId> ids, std::string_view document_dir,
                        RpcError& error) {
  Vector<StoredPath> paths;
  for (const doc::ObjectId id : ids) {
    if (id.is_null()) continue;
    // The composed record: what every reader opens.
    doc::ResolvedObject object;
    const bool defined = document.resolve(id, object);
    if (defined) {
      stored_paths(object, paths);
      if (!check_paths(roots, id, document_dir, paths, error)) return false;
    }
    // The record in the layer the command wrote, which a stronger layer may hide from the composed
    // one: what that layer's file is saved, journaled and checkpointed with (T174).
    if (layer >= document.layer_count()) continue;
    const doc::ObjectRecord* own = document.layer(layer).find(id);
    if (own == nullptr || own->deleted) continue;
    stored_paths(*own, object.type, paths);
    if (!check_paths(roots, id, document_dir, paths, error)) return false;
  }
  return true;
}

}  // namespace engine::protocol
