#include "headless_gl_context.hpp"

#include "gl_version.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <utility>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__linux__)
#include <dlfcn.h>
#else
#error "HeadlessGlContext knows Windows (WGL) and Linux (EGL) only"
#endif

namespace brimir::gpu::gl {

namespace {

std::string Hex(unsigned long value) {
    char text[16];
    std::snprintf(text, sizeof(text), "0x%lX", value);
    return text;
}

} // namespace

#if defined(_WIN32)

namespace {

// WGL_ARB_create_context and WGL_ARB_create_context_profile (the Khronos wglext.h).
constexpr int kWglContextMajorVersionArb = 0x2091;
constexpr int kWglContextMinorVersionArb = 0x2092;
constexpr int kWglContextFlagsArb = 0x2094;
constexpr int kWglContextDebugBitArb = 0x0001;
constexpr int kWglContextProfileMaskArb = 0x9126;
constexpr int kWglContextCoreProfileBitArb = 0x0001;
using CreateContextAttribsArb = HGLRC(WINAPI *)(HDC dc, HGLRC shareContext, const int *attributes);

constexpr wchar_t kWindowClassName[] = L"BrimirHeadlessGlWindow";

std::string LastError(const char *what) {
    return std::string(what) + " failed (error " + Hex(GetLastError()) + ")";
}

HINSTANCE ThisModule() {
    HMODULE module = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&ThisModule), &module);
    return module;
}

// Registered once per process, never unregistered. CS_OWNDC: the window keeps its DC, the one the contexts use.
bool RegisterWindowClass() {
    static const bool registered = [] {
        WNDCLASSEXW windowClass{};
        windowClass.cbSize = sizeof(windowClass);
        windowClass.style = CS_OWNDC;
        windowClass.lpfnWndProc = DefWindowProcW;
        windowClass.hInstance = ThisModule();
        windowClass.lpszClassName = kWindowClassName;
        return RegisterClassExW(&windowClass) != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
    }();
    return registered;
}

// wglGetProcAddress answers null or 1, 2, 3, -1 for the GL 1.1 functions, which opengl32.dll exports itself.
void *WglProcAddress(const char *name) {
    void *address = reinterpret_cast<void *>(wglGetProcAddress(name));
    const auto value = reinterpret_cast<uintptr_t>(address);
    if (value <= 3 || value == ~uintptr_t{0}) {
        address = reinterpret_cast<void *>(GetProcAddress(GetModuleHandleW(L"opengl32.dll"), name));
    }
    return address;
}

// The current context's GL_RENDERER and GL_VERSION, for a reason.
std::string CurrentRenderer() {
    const auto getString = reinterpret_cast<PFNGLGETSTRINGPROC>(WglProcAddress("glGetString"));
    const GLubyte *renderer = getString != nullptr ? getString(GL_RENDERER) : nullptr;
    const GLubyte *version = getString != nullptr ? getString(GL_VERSION) : nullptr;
    if (renderer == nullptr || version == nullptr) {
        return "unknown";
    }
    return std::string(reinterpret_cast<const char *>(renderer)) + ", " + reinterpret_cast<const char *>(version);
}

} // namespace

// A hidden window (never shown) owning the DC, and the context.
struct HeadlessGlContext::Native {
    HWND window = nullptr;
    HDC dc = nullptr;
    HGLRC context = nullptr;

    ~Native() {
        if (context != nullptr) {
            if (IsCurrent()) {
                Release();
            }
            wglDeleteContext(context);
        }
        if (dc != nullptr) {
            ReleaseDC(window, dc);
        }
        if (window != nullptr) {
            DestroyWindow(window);
        }
    }

