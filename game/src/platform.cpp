#include "platform.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <sstream>
#include <string>
#include <string_view>

#if defined(_WIN32)
#include <windows.h>
#include <shellscalingapi.h>
#else
#include <fstream>

#include <spawn.h>
#include <unistd.h>

#include <SDL3/SDL.h>
#include <imgui.h>
#endif

#include <format>

#include <rex/platform/file.h>
#include <rex/logging/logger.h>

#include "active_log.h"
#include "crash_dump.h"
#include "crash_report.h"
#include "dpi.h"
#include "log_path.h"
#include "renderer_setting.h"
#include "session_log.h"
#include "setting_access.h"

namespace crackdown {
namespace {

#if defined(_WIN32)
constexpr char kGraphicsUnavailableText[] =
    "The graphics system could not start. Crackdown needs a graphics driver with Direct3D 12. Update the driver and "
    "start the game again. The log folder next to the program has the details.";
#else
constexpr char kGraphicsUnavailableText[] =
    "The graphics system could not start. Crackdown needs a working Vulkan graphics driver, such as Mesa (AMD and "
    "Intel) or the NVIDIA driver. Install or update it and start the game again. The log folder next to the "
    "AppImage has the details.";
#endif

#if defined(_WIN32)

BOOL CALLBACK AddMonitor(HMONITOR monitor, HDC, LPRECT, LPARAM user) {
  MONITORINFO info{};
  info.cbSize = sizeof(info);
  if (!GetMonitorInfoW(monitor, &info)) {
    return TRUE;
  }
  MonitorInfo found;
  found.left = info.rcMonitor.left;
  found.top = info.rcMonitor.top;
  found.width = info.rcMonitor.right - info.rcMonitor.left;
  found.height = info.rcMonitor.bottom - info.rcMonitor.top;
  found.work_left = info.rcWork.left;
  found.work_top = info.rcWork.top;
  found.work_width = info.rcWork.right - info.rcWork.left;
  found.work_height = info.rcWork.bottom - info.rcWork.top;
  found.primary = (info.dwFlags & MONITORINFOF_PRIMARY) != 0;
  UINT dpi_x = 0;
  UINT dpi_y = 0;
  if (SUCCEEDED(GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &dpi_x, &dpi_y))) {
    found.scale = DpiScaleFromDpi(dpi_x);
  }
  reinterpret_cast<std::vector<MonitorInfo>*>(user)->push_back(found);
  return TRUE;
}

PreShowPlan g_plan;
WindowPlacement g_saved;
HHOOK g_hook = nullptr;
std::optional<PreShowResult> g_result;
bool g_pre_show_cloak = false;
std::atomic<bool> g_error_ui_active{false};

using DwmSetWindowAttributeFn = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);

