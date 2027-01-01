#include <core/log/log.h>
#include <foundation/webview/webview.h>

// The library's C API only: its implementation is compiled once, as third-party code, into
// engine_webview_core (cmake/EngineWebview.cmake), which catches its own exceptions at this API.
#define WEBVIEW_HEADER
#include <webview/webview.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
// `interface` and the COM base types, which WIN32_LEAN_AND_MEAN leaves out and the header below
// needs first: kept in a block of its own, so the include sorter does not put it after.
#include <objbase.h>

// The runtime's controller interface, for `focus()`: the SDK's MIDL header, the same one the
// library's implementation is built with (cmake/EngineWebview.cmake), declarations only.
#include <WebView2.h>
#endif

#include <string>

namespace engine::webview {

ENGINE_LOG_CATEGORY_DEFINE(log_webview, "webview");

namespace {

#if defined(_WIN32)
constexpr const wchar_t* k_profile_variable = L"WEBVIEW2_USER_DATA_FOLDER";
constexpr const wchar_t* k_arguments_variable = L"WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS";
#endif

#if defined(_WIN32)
// Microsoft's documented detection of the Evergreen WebView2 runtime: its client key's `pv` value,
// machine-wide (the 32-bit view on 64-bit Windows) or for the user, present and not 0.0.0.0.
bool runtime_version(std::string& out) {
  static constexpr const wchar_t* k_client =
      L"\\Microsoft\\EdgeUpdate\\Clients\\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}";
  struct Place {
    HKEY root;
    const wchar_t* prefix;
  };
  const Place places[] = {{HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node"},
                          {HKEY_LOCAL_MACHINE, L"SOFTWARE"},
                          {HKEY_CURRENT_USER, L"Software"}};
  for (const Place& place : places) {
    std::wstring key = place.prefix;
    key += k_client;
    wchar_t value[64] = {};
    DWORD bytes = sizeof(value);
    if (RegGetValueW(place.root, key.c_str(), L"pv", RRF_RT_REG_SZ, nullptr, value, &bytes) !=
        ERROR_SUCCESS)
      continue;
    std::string version;
    for (const wchar_t* c = value; *c != 0; ++c)
      version.push_back(static_cast<char>(*c & 0x7f));
    if (version.empty() || version == "0.0.0.0") continue;
    out = version;
    return true;
  }
  return false;
}

// **What a refused `webview_create` leaves behind, taken down** (webview.md, "A view the runtime
// refuses"). The library's Windows engine makes two windows in its constructor, a child of the
// parent (class `webview_widget`) and a message-only one (`webview_message`), each holding the
// engine's address, and only then asks the runtime for the view; when the runtime refuses, the
// constructor throws, the engine's memory is freed and neither window is destroyed (its
// destructor, which destroys them, does not run for an object that was never made). The widget
// is then a child of the caller's window whose procedure writes through that address at its
// WM_DESTROY, which the parent's own destruction sends: a write to freed memory, in every build,
// reported by AddressSanitizer on a hosted runner (roadmap T385). So the windows of those two
// classes this thread has are listed before the call, and after a refusal the ones that were not
// there are emptied of the address, which the library's procedures read as "not mine" and leave
// to the default procedure, and destroyed.
struct LibraryWindows {
  static constexpr usize k_capacity = 32;
  HWND at[k_capacity] = {};
  usize count = 0;
  bool whole = true;  // false: more than it holds, so "was not there before" cannot be said

  void add(HWND window) noexcept {
    if (count < k_capacity)
      at[count++] = window;
    else
      whole = false;
  }
  bool holds(HWND window) const noexcept {
    for (usize i = 0; i < count; ++i)
      if (at[i] == window) return true;
    return false;
  }
};

void list_library_windows(HWND parent, LibraryWindows& out) noexcept {
  const DWORD thread = GetCurrentThreadId();
  HWND widget = FindWindowExW(parent, nullptr, L"webview_widget", nullptr);
  while (widget != nullptr) {
    if (GetWindowThreadProcessId(widget, nullptr) == thread) out.add(widget);
    widget = FindWindowExW(parent, widget, L"webview_widget", nullptr);
  }
  // Message-only windows are found across processes; another's is not this call's.
  HWND message = FindWindowExW(HWND_MESSAGE, nullptr, L"webview_message", nullptr);
  while (message != nullptr) {
    if (GetWindowThreadProcessId(message, nullptr) == thread) out.add(message);
    message = FindWindowExW(HWND_MESSAGE, message, L"webview_message", nullptr);
  }
}

void destroy_orphaned_library_windows(HWND parent, const LibraryWindows& before) noexcept {
  LibraryWindows after;
  list_library_windows(parent, after);
  if (!before.whole || !after.whole) return;
  for (usize i = 0; i < after.count; ++i) {
    if (before.holds(after.at[i])) continue;
    SetWindowLongPtrW(after.at[i], GWLP_USERDATA, 0);
    DestroyWindow(after.at[i]);
  }
}
#endif

}  // namespace

bool runtime_available(std::string* why) {
#if defined(_WIN32)
  std::string version;
  if (runtime_version(version)) return true;
  if (why != nullptr)
    *why = "the Edge WebView2 runtime is not installed (no registered version under EdgeUpdate)";
  return false;
#else
  if (why != nullptr) *why = "this build has no web view backend on this platform";
  return false;
#endif
}

bool Webview::create(void* parent, const WebviewOptions& options, std::string* error) {
  destroy();
  std::string why;
  if (!runtime_available(&why)) {
    if (error != nullptr) *error = why;
    return false;
  }
  if (parent == nullptr) {
    if (error != nullptr) *error = "a web view needs a parent window";
    return false;
  }
#if defined(_WIN32)
  // The profile's folder: the runtime reads WEBVIEW2_USER_DATA_FOLDER when it makes the view's
  // environment and prefers it to the folder webview/webview passes (%APPDATA%\<exe>, shared by
  // every instance), so it is set for exactly as long as the view takes to make and put back.
  std::wstring previous;
  bool had_previous = false;
  std::wstring profile;
  if (!options.profile_dir.empty()) {
    const int n = MultiByteToWideChar(CP_UTF8, 0, options.profile_dir.c_str(), -1, nullptr, 0);
    profile.resize(n > 0 ? static_cast<usize>(n) : 0);
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, options.profile_dir.c_str(), -1, profile.data(), n);
    while (!profile.empty() && profile.back() == L'\0')
      profile.pop_back();
    wchar_t old[4096];
    const DWORD got = GetEnvironmentVariableW(k_profile_variable, old, 4096);
    had_previous = got > 0 && got < 4096;
    if (had_previous) previous.assign(old, got);
    (void)CreateDirectoryW(profile.c_str(), nullptr);  // the runtime makes what is below it
    SetEnvironmentVariableW(k_profile_variable, profile.c_str());
  }
  // The browser's arguments the same way, after any the environment already gives it.
  std::wstring previous_arguments;
  bool had_arguments = false;
  if (!options.browser_arguments.empty()) {
    const int n =
        MultiByteToWideChar(CP_UTF8, 0, options.browser_arguments.c_str(), -1, nullptr, 0);
    std::wstring arguments(n > 0 ? static_cast<usize>(n) : 0, L'\0');
    if (n > 0)
      MultiByteToWideChar(CP_UTF8, 0, options.browser_arguments.c_str(), -1, arguments.data(), n);
    while (!arguments.empty() && arguments.back() == L'\0')
      arguments.pop_back();
    wchar_t old[4096];
    const DWORD got = GetEnvironmentVariableW(k_arguments_variable, old, 4096);
    had_arguments = got > 0 && got < 4096;
    if (had_arguments) previous_arguments.assign(old, got);
    const std::wstring all = had_arguments ? previous_arguments + L" " + arguments : arguments;
    SetEnvironmentVariableW(k_arguments_variable, all.c_str());
  }
#endif
  // The library takes the parent's HWND itself (or a pointer to one) and makes its own child
  // widget inside it, hidden until it is given a size.
#if defined(_WIN32)
  LibraryWindows before;
  list_library_windows(static_cast<HWND>(parent), before);
#endif
  handle_ = webview_create(options.devtools ? 1 : 0, parent);
#if defined(_WIN32)
  if (handle_ == nullptr) destroy_orphaned_library_windows(static_cast<HWND>(parent), before);
  if (!options.profile_dir.empty())
    SetEnvironmentVariableW(k_profile_variable, had_previous ? previous.c_str() : nullptr);
  if (!options.browser_arguments.empty())
    SetEnvironmentVariableW(k_arguments_variable,
                            had_arguments ? previous_arguments.c_str() : nullptr);
#endif
  if (handle_ == nullptr) {
    if (error != nullptr)
      *error = "the WebView2 runtime refused to make a web view (webview_create failed)";
    return false;
  }
#if defined(_WIN32)
  // The widget is a sibling of whatever else the parent holds (the editor's viewport): clip
  // against them, so where a sibling is above it the sibling's pixels show.
  if (HWND w = static_cast<HWND>(widget()); w != nullptr) {
    SetWindowLongPtrW(w, GWL_STYLE, GetWindowLongPtrW(w, GWL_STYLE) | WS_CLIPSIBLINGS);
  }
#endif
  ENGINE_LOG_INFO(log_webview, "web view created",
                  log::field("profile", options.profile_dir.empty() ? std::string("(library's)")
                                                                    : options.profile_dir));
  return true;
}

bool Webview::focus() noexcept {
  if (handle_ == nullptr) return false;
#if defined(_WIN32)
  auto* controller = static_cast<ICoreWebView2Controller*>(webview_get_native_handle(
      static_cast<webview_t>(handle_), WEBVIEW_NATIVE_HANDLE_KIND_BROWSER_CONTROLLER));
  return controller != nullptr &&
         SUCCEEDED(controller->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC));
#else
  return false;
#endif
}

void Webview::destroy() noexcept {
  if (handle_ == nullptr) return;
  webview_destroy(static_cast<webview_t>(handle_));
  handle_ = nullptr;
}

bool Webview::navigate(const std::string& url) noexcept {
  if (handle_ == nullptr) return false;
  return webview_navigate(static_cast<webview_t>(handle_), url.c_str()) == WEBVIEW_ERROR_OK;
}

void* Webview::widget() const noexcept {
  if (handle_ == nullptr) return nullptr;
  return webview_get_native_handle(static_cast<webview_t>(handle_),
                                   WEBVIEW_NATIVE_HANDLE_KIND_UI_WIDGET);
}

void Webview::set_rect(i32 x, i32 y, u32 width, u32 height) noexcept {
#if defined(_WIN32)
  HWND w = static_cast<HWND>(widget());
  if (w == nullptr) return;
  // The widget resizes the runtime's controller to its client area on WM_SIZE.
  MoveWindow(w, x, y, static_cast<int>(width), static_cast<int>(height), TRUE);
  if (!IsWindowVisible(w)) ShowWindow(w, SW_SHOWNA);
#else
  (void)x;
  (void)y;
  (void)width;
  (void)height;
#endif
}

}  // namespace engine::webview