    bool Create(std::string &reason, bool debug) {
        if (!RegisterWindowClass()) {
            reason = LastError("RegisterClassExW");
            return false;
        }
        window = CreateWindowExW(0, kWindowClassName, L"Brimir headless GL",
                                 WS_OVERLAPPEDWINDOW | WS_CLIPSIBLINGS | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT,
                                 64, 64, nullptr, nullptr, ThisModule(), nullptr);
        if (window == nullptr) {
            reason = LastError("CreateWindowExW");
            return false;
        }
        dc = GetDC(window);
        if (dc == nullptr) {
            reason = LastError("GetDC");
            return false;
        }
        PIXELFORMATDESCRIPTOR pixelFormat{};
        pixelFormat.nSize = sizeof(pixelFormat);
        pixelFormat.nVersion = 1;
        pixelFormat.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
        pixelFormat.iPixelType = PFD_TYPE_RGBA;
        pixelFormat.cColorBits = 32;
        pixelFormat.cAlphaBits = 8;
        pixelFormat.iLayerType = PFD_MAIN_PLANE;
        const int format = ChoosePixelFormat(dc, &pixelFormat);
        if (format == 0) {
            reason = LastError("ChoosePixelFormat");
            return false;
        }
        if (!SetPixelFormat(dc, format, &pixelFormat)) {
            reason = LastError("SetPixelFormat");
            return false;
        }

        // wglCreateContextAttribsARB comes from the driver, through a current context.
        const HGLRC dummy = wglCreateContext(dc);
        if (dummy == nullptr) {
            reason = LastError("wglCreateContext");
            return false;
        }
        if (!wglMakeCurrent(dc, dummy)) {
            reason = LastError("wglMakeCurrent (legacy context)");
            wglDeleteContext(dummy);
            return false;
        }
        const auto createContextAttribs =
            reinterpret_cast<CreateContextAttribsArb>(WglProcAddress("wglCreateContextAttribsARB"));
        if (createContextAttribs == nullptr) {
            reason = "no wglCreateContextAttribsARB (OpenGL: " + CurrentRenderer() + ")";
        } else {
            const int attributes[] = {kWglContextMajorVersionArb,
                                      4,
                                      kWglContextMinorVersionArb,
                                      3,
                                      kWglContextProfileMaskArb,
                                      kWglContextCoreProfileBitArb,
                                      kWglContextFlagsArb,
                                      debug ? kWglContextDebugBitArb : 0,
                                      0};
            context = createContextAttribs(dc, nullptr, attributes);
            if (context == nullptr) {
                // Read first: CurrentRenderer's calls may change it
                const DWORD error = GetLastError();
                reason = "no OpenGL 4.3 core profile context: wglCreateContextAttribsARB failed (error " + Hex(error) +
                         "; OpenGL: " + CurrentRenderer() + ")";
            }
        }
        wglMakeCurrent(nullptr, nullptr);
        wglDeleteContext(dummy);
        if (context == nullptr) {
            return false;
        }
        if (!MakeCurrent()) {
            reason = LastError("wglMakeCurrent");
            return false;
        }
        return true;
    }

    bool MakeCurrent() {
        return wglMakeCurrent(dc, context) != FALSE;
    }

    bool IsCurrent() const {
        return wglGetCurrentContext() == context;
    }

    void Release() {
        wglMakeCurrent(nullptr, nullptr);
    }
};

GlGetProcAddress HeadlessGlContext::ProcAddress() const {
    return WglProcAddress;
}

#elif defined(__linux__)