DwmSetWindowAttributeFn LoadDwmSetWindowAttribute() {
  static const DwmSetWindowAttributeFn fn = []() -> DwmSetWindowAttributeFn {
    if (HMODULE dll = LoadLibraryExW(L"dwmapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {
      if (FARPROC proc = GetProcAddress(dll, "DwmSetWindowAttribute")) {
        return reinterpret_cast<DwmSetWindowAttributeFn>(reinterpret_cast<void*>(proc));
      }
    }
    return nullptr;
  }();
  return fn;
}

void ApplyDwmCloak(HWND hwnd, bool cloaked) {
  if (!hwnd || !IsWindow(hwnd)) {
    return;
  }
  if (const auto set_attr = LoadDwmSetWindowAttribute()) {
    constexpr DWORD kDwmwaCloak = 13;
    const BOOL value = cloaked ? TRUE : FALSE;
    set_attr(hwnd, kDwmwaCloak, &value, sizeof(value));
  }
}

void ApplyDwmDarkFrame(HWND hwnd) {
  if (!hwnd || !IsWindow(hwnd)) {
    return;
  }
  if (const auto set_attr = LoadDwmSetWindowAttribute()) {
    constexpr DWORD kDwmwaUseImmersiveDarkMode = 20;
    const BOOL enabled = TRUE;
    set_attr(hwnd, kDwmwaUseImmersiveDarkMode, &enabled, sizeof(enabled));
  }
}

static_assert(kHandoffShowCommand == SW_SHOWNORMAL);

// Moving onto a display of another scale makes SDL keep the client size and take only the suggested origin; the
// second call lands once the window already has the target display's scale.
void SetWindowRectAcrossDpi(HWND window, const Rect& rect) {
  for (int pass = 0; pass < 2; ++pass) {
    SetWindowPos(window, nullptr, rect.left, rect.top, rect.width(), rect.height(), SWP_NOZORDER | SWP_NOACTIVATE);
  }
}

LRESULT CALLBACK PreShowProc(int code, WPARAM wparam, LPARAM lparam) {
  const auto* message = reinterpret_cast<const CWPSTRUCT*>(lparam);
  if (code == HC_ACTION && message->message == WM_SHOWWINDOW && message->wParam && message->lParam == 0 &&
      !GetParent(message->hwnd) && !g_result) {
    HHOOK hook = g_hook;
    g_hook = nullptr;
    const HWND window = message->hwnd;
    ApplyDwmDarkFrame(window);
    if (g_pre_show_cloak) {
      ApplyDwmCloak(window, true);
      g_pre_show_cloak = false;
    }
    RECT before;
    GetWindowRect(window, &before);
    g_result = PreShowResult{{{before.left, before.top, before.right, before.bottom}, false}, g_saved};
    if (g_plan.normal) {
      SetWindowRectAcrossDpi(window, *g_plan.normal);
    }
    if (g_plan.maximized) {
      ShowWindow(window, SW_MAXIMIZE);
    }
    UnhookWindowsHookEx(hook);
    return 0;
  }
  return CallNextHookEx(g_hook, code, wparam, lparam);
}

#else

constexpr char kApplicationId[] = "io.github.saulob.crackdown";
constexpr char kIconName[] = "crackdown.png";

struct FontFamily {
  const char* regular;
  const char* semibold;
  const char* bold;
};
// The first family whose regular face exists wins.
constexpr FontFamily kFontFamilies[] = {
    {"/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf", "/usr/share/fonts/truetype/noto/NotoSans-SemiBold.ttf",
     "/usr/share/fonts/truetype/noto/NotoSans-Bold.ttf"},
    {"/usr/share/fonts/noto/NotoSans-Regular.ttf", "/usr/share/fonts/noto/NotoSans-SemiBold.ttf",
     "/usr/share/fonts/noto/NotoSans-Bold.ttf"},
    {"/usr/share/fonts/google-noto/NotoSans-Regular.ttf", "/usr/share/fonts/google-noto/NotoSans-SemiBold.ttf",
     "/usr/share/fonts/google-noto/NotoSans-Bold.ttf"},
    {"/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", nullptr, "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf"},
    {"/usr/share/fonts/TTF/DejaVuSans.ttf", nullptr, "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf"},
    {"/usr/share/fonts/dejavu/DejaVuSans.ttf", nullptr, "/usr/share/fonts/dejavu/DejaVuSans-Bold.ttf"},
    {"/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf", nullptr,
     "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf"},
    {"/usr/share/fonts/liberation/LiberationSans-Regular.ttf", nullptr,
     "/usr/share/fonts/liberation/LiberationSans-Bold.ttf"},
};

// ReXGlue's native window handle is empty here, and the launcher is its only window.
SDL_Window* LauncherWindow() {
  int count = 0;
  SDL_Window** windows = SDL_GetWindows(&count);
  SDL_Window* window = windows && count > 0 ? windows[0] : nullptr;
  SDL_free(windows);
  return window;
}

std::filesystem::path IconFile() {
  return rex::platform::GetExecutableFolder() / ".." / "share" / "icons" / "hicolor" / "256x256" / "apps" /
         kIconName;
}

#endif

}  // namespace

