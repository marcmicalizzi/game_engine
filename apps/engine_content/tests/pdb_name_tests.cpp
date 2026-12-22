// What a linked app says of its PDB (roadmap T315; cmake/EngineBuildStamp.cmake): an optimized MSVC
// link names it by file name, so the image's PDB record does not name the checkout it was linked in
// (docs/ci/gate.md, "What the bytes are in practice"). The case reads the engine-content
// executable this build linked, from the file, and starts nothing. One app stands for all of them:
// the option is the stamp library's usage requirement, which engine_app() gives every app. It is
// here because the merge gate runs this app's tests in msvc-release, where the option applies, and
// because they open no device.
//
// Windows only: an ELF names no PDB, and a build there compiles no case rather than one that passes
// having checked nothing.
#if defined(_WIN32)

#include <foundation/io/vfs.h>

#include <doctest/doctest.h>
#include <test_paths.h>

#include <string>
#include <vector>

using namespace engine;

namespace {

// `size` little-endian bytes at `at`, or 0 with `ok` cleared when they are not inside the image.
u64 read_le(const std::string& image, u64 at, u32 size, bool& ok) {
  if (at > image.size() || size > image.size() - at) {
    ok = false;
    return 0;
  }
  u64 value = 0;
  for (u32 i = 0; i < size; ++i)
    value |= static_cast<u64>(static_cast<unsigned char>(image[static_cast<size_t>(at + i)]))
             << (8u * i);
  return value;
}

// The PDB name of every CodeView record in a PE32+ image's debug directory, as the linker wrote it.
// The headers and the directory are laid out as Microsoft's "PE Format" page gives them; the record
// is 'RSDS', a 16-byte GUID, a 4-byte age, then the name, NUL-terminated, which is how the gate's
// digest reads it too (tools/lib/Gate.psm1, Get-BinaryDigest). `error` says what did not hold.
std::vector<std::string> recorded_pdb_names(const std::string& image, std::string& error) {
  std::vector<std::string> names;
  bool ok = true;
  const u64 pe = read_le(image, 0x3C, 4, ok);
  if (!ok || image.compare(0, 2, "MZ") != 0 || read_le(image, pe, 4, ok) != 0x00004550u || !ok) {
    error = "not a PE image";
    return names;
  }
  const u64 section_count = read_le(image, pe + 6, 2, ok);
  const u64 optional_size = read_le(image, pe + 20, 2, ok);
  const u64 optional = pe + 24;
  const u64 magic = read_le(image, optional, 2, ok);
  const u64 directory_count = read_le(image, optional + 108, 4, ok);
  if (!ok || magic != 0x20Bu || directory_count < 7) {
    error = "not a PE32+ image with a debug directory entry";
    return names;
  }
  const u64 debug_rva = read_le(image, optional + 112 + 8 * 6, 4, ok);
  const u64 debug_size = read_le(image, optional + 112 + 8 * 6 + 4, 4, ok);

  // The directory is named by its RVA; the section that backs it says where that is in the file.
  u64 directory = 0;
  for (u64 s = 0; s < section_count; ++s) {
    const u64 header = optional + optional_size + 40 * s;
    const u64 address = read_le(image, header + 12, 4, ok);
    const u64 raw_size = read_le(image, header + 16, 4, ok);
    const u64 raw = read_le(image, header + 20, 4, ok);
    if (debug_rva >= address && debug_rva + debug_size <= address + raw_size)
      directory = raw + (debug_rva - address);
  }
  if (!ok || debug_size < 28 || directory == 0) {
    error = "the debug directory is in no section of the file";
    return names;
  }

  for (u64 e = 0; e + 28 <= debug_size; e += 28) {
    const u64 type = read_le(image, directory + e + 12, 4, ok);
    const u64 size = read_le(image, directory + e + 16, 4, ok);
    const u64 record = read_le(image, directory + e + 24, 4, ok);
    if (type != 2) continue;  // IMAGE_DEBUG_TYPE_CODEVIEW
    if (!ok || size < 25 || record > image.size() || size > image.size() - record ||
        image.compare(static_cast<size_t>(record), 4, "RSDS") != 0) {
      error = "a CodeView entry that is no RSDS record inside the file";
      return names;
    }
    const std::string text =
        image.substr(static_cast<size_t>(record + 24), static_cast<size_t>(size - 24));
    names.push_back(text.substr(0, text.find('\0')));
  }
  if (!ok) error = "the debug directory runs past the end of the file";
  return names;
}

}  // namespace

TEST_CASE("engine-content: an optimized link names its PDB by file name (T315)") {
  const std::string exe = test::app_path(ENGINE_APP_PATH);
  std::string image;
  REQUIRE(io::read_file(exe, image) == io::Status::Ok);

  std::string error;
  const std::vector<std::string> names = recorded_pdb_names(image, error);
  REQUIRE_MESSAGE(error.empty(), error);
  // Every preset links with debug information, so a link that recorded no PDB is a failure and not
  // a pass with nothing to look at.
  REQUIRE(names.size() == 1);
  const std::string& name = names[0];

  // In every configuration the record names this app's PDB, which also shows that the reader read
  // the right bytes where the rule below does not apply.
  const size_t cut = name.find_last_of("/\\:");
  const std::string file = cut == std::string::npos ? name : name.substr(cut + 1);
  CHECK(file == "engine-content.pdb");

#if defined(_MSC_VER) && !defined(__clang__) && defined(NDEBUG)
  CHECK_MESSAGE(cut == std::string::npos, "the image names a path, not a file: " << name);
#else
  MESSAGE("a debug link keeps the PDB's full path, so the bare name is not checked here: " << name);
#endif
}

#endif  // defined(_WIN32)