namespace {

// The few EGL types and constants used (the Khronos egl.h and eglext.h; not vendored).
using EGLDisplay = void *;
using EGLContext = void *;
using EGLConfig = void *;
using EGLSurface = void *;
using EGLint = int32_t;
using EGLenum = unsigned int;
using EGLBoolean = unsigned int;
using EGLAttrib = intptr_t;
constexpr EGLBoolean kEglTrue = 1;
constexpr EGLint kEglNone = 0x3038;
constexpr EGLint kEglExtensions = 0x3055;
constexpr EGLint kEglSurfaceType = 0x3033;
constexpr EGLint kEglRenderableType = 0x3040;
constexpr EGLint kEglOpenglBit = 0x0008;
constexpr EGLenum kEglOpenglApi = 0x30A2;
constexpr EGLenum kEglPlatformSurfacelessMesa = 0x31DD;
constexpr EGLint kEglContextMajorVersion = 0x3098;
constexpr EGLint kEglContextMinorVersion = 0x30FB;
constexpr EGLint kEglContextOpenglProfileMask = 0x30FD;
constexpr EGLint kEglContextOpenglCoreProfileBit = 0x0001;
constexpr EGLint kEglContextOpenglDebug = 0x31B0;       // EGL 1.5
constexpr EGLint kEglContextFlagsKhr = 0x30FC;          // EGL_KHR_create_context, for EGL 1.4
constexpr EGLint kEglContextOpenglDebugBitKhr = 0x0001; // EGL_KHR_create_context
constexpr EGLDisplay kEglNoDisplay = nullptr;
constexpr EGLSurface kEglNoSurface = nullptr;
constexpr EGLContext kEglNoContext = nullptr;
constexpr EGLConfig kEglNoConfigKhr = nullptr;
constexpr void *kEglDefaultDisplay = nullptr;

// libEGL.so.1, loaded once per process and never unloaded. RTLD_GLOBAL: GlContextCurrent() finds eglGetCurrentContext
// with dlsym(RTLD_DEFAULT).
struct Egl {
    std::string error; // why it is unusable; empty when every function below is loaded
    void (*(*getProcAddress)(const char *name))() = nullptr;
    EGLint (*getError)() = nullptr;
    const char *(*queryString)(EGLDisplay display, EGLint name) = nullptr;
    EGLBoolean (*initialize)(EGLDisplay display, EGLint *major, EGLint *minor) = nullptr;
    EGLBoolean (*bindApi)(EGLenum api) = nullptr;
    EGLBoolean (*chooseConfig)(EGLDisplay display, const EGLint *attributes, EGLConfig *configs, EGLint size,
                               EGLint *count) = nullptr;
    EGLContext (*createContext)(EGLDisplay display, EGLConfig config, EGLContext share, const EGLint *attributes) =
        nullptr;
    EGLBoolean (*destroyContext)(EGLDisplay display, EGLContext context) = nullptr;
    EGLBoolean (*makeCurrent)(EGLDisplay display, EGLSurface draw, EGLSurface read, EGLContext context) = nullptr;
    EGLContext (*getCurrentContext)() = nullptr;
    // EGL 1.5, or EGL_EXT_platform_base (either may be null).
    EGLDisplay (*getPlatformDisplay)(EGLenum platform, void *nativeDisplay, const EGLAttrib *attributes) = nullptr;
    EGLDisplay (*getPlatformDisplayExt)(EGLenum platform, void *nativeDisplay, const EGLint *attributes) = nullptr;
};

template <typename Function>
bool LoadSymbol(void *library, const char *name, Function &function, std::string &error) {
    function = reinterpret_cast<Function>(dlsym(library, name));
    if (function == nullptr && error.empty()) {
        error = std::string("libEGL.so.1 has no ") + name;
    }
    return function != nullptr;
}

const Egl &LoadEgl() {
    static const Egl egl = [] {
        Egl loaded;
        void *library = dlopen("libEGL.so.1", RTLD_NOW | RTLD_GLOBAL);
        if (library == nullptr) {
            const char *error = dlerror();
            loaded.error = std::string("cannot load libEGL.so.1: ") + (error != nullptr ? error : "unknown error");
            return loaded;
        }
        LoadSymbol(library, "eglGetProcAddress", loaded.getProcAddress, loaded.error);
        LoadSymbol(library, "eglGetError", loaded.getError, loaded.error);
        LoadSymbol(library, "eglQueryString", loaded.queryString, loaded.error);
        LoadSymbol(library, "eglInitialize", loaded.initialize, loaded.error);
        LoadSymbol(library, "eglBindAPI", loaded.bindApi, loaded.error);
        LoadSymbol(library, "eglChooseConfig", loaded.chooseConfig, loaded.error);
        LoadSymbol(library, "eglCreateContext", loaded.createContext, loaded.error);
        LoadSymbol(library, "eglDestroyContext", loaded.destroyContext, loaded.error);
        LoadSymbol(library, "eglMakeCurrent", loaded.makeCurrent, loaded.error);
        LoadSymbol(library, "eglGetCurrentContext", loaded.getCurrentContext, loaded.error);
        if (loaded.error.empty()) {
            loaded.getPlatformDisplay = reinterpret_cast<decltype(loaded.getPlatformDisplay)>(
                loaded.getProcAddress("eglGetPlatformDisplay"));
            loaded.getPlatformDisplayExt = reinterpret_cast<decltype(loaded.getPlatformDisplayExt)>(
                loaded.getProcAddress("eglGetPlatformDisplayEXT"));
        }
        return loaded;
    }();
    return egl;
}

// Mesa's eglGetProcAddress answers every GL function.
void *EglProcAddress(const char *name) {
    return reinterpret_cast<void *>(LoadEgl().getProcAddress(name));
}

// Is `name` a word of the space-separated `extensions` (null: none)?
bool HasExtension(const char *extensions, const char *name) {
    if (extensions == nullptr) {
        return false;
    }
    const size_t length = std::strlen(name);
    for (const char *at = std::strstr(extensions, name); at != nullptr; at = std::strstr(at + length, name)) {
        const bool starts = at == extensions || at[-1] == ' ';
        const bool ends = at[length] == '\0' || at[length] == ' ';
        if (starts && ends) {
            return true;
        }
    }
    return false;
}

} // namespace

// The surfaceless display and the context. The display stays initialized for the process: EGL shares one display
// per platform and native display, and eglTerminate would pull it from under another context.
struct HeadlessGlContext::Native {
    EGLDisplay display = kEglNoDisplay;
    EGLContext context = kEglNoContext;

    ~Native() {
        if (context != kEglNoContext) {
            if (IsCurrent()) {
                Release();
            }
            LoadEgl().destroyContext(display, context);
        }
    }