std::string Utf8(const std::filesystem::path& path) {
  const std::u8string s = path.u8string();
  return std::string(s.begin(), s.end());
}

std::filesystem::path PathFromUtf8(const std::string& utf8) {
  return std::filesystem::path(std::u8string(utf8.begin(), utf8.end()));
}

std::filesystem::path PortFolder() {
#if !defined(_WIN32)
  // An AppImage runs from a read-only mount that is gone once it exits.
  if (const char* appimage = std::getenv("APPIMAGE"); appimage && *appimage) {
    return std::filesystem::path(appimage).parent_path();
  }
#endif
  return rex::platform::GetExecutableFolder();
}

std::filesystem::path ShippedConfigFile() {
  return rex::platform::GetExecutableFolder() / "crackdown.toml";
}

std::filesystem::path BundledFontFolder() { return rex::platform::GetExecutableFolder() / "fonts"; }

std::filesystem::path NextLogFile(const std::filesystem::path& folder, std::string_view name) {
  std::error_code ec;
  std::filesystem::create_directories(folder, ec);
  if (!std::filesystem::is_directory(folder, ec)) {
    return {};
  }
  const std::string prefix = std::string(name) + "_";
  int last = 0;
  for (const auto& entry : std::filesystem::directory_iterator(folder, ec)) {
    const std::string file = entry.path().filename().string();
    if (file.starts_with(prefix) && file.ends_with(".log")) {
      last = std::max(last, std::atoi(file.c_str() + prefix.size()));
    }
  }
  return folder / std::format("{}{:03d}.log", prefix, last + 1);
}

const char* ArchitectureName() {
#if defined(_M_ARM64) || defined(__aarch64__)
  return "arm64";
#elif defined(_M_X64) || defined(__x86_64__)
  return "x86-64";
#elif defined(_M_IX86) || defined(__i386__)
  return "x86";
#else
  return "unknown";
#endif
}

bool UsesVulkan() {
  return SelectsVulkan(SettingText("gpu"));
}

const char* GraphicsBackendName() {
  return UsesVulkan() ? "Vulkan" : "Direct3D 12";
}

void InstallCrashReports(const std::filesystem::path& log_file) {
  const std::filesystem::path file = log_file.empty() ? ActiveLogFile() : log_file;
  if (file.empty()) {
    REXLOG_WARN("Crash reporting disabled: the current log file could not be resolved");
    return;
  }
  std::error_code ec;
  const std::filesystem::path absolute = std::filesystem::absolute(file, ec);
  InstallCrashReporting(Utf8(ec ? file : absolute).c_str());
  REXLOG_INFO("Crash reporting enabled for current log.");
}

void ShutdownCrashReports() {
#if defined(_WIN32)
  ShutdownCrashDumpSupport();
#endif
}

#if defined(_WIN32)

// SDL builds its display list the same way: the primary display, then EnumDisplayMonitors order.
std::vector<MonitorInfo> ListMonitors() {
  std::vector<MonitorInfo> monitors;
  EnumDisplayMonitors(nullptr, nullptr, AddMonitor, reinterpret_cast<LPARAM>(&monitors));
  std::stable_partition(monitors.begin(), monitors.end(), [](const MonitorInfo& m) { return m.primary; });
  return monitors;
}

#else

// Sizes are SDL window coordinates, the units ReXGlue sizes its window in (logical size times the scale).
std::vector<MonitorInfo> ListMonitors() {
  std::vector<MonitorInfo> monitors;
  int count = 0;
  SDL_DisplayID* displays = SDL_GetDisplays(&count);
  const SDL_DisplayID primary = SDL_GetPrimaryDisplay();
  for (int i = 0; displays && i < count; ++i) {
    MonitorInfo found;
    SDL_Rect bounds{};
    if (SDL_GetDisplayBounds(displays[i], &bounds)) {
      found.left = found.work_left = bounds.x;
      found.top = found.work_top = bounds.y;
      found.width = found.work_width = bounds.w;
      found.height = found.work_height = bounds.h;
    }
    SDL_Rect usable{};
    if (SDL_GetDisplayUsableBounds(displays[i], &usable) && usable.w > 0 && usable.h > 0) {
      found.work_left = usable.x;
      found.work_top = usable.y;
      found.work_width = usable.w;
      found.work_height = usable.h;
    }
    if (const float scale = SDL_GetDisplayContentScale(displays[i]); scale > 0.0f) {
      found.scale = scale;
    }
    // Wayland sizes windows and displays in points; the desktop mode's density converts them to pixels.
    if (const SDL_DisplayMode* mode = SDL_GetDesktopDisplayMode(displays[i]); mode && mode->pixel_density > 0.0f) {
      found.pixel_density = mode->pixel_density;
    }
    found.primary = displays[i] == primary;
    monitors.push_back(found);
  }
  SDL_free(displays);
  return monitors;
}

#endif

MonitorInfo MonitorForSetting(int monitor) {
  const std::vector<MonitorInfo> monitors = ListMonitors();
  if (monitors.empty()) {
    return {};
  }
  if (monitor >= 1 && monitor <= int(monitors.size())) {
    return monitors[size_t(monitor - 1)];
  }
  const auto primary = std::find_if(monitors.begin(), monitors.end(), [](const MonitorInfo& m) { return m.primary; });
  return primary != monitors.end() ? *primary : monitors.front();
}

#if defined(_WIN32)

void ApplyWindowIcon() {}

void SetApplicationId() {}