    bool Create(std::string &reason, bool debug) {
        const Egl &egl = LoadEgl();
        if (!egl.error.empty()) {
            reason = egl.error;
            return false;
        }
        if (!HasExtension(egl.queryString(kEglNoDisplay, kEglExtensions), "EGL_MESA_platform_surfaceless")) {
            reason = "EGL has no EGL_MESA_platform_surfaceless";
            return false;
        }
        if (egl.getPlatformDisplay != nullptr) {
            display = egl.getPlatformDisplay(kEglPlatformSurfacelessMesa, kEglDefaultDisplay, nullptr);
        } else if (egl.getPlatformDisplayExt != nullptr) {
            display = egl.getPlatformDisplayExt(kEglPlatformSurfacelessMesa, kEglDefaultDisplay, nullptr);
        } else {
            reason = "EGL has neither eglGetPlatformDisplay nor eglGetPlatformDisplayEXT";
            return false;
        }
        if (display == kEglNoDisplay) {
            reason = "eglGetPlatformDisplay (surfaceless) failed (error " + Hex(egl.getError()) + ")";
            return false;
        }
        EGLint major = 0;
        EGLint minor = 0;
        if (egl.initialize(display, &major, &minor) != kEglTrue) {
            reason = "eglInitialize (surfaceless) failed (error " + Hex(egl.getError()) + ")";
            return false;
        }
        if (egl.bindApi(kEglOpenglApi) != kEglTrue) {
            reason = "eglBindAPI(EGL_OPENGL_API) failed (error " + Hex(egl.getError()) + ")";
            return false;
        }
        const char *extensions = egl.queryString(display, kEglExtensions);
        if (!HasExtension(extensions, "EGL_KHR_surfaceless_context")) {
            reason = "EGL has no EGL_KHR_surfaceless_context";
            return false;
        }
        EGLConfig config = kEglNoConfigKhr;
        if (!HasExtension(extensions, "EGL_KHR_no_config_context")) {
            // Any surface type: the context never gets a surface.
            const EGLint configAttributes[] = {kEglRenderableType, kEglOpenglBit, kEglSurfaceType, 0, kEglNone};
            EGLint count = 0;
            if (egl.chooseConfig(display, configAttributes, &config, 1, &count) != kEglTrue || count < 1) {
                reason = "eglChooseConfig: no OpenGL config (error " + Hex(egl.getError()) + ")";
                return false;
            }
        }
        const bool egl15 = major > 1 || minor >= 5;
        const EGLint contextAttributes[] = {kEglContextMajorVersion,
                                            4,
                                            kEglContextMinorVersion,
                                            3,
                                            kEglContextOpenglProfileMask,
                                            kEglContextOpenglCoreProfileBit,
                                            egl15 ? kEglContextOpenglDebug : kEglContextFlagsKhr,
                                            !debug ? EGLint{0} : egl15 ? EGLint{kEglTrue} : kEglContextOpenglDebugBitKhr,
                                            kEglNone};
        context = egl.createContext(display, config, kEglNoContext, contextAttributes);
        if (context == kEglNoContext) {
            reason = "no OpenGL 4.3 core profile context: eglCreateContext failed (error " + Hex(egl.getError()) + ")";
            return false;
        }
        if (!MakeCurrent()) {
            reason = "eglMakeCurrent without a surface failed (error " + Hex(egl.getError()) + ")";
            return false;
        }
        return true;
    }

    bool MakeCurrent() {
        return LoadEgl().makeCurrent(display, kEglNoSurface, kEglNoSurface, context) == kEglTrue;
    }

    bool IsCurrent() const {
        return LoadEgl().getCurrentContext() == context;
    }

    void Release() {
        LoadEgl().makeCurrent(display, kEglNoSurface, kEglNoSurface, kEglNoContext);
    }
};

GlGetProcAddress HeadlessGlContext::ProcAddress() const {
    return EglProcAddress;
}

#endif

HeadlessGlContext::HeadlessGlContext() = default;

HeadlessGlContext::~HeadlessGlContext() = default;

std::unique_ptr<HeadlessGlContext> HeadlessGlContext::Create(std::string &reason, bool debug) {
    std::unique_ptr<HeadlessGlContext> context{new HeadlessGlContext()};
    context->m_native = std::make_unique<Native>();
    if (!context->m_native->Create(reason, debug)) {
        return nullptr;
    }
    std::string missing;
    if (!context->m_gl.Load(context->ProcAddress(), missing)) {
        reason = "missing GL function " + missing;
        return nullptr;
    }
    if (std::string unmet = UnmetGlRequirement(context->m_gl); !unmet.empty()) {
        reason = std::move(unmet);
        return nullptr;
    }
    reason.clear();
    return context;
}

bool HeadlessGlContext::MakeCurrent() {
    return m_native->MakeCurrent();
}

void HeadlessGlContext::ReleaseCurrent() {
    if (m_native->IsCurrent()) {
        m_native->Release();
    }
}

bool HeadlessGlContext::IsCurrent() const {
    return m_native->IsCurrent();
}

} // namespace brimir::gpu::gl