void ShowFatalMessage(const std::string& text) {
  MessageBoxA(nullptr, text.c_str(), kWindowTitle, MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
}

bool GraphicalSessionAvailable() {
  return true;
}

std::vector<Rect> WorkAreas() {
  std::vector<Rect> areas;
  for (const MonitorInfo& monitor : ListMonitors()) {
    areas.push_back({monitor.work_left, monitor.work_top, monitor.work_left + monitor.work_width,
                     monitor.work_top + monitor.work_height});
  }
  return areas;
}

DpiWindowSize WindowFrameSize(const MonitorInfo& display) {
  RECT rect{0, 0, 0, 0};
  const UINT dpi = UINT(std::lround(double(ValidDpiScale(display.scale)) * kBaseDpi));
  if (!AdjustWindowRectExForDpi(&rect, WS_OVERLAPPEDWINDOW, FALSE, 0, dpi)) {
    return {};
  }
  return {rect.right - rect.left, rect.bottom - rect.top};
}

std::optional<DpiWindowSize> PlaceGameWindow(void* native_handle, int monitor, int client_width, int client_height) {
  const HWND window = static_cast<HWND>(native_handle);
  const MonitorInfo display = MonitorForSetting(monitor);
  if (!window || !IsWindow(window) || display.work_width <= 0 || client_width <= 0 || client_height <= 0) {
    return std::nullopt;
  }
  if (IsZoomed(window) || IsIconic(window)) {
    ShowWindow(window, SW_RESTORE);
  }
  const UINT dpi = UINT(std::lround(double(ValidDpiScale(display.scale)) * kBaseDpi));
  const DWORD style = DWORD(GetWindowLongPtrW(window, GWL_STYLE));
  const DWORD ex_style = DWORD(GetWindowLongPtrW(window, GWL_EXSTYLE));
  RECT frame{0, 0, 0, 0};
  AdjustWindowRectExForDpi(&frame, style, FALSE, ex_style, dpi);
  const DpiWindowSize frame_size{frame.right - frame.left, frame.bottom - frame.top};
  const DpiWindowSize client = FitClientToWorkArea({client_width, client_height},
                                                   {display.work_width, display.work_height}, frame_size);
  const int width = client.width + frame_size.width;
  const int height = client.height + frame_size.height;
  const int left = display.work_left + (display.work_width - width) / 2;
  const int top = std::max(display.work_top, display.work_top + (display.work_height - height) / 2);
  SetWindowRectAcrossDpi(window, {left, top, left + width, top + height});
  return client;
}

std::optional<WindowState> QueryWindowState(void* native_handle) {
  const HWND window = static_cast<HWND>(native_handle);
  RECT rect;
  if (!window || !IsWindow(window) || !GetWindowRect(window, &rect)) {
    return std::nullopt;
  }
  WindowState state;
  state.rect = {rect.left, rect.top, rect.right, rect.bottom};
  state.minimized = IsIconic(window) != FALSE;
  state.maximized = IsZoomed(window) != FALSE;
  if (state.minimized) {
    WINDOWPLACEMENT placement{};
    placement.length = sizeof(placement);
    state.maximized = GetWindowPlacement(window, &placement) && (placement.flags & WPF_RESTORETOMAXIMIZED);
  }
  return state;
}

void ApplyWindowPlacement(void* native_handle, const WindowPlacement& placement) {
  const HWND window = static_cast<HWND>(native_handle);
  if (!window || !IsWindow(window)) {
    return;
  }
  ShowWindow(window, SW_RESTORE);
  SetWindowPos(window, nullptr, placement.normal.left, placement.normal.top, placement.normal.width(),
               placement.normal.height(), SWP_NOZORDER | SWP_NOACTIVATE);
  if (placement.maximized) {
    ShowWindow(window, SW_MAXIMIZE);
  }
}

void SetWindowStartupCloak(void* native_handle, bool cloaked) {
  ApplyDwmCloak(static_cast<HWND>(native_handle), cloaked);
}

void RequestPreShowStartupCloak(bool enable) {
  g_pre_show_cloak = enable;
  if (enable && !g_hook) {
    g_result.reset();
    g_hook = SetWindowsHookExW(WH_CALLWNDPROC, PreShowProc, nullptr, GetCurrentThreadId());
  }
}

void InstallPreShowPlacement(const PreShowPlan& plan, const WindowPlacement& saved) {
  // The startup cloak request may have installed the hook already; the plan still has to reach it.
  g_plan = plan;
  g_saved = saved;
  if (g_hook || (!plan.Needed() && !g_pre_show_cloak)) {
    return;
  }
  g_result.reset();
  g_hook = SetWindowsHookExW(WH_CALLWNDPROC, PreShowProc, nullptr, GetCurrentThreadId());
}

std::optional<PreShowResult> TakePreShowResult() {
  if (g_hook) {
    UnhookWindowsHookEx(g_hook);
    g_hook = nullptr;
  }
  g_pre_show_cloak = false;
  std::optional<PreShowResult> result = g_result;
  g_result.reset();
  return result;
}

void CheckWindowDisplay(void* native_window, int monitor) {
  const HWND hwnd = static_cast<HWND>(native_window);
  const MonitorInfo expected = MonitorForSetting(monitor);
  if (!hwnd || expected.width == 0) {
    return;
  }
  MONITORINFO actual{};
  actual.cbSize = sizeof(actual);
  if (!GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &actual)) {
    return;
  }
  if (actual.rcMonitor.left != expected.left || actual.rcMonitor.top != expected.top) {
    REXLOG_WARN("Window opened on the display at ({}, {}), but monitor setting {} names ({}, {})",
                actual.rcMonitor.left, actual.rcMonitor.top, monitor, expected.left, expected.top);
  }
}

#else

void SetApplicationId() {
  SDL_SetAppMetadataProperty(SDL_PROP_APP_METADATA_IDENTIFIER_STRING, kApplicationId);
}

namespace {

struct Color {
  int r, g, b;
};

constexpr Color kPanel{0x2b, 0x2b, 0x2b};
constexpr Color kText{0xf0, 0xf0, 0xf0};
constexpr int kMessageWidth = 560;
constexpr int kMessageMargin = 16;
constexpr int kMessageLineStep = 20;
constexpr int kMessageColumns = 64;

class SoftwareText {
 public:
  SoftwareText() {
    ImFont* font = atlas_.AddFontDefault();
    baked_ = font->GetFontBaked(font->LegacySize);
    // Loading a glyph rewrites the atlas pixels, so every glyph is loaded before they are read.
    for (ImWchar c = kFirstGlyph; c <= kLastGlyph; ++c) {
      baked_->FindGlyph(c);
    }
    atlas_.GetTexDataAsAlpha8(&pixels_, &width_, &height_);
  }

  int Width(std::string_view text, int scale) const {
    float width = 0.0f;
    for (const char c : text) {
      width += baked_->FindGlyph(Printable(c))->AdvanceX;
    }
    return int(width) * scale;
  }

  int Height(int scale) const { return int(baked_->Size) * scale; }

  void Draw(SDL_Surface* surface, std::string_view text, int x, int y, int scale, Color color) const {
    float pen_x = float(x);
    for (const char c : text) {
      const ImFontGlyph* glyph = baked_->FindGlyph(Printable(c));
      DrawGlyph(surface, *glyph, int(pen_x), y, scale, color);
      pen_x += glyph->AdvanceX * float(scale);
    }
  }

 private:
  static constexpr ImWchar kFirstGlyph = 0x20;
  static constexpr ImWchar kLastGlyph = 0x7e;

  static ImWchar Printable(char c) {
    const auto code = static_cast<unsigned char>(c);
    return code >= kFirstGlyph && code <= kLastGlyph ? ImWchar(code) : ImWchar('?');
  }

  void DrawGlyph(SDL_Surface* surface, const ImFontGlyph& glyph, int x, int y, int scale, Color color) const {
    if (!glyph.Visible) {
      return;
    }
    const int source_x = int(glyph.U0 * float(width_) + 0.5f);
    const int source_y = int(glyph.V0 * float(height_) + 0.5f);
    const int width = int(glyph.X1 - glyph.X0 + 0.5f);
    const int height = int(glyph.Y1 - glyph.Y0 + 0.5f);
    const int left = x + int(glyph.X0 * float(scale) + 0.5f);
    const int top = y + int(glyph.Y0 * float(scale) + 0.5f);
    for (int row = 0; row < height; ++row) {
      for (int column = 0; column < width; ++column) {
        const int alpha = pixels_[(source_y + row) * width_ + source_x + column];
        if (alpha == 0) {
          continue;
        }
        for (int dy = 0; dy < scale; ++dy) {
          for (int dx = 0; dx < scale; ++dx) {
            Blend(surface, left + column * scale + dx, top + row * scale + dy, color, alpha);
          }
        }
      }
    }
  }

  static void Blend(SDL_Surface* surface, int x, int y, Color color, int alpha) {
    Uint8 r, g, b, a;
    if (x < 0 || y < 0 || x >= surface->w || y >= surface->h ||
        !SDL_ReadSurfacePixel(surface, x, y, &r, &g, &b, &a)) {
      return;
    }
    SDL_WriteSurfacePixel(surface, x, y, Uint8(r + (color.r - r) * alpha / 255),
                          Uint8(g + (color.g - g) * alpha / 255), Uint8(b + (color.b - b) * alpha / 255), 0xff);
  }

  ImFontAtlas atlas_;
  ImFontBaked* baked_ = nullptr;
  unsigned char* pixels_ = nullptr;
  int width_ = 0;
  int height_ = 0;
};

void FillRect(SDL_Surface* surface, const SDL_Rect& rect, Color color) {
  SDL_FillSurfaceRect(surface, &rect, SDL_MapSurfaceRGB(surface, Uint8(color.r), Uint8(color.g), Uint8(color.b)));
}

std::vector<std::string> WrapLines(const std::string& text) {
  std::vector<std::string> lines;
  std::istringstream paragraphs(text);
  for (std::string paragraph; std::getline(paragraphs, paragraph);) {
    std::istringstream words(paragraph);
    std::string line;
    for (std::string word; words >> word;) {
      if (!line.empty() && line.size() + 1 + word.size() > size_t(kMessageColumns)) {
        lines.push_back(line);
        line.clear();
      }
      line += (line.empty() ? "" : " ") + word;
    }
    lines.push_back(line);
  }
  return lines;
}

void DrawMessage(SDL_Window* window, const SoftwareText& text, const std::vector<std::string>& lines) {
  SDL_Surface* surface = SDL_GetWindowSurface(window);
  if (!surface) {
    return;
  }
  FillRect(surface, {0, 0, surface->w, surface->h}, kPanel);
  int y = kMessageMargin;
  for (const std::string& line : lines) {
    text.Draw(surface, line, kMessageMargin, y, 1, kText);
    y += kMessageLineStep;
  }
  SDL_UpdateWindowSurface(window);
}

}  // namespace

void ShowFatalMessage(const std::string& message) {
#if defined(__ANDROID__)
  SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Crackdown", message.c_str(), nullptr);
  return;
#endif
  std::vector<std::string> lines = WrapLines(message);
  lines.emplace_back();
  lines.emplace_back("Press a key or click to close.");
  const SoftwareText text;
  const int height = kMessageMargin * 2 + kMessageLineStep * int(lines.size());
  SDL_Window* window = SDL_CreateWindow(kWindowTitle, kMessageWidth, height, 0);
  if (!window || !SDL_GetWindowSurface(window)) {
    REXLOG_ERROR("Could not show the message window: {}", SDL_GetError());
    SDL_DestroyWindow(window);
    return;
  }
  DrawMessage(window, text, lines);
  for (bool open = true; open;) {
    SDL_Event event;
    if (!SDL_WaitEvent(&event)) {
      break;
    }
    switch (event.type) {
      case SDL_EVENT_QUIT:
      case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
      case SDL_EVENT_KEY_DOWN:
      case SDL_EVENT_MOUSE_BUTTON_DOWN:
        open = false;
        break;
      case SDL_EVENT_WINDOW_EXPOSED:
        DrawMessage(window, text, lines);
        break;
      default:
        break;
    }
  }
  SDL_DestroyWindow(window);
}

bool GraphicalSessionAvailable() {
#if defined(__ANDROID__)
  return true;  // Android has one window, and the game already owns it.
#endif
  SDL_Window* probe = SDL_CreateWindow(kWindowTitle, 64, 64, SDL_WINDOW_HIDDEN);
  if (probe) {
    SDL_DestroyWindow(probe);
    return true;
  }
  REXLOG_ERROR("No graphical display is available ({}). Run the game from a graphical session. DISPLAY is used for "
               "X11 and WAYLAND_DISPLAY for Wayland.",
               SDL_GetError());
  std::fputs("No graphical display is available.\n"
             "Run the game from a graphical session.\n"
             "DISPLAY is used for X11 and WAYLAND_DISPLAY for Wayland.\n",
             stderr);
  REX_LOGGER().Flush();
  return false;
}

void ApplyWindowIcon() {
  SDL_Window* window = LauncherWindow();
  if (!window) {
    return;
  }
  if (SDL_Surface* icon = SDL_LoadPNG(Utf8(IconFile()).c_str())) {
    SDL_SetWindowIcon(window, icon);
    SDL_DestroySurface(icon);
  }
}

std::vector<Rect> WorkAreas() {
  std::vector<Rect> areas;
  std::vector<MonitorInfo> monitors = ListMonitors();
  std::stable_partition(monitors.begin(), monitors.end(), [](const MonitorInfo& m) { return m.primary; });
  for (const MonitorInfo& monitor : monitors) {
    areas.push_back({monitor.work_left, monitor.work_top, monitor.work_left + monitor.work_width,
                     monitor.work_top + monitor.work_height});
  }
  return areas;
}

// SDL cannot report a decoration size before a window exists; this is a typical title bar.
DpiWindowSize WindowFrameSize(const MonitorInfo& display) {
  return {0, int(std::lround(40.0 * double(ValidDpiScale(display.scale))))};
}

// SDL window units: pixels on X11 and gamescope, points on Wayland, where the target display's pixel density converts
// (the window's own density is 1 when its buffer is not high density, yet the compositor still scales it).
std::optional<DpiWindowSize> PlaceGameWindow(void*, int monitor, int client_width, int client_height) {
  SDL_Window* window = LauncherWindow();
  if (!window || client_width <= 0 || client_height <= 0) {
    return std::nullopt;
  }
  int count = 0;
  SDL_DisplayID* displays = SDL_GetDisplays(&count);
  SDL_DisplayID display = SDL_GetPrimaryDisplay();
  if (displays && monitor >= 1 && monitor <= count) {
    display = displays[monitor - 1];
  }
  SDL_free(displays);
  SDL_Rect usable{};
  if (!display || !SDL_GetDisplayUsableBounds(display, &usable) || usable.w <= 0 || usable.h <= 0) {
    return std::nullopt;
  }
  SDL_RestoreWindow(window);
  SDL_SyncWindow(window);
  const SDL_DisplayMode* mode = SDL_GetDesktopDisplayMode(display);
  const float density = mode && mode->pixel_density > 0.0f ? mode->pixel_density : 1.0f;
  const DpiWindowSize frame = WindowFrameSize({});
  const DpiWindowSize client =
      FitClientToWorkArea(PhysicalToWindowUnits({client_width, client_height}, density), {usable.w, usable.h}, frame);
  SDL_SetWindowSize(window, client.width, client.height);
  SDL_SetWindowPosition(window, SDL_WINDOWPOS_CENTERED_DISPLAY(display), SDL_WINDOWPOS_CENTERED_DISPLAY(display));
  return client;
}

std::optional<WindowState> QueryWindowState(void*) {
  SDL_Window* window = LauncherWindow();
  if (!window) {
    return std::nullopt;
  }
  int x = 0;
  int y = 0;
  int width = 0;
  int height = 0;
  SDL_GetWindowPosition(window, &x, &y);
  SDL_GetWindowSize(window, &width, &height);
  const SDL_WindowFlags flags = SDL_GetWindowFlags(window);
  WindowState state;
  state.rect = {x, y, x + width, y + height};
  state.minimized = (flags & SDL_WINDOW_MINIMIZED) != 0;
  state.maximized = (flags & SDL_WINDOW_MAXIMIZED) != 0;
  return state;
}

void ApplyWindowPlacement(void*, const WindowPlacement& placement) {
  SDL_Window* window = LauncherWindow();
  if (!window) {
    return;
  }
  SDL_RestoreWindow(window);
  SDL_SyncWindow(window);
  SDL_SetWindowSize(window, placement.normal.width(), placement.normal.height());
  SDL_SetWindowPosition(window, placement.normal.left, placement.normal.top);
  if (placement.maximized) {
    SDL_MaximizeWindow(window);
  }
}

void SetWindowStartupCloak(void*, bool) {}

void RequestPreShowStartupCloak(bool) {}

void InstallPreShowPlacement(const PreShowPlan&, const WindowPlacement&) {}

std::optional<PreShowResult> TakePreShowResult() {
  return std::nullopt;
}

// ListMonitors is SDL's own display order here, so the monitor setting always names the right display.
void CheckWindowDisplay(void*, int) {}

#endif

}  // namespace crackdown
