#include <iostream>
#include <cstring>
#include <cctype>
#include <lua.hpp>
#include <unordered_map>
#include <algorithm>
#include <vector>
#include <string>
#include <cmath>
#include <limits>

/*
* FUTURE THINGS:
* ==================================================================
* Include a raycasting system in the future 3D graphics and physics.
* Particle system from attachment points on an object instance.
* Shading aka shadows instead of a basic lighting system 
* using the WIP built-in raytracing system incorperated, 
* not in use for instability reasons, cuasing memory overflow.
* ==================================================================
*/

#include "inline_headers/graphics/renderer.hpp"
#include "inline_headers/graphics/texture_store.hpp"
#include "inline_headers/graphics/textured_raster.hpp"
#include "inline_headers/graphics/near_clip.hpp"
#include "inline_headers/graphics/icon_decode.hpp"
#include "inline_headers/graphics/gl_backend.hpp"
#include "inline_headers/graphics/gl_context.hpp"
#include "inline_headers/graphics/draw_backend.hpp"
#include "inline_headers/graphics/gl_draw_backend.hpp"
#include "inline_headers/graphics/soft_backend.hpp"
#include "inline_headers/graphics/vk_draw_backend.hpp"
#include "inline_headers/graphics/ttf_font.hpp"
#include "inline_headers/graphics/image_ops.hpp"
#include "inline_headers/graphics/text_layout.hpp"
#include "inline_headers/graphics/default_font.hpp"
#include "engine_configuration/info.hpp"

#include <cstdlib>
#include <unordered_set>
#include <memory>

static auto EngineName = info::get_info<info::EngineNameType>();
static std::string EngineDebugName = info::get_debug_name();
static std::string FixedDebugName = info::to_string(EngineDebugName);

#if defined(_WIN32) || defined(_WIN64)
    #ifndef NOMINMAX
    #define NOMINMAX
    #endif

    #define EXPORT_FN __declspec(dllexport)
    #include <windows.h>

    struct PlatformWindow {
        HWND hwnd = nullptr;
        HDC hdc = nullptr;
        BITMAPINFO bmi{};
        DWORD styleFlags = 0;
        RECT savedRect{};
        // Icons this window made itself (from a .png, or from a .ico read
        // through the decoder). Windows does not free icons handed to
        // WM_SETICON, so they are tracked here and destroyed when replaced
        // or when the window goes away. Icons from LoadImage(LR_SHARED)
        // are owned by the system and are never stored here.
        HICON iconSmall = nullptr;
        HICON iconBig = nullptr;
    };
#elif defined(__APPLE__)
    #define EXPORT_FN
    #include <objc/runtime.h>
    #include <objc/message.h>
    #include <CoreGraphics/CoreGraphics.h>

    // ---------------------------------------------------------------------------------------------------------
    // Calling Objective-C through objc_msgSend.
    //
    // objc_msgSend is one function that must be CAST to the real signature of the method being called, and the right
    // entry point depends on the CPU:
    //   * arm64 (Apple Silicon): objc_msgSend for everything, including floating point and struct returns.
    //   * x86_64 (Intel): a method that returns a STRUCT too big for registers (CGRect is 32 bytes) must go through
    //     objc_msgSend_stret, whose first hidden argument is the address the result is written to, and one that returns
    //     a floating-point value through objc_msgSend_fpret. Plain objc_msgSend on those reads a wrong register and
    //     returns garbage, so on an Intel Mac `[view bounds]` came back as nonsense.
    // ObjC's BOOL is `signed char` on x86_64 and `bool` on arm64. Both are read here as a single byte, never as a C++ bool,
    // because the upper bits of the return register are not defined to be zero.
    // ---------------------------------------------------------------------------------------------------------
    template<typename R> struct MsgReturn {                       // ordinary returns: integers, pointers, void
        template<typename... Args> static R Call(id self, SEL op, Args... args) {
            using Func = R (*)(id, SEL, Args...);
            return reinterpret_cast<Func>(objc_msgSend)(self, op, args...);
        }
    };
    template<> struct MsgReturn<CGRect> {                         // 32-byte struct: stret on Intel, plain on arm64
        template<typename... Args> static CGRect Call(id self, SEL op, Args... args) {
#if defined(__x86_64__)
            using Func = void (*)(CGRect*, id, SEL, Args...);
            CGRect out; reinterpret_cast<Func>(objc_msgSend_stret)(&out, self, op, args...); return out;
#else
            using Func = CGRect (*)(id, SEL, Args...);
            return reinterpret_cast<Func>(objc_msgSend)(self, op, args...);
#endif
        }
    };
    template<> struct MsgReturn<CGPoint> {                        // 16-byte struct of two doubles: returned in XMM0:XMM1 on Intel, so plain msgSend
        template<typename... Args> static CGPoint Call(id self, SEL op, Args... args) {
            using Func = CGPoint (*)(id, SEL, Args...);
            return reinterpret_cast<Func>(objc_msgSend)(self, op, args...);
        }
    };
    template<> struct MsgReturn<double> {
        template<typename... Args> static double Call(id self, SEL op, Args... args) {
#if defined(__x86_64__)
            using Func = double (*)(id, SEL, Args...); return reinterpret_cast<Func>(objc_msgSend_fpret)(self, op, args...);
#else
            using Func = double (*)(id, SEL, Args...); return reinterpret_cast<Func>(objc_msgSend)(self, op, args...);
#endif
        }
    };
    template<> struct MsgReturn<bool> {                           // BOOL: read one byte, nonzero = YES
        template<typename... Args> static bool Call(id self, SEL op, Args... args) {
            using Func = signed char (*)(id, SEL, Args...);
            return reinterpret_cast<Func>(objc_msgSend)(self, op, args...) != 0;
        }
    };
    template<typename R, typename Target, typename... Args> R msgSend(Target self, SEL op, Args... args) {
        return MsgReturn<R>::Call(reinterpret_cast<id>(self), op, args...);
    }

    struct PlatformWindow {
        id window = nullptr;
        id view = nullptr;
    };
#else
    #if defined(__UNIX__)
        #warning "UNIX Operating Systems are not supported with this Engine."
    #endif

    #define EXPORT_FN
    #include <X11/Xlib.h>
    #include <X11/Xutil.h>
    #include <unistd.h>   // usleep, for the short retry when the X server refuses a connection

    // TryInitX11Gpu (below) takes a NativeWindow*, but the struct is defined
    // much later in the file. Without this forward declaration the Linux
    // build fails with "NativeWindow was not declared in this scope".
    struct NativeWindow;
    #include <dlfcn.h>

    // =====================================================================
    // GPU (OpenGL via GLX) -- RUNTIME-LOADED, ZERO BUILD-TIME DEPENDENCY
    // =====================================================================
    // Phase 1b: everything below dlopen's libGL.so.1 and dlsym's the
    // handful of GLX/GL entry points needed, instead of linking against
    // -lGL and #include <GL/gl.h>/<GL/glx.h>. This means the binary
    // still LINKS AND RUNS on a system that has no libGL at all (e.g. a
    // custom/non-official X11-based OS with no GPU driver) -- it just
    // silently reports GPU unavailable and every window falls back to
    // the exact original XCreateSimpleWindow + XPutImage CPU path,
    // completely unchanged. Only Xlib types/constants come from the
    // real <X11/Xlib.h> already included above (that one IS a hard
    // dependency of this file already); GLX/GL types and constants are
    // hand-declared here since <GL/glx.h>/<GL/gl.h> are deliberately
    // never included.
    //
    // What THIS phase does: creates a real GLX window + context, and
    // uses it to present the SAME CPU-rasterized canvasBuffer every
    // draw_* function already fills in -- via a GPU texture upload +
    // textured full-screen quad instead of XPutImage. No draw_* function
    // changes at all yet; that's the larger Phase 2 (porting actual
    // primitives to real GL draw calls). This phase's win is a real,
    // working, fully-fallback-safe GPU present path, which is also the
    // exact foundation Phase 2 builds on.
    typedef void* GLXContext_t; // opaque, matches real GLXContext ABI (a pointer) without needing glx.h's actual typedef
    typedef long GLXDrawable_t; // matches XID/Window

    typedef XVisualInfo* (*glXChooseVisual_fn)(Display*, int, int*);
    typedef GLXContext_t  (*glXCreateContext_fn)(Display*, XVisualInfo*, GLXContext_t, Bool);
    typedef Bool          (*glXMakeCurrent_fn)(Display*, GLXDrawable_t, GLXContext_t);
    typedef void          (*glXSwapBuffers_fn)(Display*, GLXDrawable_t);
    typedef void          (*glXDestroyContext_fn)(Display*, GLXContext_t);

    typedef void (*glClearColor_fn)(float, float, float, float);
    typedef void (*glClear_fn)(unsigned int);
    typedef void (*glViewport_fn)(int, int, int, int);
    typedef void (*glMatrixMode_fn)(unsigned int);
    typedef void (*glLoadIdentity_fn)();
    typedef void (*glOrtho_fn)(double, double, double, double, double, double);
    typedef void (*glEnable_fn)(unsigned int);
    typedef void (*glGenTextures_fn)(int, unsigned int*);
    typedef void (*glDeleteTextures_fn)(int, const unsigned int*);
    typedef void (*glBindTexture_fn)(unsigned int, unsigned int);
    typedef void (*glTexParameteri_fn)(unsigned int, unsigned int, int);
    typedef void (*glTexImage2D_fn)(unsigned int, int, int, int, int, int, unsigned int, unsigned int, const void*);
    typedef void (*glBegin_fn)(unsigned int);
    typedef void (*glEnd_fn)();
    typedef void (*glTexCoord2f_fn)(float, float);
    typedef void (*glVertex2f_fn)(float, float);

    // Standard OpenGL 1.1 constants -- stable/frozen since 1992, hand-
    // declared here only because <GL/gl.h> is deliberately not included.
    static constexpr unsigned int kGlColorBufferBit   = 0x00004000;
    static constexpr unsigned int kGlProjection        = 0x1701;
    static constexpr unsigned int kGlModelview          = 0x1700;
    static constexpr unsigned int kGlTexture2D          = 0x0DE1;
    static constexpr unsigned int kGlBgra                = 0x80E1; // matches canvasBuffer's actual in-memory byte order (B,G,R,A) -- see NativeWindow::canvasBuffer's packing -- so upload needs no per-pixel channel swizzle
    static constexpr unsigned int kGlUnsignedByte        = 0x1401;
    static constexpr unsigned int kGlTextureMinFilter    = 0x2801;
    static constexpr unsigned int kGlTextureMagFilter    = 0x2800;
    static constexpr unsigned int kGlNearest             = 0x2600;
    static constexpr unsigned int kGlQuads               = 0x0007;
    static constexpr unsigned int kGlRgba                = 0x1908;

    // GLX attributes for glXChooseVisual -- also stable/frozen, from glx.h.
    static constexpr int kGlxRgba        = 4;
    static constexpr int kGlxDoublebuffer = 5;
    static constexpr int kGlxDepthSize    = 12;

    // All the function pointers a GPU-active window needs at present/
    // destroy time, resolved once at window-creation time and stashed
    // on PlatformWindow so nothing re-does dlopen/dlsym every frame.
    struct X11GpuFunctions {
        void* libGLHandle = nullptr;
        glXMakeCurrent_fn glXMakeCurrent = nullptr;
        glXSwapBuffers_fn glXSwapBuffers = nullptr;
        glXDestroyContext_fn glXDestroyContext = nullptr;
        glClearColor_fn glClearColor = nullptr;
        glClear_fn glClear = nullptr;
        glViewport_fn glViewport = nullptr;
        glMatrixMode_fn glMatrixMode = nullptr;
        glLoadIdentity_fn glLoadIdentity = nullptr;
        glOrtho_fn glOrtho = nullptr;
        glEnable_fn glEnable = nullptr;
        glGenTextures_fn glGenTextures = nullptr;
        glDeleteTextures_fn glDeleteTextures = nullptr;
        glBindTexture_fn glBindTexture = nullptr;
        glTexParameteri_fn glTexParameteri = nullptr;
        glTexImage2D_fn glTexImage2D = nullptr;
        glBegin_fn glBegin = nullptr;
        glEnd_fn glEnd = nullptr;
        glTexCoord2f_fn glTexCoord2f = nullptr;
        glVertex2f_fn glVertex2f = nullptr;
    };

    struct PlatformWindow {
        Display* display = nullptr;
        Window window = 0;
        GC gc = 0;

        // GPU present path state -- all zero/false/null on the CPU-only
        // fallback path, which is also the state if GPU init fails at
        // ANY step (see TryInitX11Gpu). gpuActive is the single flag
        // window_present/window_destroy branch on.
        bool gpuActive = false;
        GLXContext_t glxContext = nullptr;
        Colormap colormap = 0;
        unsigned int textureId = 0;
        int textureWidth = 0;
        int textureHeight = 0;
        X11GpuFunctions gpu;
    };

    // Attempts the full GPU init sequence: dlopen libGL, resolve symbols,
    // pick a GLX-capable visual, create+select a colormap, create the
    // ACTUAL window with that visual (GLX requires the window's visual
    // to match the one the context was chosen for -- it can't be
    // retrofitted onto a window created with the default visual), create
    // the GLX context, and make it current. Returns false (leaving `win`
    // completely untouched on the GPU side) on ANY failure, at which
    // point the caller falls back to the original XCreateSimpleWindow
    // path -- this function never partially commits.
    static bool TryInitX11Gpu(NativeWindow* win, Display* display, int screen, Window root, const char* title, int width, int height);
#endif

// Minimal embedded 8x8 font bitmap for ASCII
static const uint8_t g_font8x8[96][8] = {
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00}, // ' '
    {0x18,0x3C,0x3C,0x18,0x18,0x00,0x18,0x00}, // '!'
    {0x36,0x36,0x00,0x00,0x00,0x00,0x00,0x00}, // '"'
    {0x36,0x36,0x7F,0x36,0x7F,0x36,0x36,0x00}, // '#'
    {0x0C,0x3E,0x03,0x1E,0x30,0x1F,0x0C,0x00}, // '$'
    {0x00,0x63,0x66,0x0C,0x18,0x33,0x63,0x00}, // '%'
    {0x1C,0x36,0x1C,0x3B,0x6E,0x66,0x3B,0x00}, // '&'
    {0x18,0x18,0x30,0x00,0x00,0x00,0x00,0x00}, // '\''
    {0x0C,0x18,0x30,0x30,0x30,0x18,0x0C,0x00}, // '('
    {0x30,0x18,0x0C,0x0C,0x0C,0x18,0x30,0x00}, // ')'
    {0x00,0x66,0x3C,0xFF,0x3C,0x66,0x00,0x00}, // '*'
    {0x00,0x18,0x18,0x7E,0x18,0x18,0x00,0x00}, // '+'
    {0x00,0x00,0x00,0x00,0x00,0x18,0x18,0x30}, // ','
    {0x00,0x00,0x00,0x7E,0x00,0x00,0x00,0x00}, // '-'
    {0x00,0x00,0x00,0x00,0x00,0x18,0x18,0x00}, // '.'
    {0x00,0x03,0x06,0x0C,0x18,0x30,0x60,0x00}, // '/'
    {0x3E,0x63,0x6B,0x6F,0x7B,0x63,0x3E,0x00}, // '0'
    {0x18,0x38,0x18,0x18,0x18,0x18,0x7E,0x00}, // '1'
    {0x3C,0x66,0x06,0x1C,0x30,0x66,0x7E,0x00}, // '2'
    {0x3C,0x66,0x06,0x1C,0x06,0x66,0x3C,0x00}, // '3'
    {0x0E,0x1E,0x36,0x66,0x7F,0x06,0x0F,0x00}, // '4'
    {0x7E,0x60,0x7C,0x06,0x06,0x66,0x3C,0x00}, // '5'
    {0x1C,0x30,0x60,0x7C,0x66,0x66,0x3C,0x00}, // '6'
    {0x7E,0x66,0x0C,0x18,0x18,0x18,0x18,0x00}, // '7'
    {0x3C,0x66,0x66,0x3C,0x66,0x66,0x3C,0x00}, // '8'
    {0x3C,0x66,0x66,0x3E,0x06,0x0C,0x38,0x00}, // '9'
    {0x00,0x18,0x18,0x00,0x00,0x18,0x18,0x00}, // ':'
    {0x00,0x18,0x18,0x00,0x00,0x18,0x18,0x30}, // ';'
    {0x0C,0x18,0x30,0x60,0x30,0x18,0x0C,0x00}, // '<'
    {0x00,0x00,0x7E,0x00,0x7E,0x00,0x00,0x00}, // '='
    {0x30,0x18,0x0C,0x06,0x0C,0x18,0x30,0x00}, // '>'
    {0x3C,0x66,0x06,0x0C,0x18,0x00,0x18,0x00}, // '?'
    {0x3E,0x63,0x6F,0x6B,0x6F,0x60,0x3E,0x00}, // '@'
    {0x18,0x3C,0x66,0x66,0x7E,0x66,0x66,0x00}, // 'A'
    {0x7C,0x66,0x66,0x7C,0x66,0x66,0x7C,0x00}, // 'B'
    {0x3C,0x66,0x60,0x60,0x60,0x66,0x3C,0x00}, // 'C'
    {0x78,0x6C,0x66,0x66,0x66,0x6C,0x78,0x00}, // 'D'
    {0x7E,0x60,0x60,0x7C,0x60,0x60,0x7E,0x00}, // 'E'
    {0x7E,0x60,0x60,0x7C,0x60,0x60,0x60,0x00}, // 'F'
    {0x3C,0x66,0x60,0x6E,0x66,0x66,0x3B,0x00}, // 'G'
    {0x66,0x66,0x66,0x7E,0x66,0x66,0x66,0x00}, // 'H'
    {0x3C,0x18,0x18,0x18,0x18,0x18,0x3C,0x00}, // 'I'
    {0x1F,0x0C,0x0C,0x0C,0x0C,0x6C,0x38,0x00}, // 'J'
    {0x66,0x6C,0x78,0x70,0x78,0x6C,0x66,0x00}, // 'K'
    {0x60,0x60,0x60,0x60,0x60,0x60,0x7E,0x00}, // 'L'
    {0x63,0x77,0x7F,0x6B,0x63,0x63,0x63,0x00}, // 'M'
    {0x66,0x76,0x7E,0x7E,0x6E,0x66,0x66,0x00}, // 'N'
    {0x3C,0x66,0x66,0x66,0x66,0x66,0x3C,0x00}, // 'O'
    {0x7C,0x66,0x66,0x7C,0x60,0x60,0x60,0x00}, // 'P'
    {0x3C,0x66,0x66,0x66,0x66,0x3C,0x0E,0x00}, // 'Q'
    {0x7C,0x66,0x66,0x7C,0x70,0x68,0x66,0x00}, // 'R'
    {0x3C,0x66,0x60,0x3C,0x06,0x66,0x3C,0x00}, // 'S'
    {0x7E,0x18,0x18,0x18,0x18,0x18,0x18,0x00}, // 'T'
    {0x66,0x66,0x66,0x66,0x66,0x66,0x3C,0x00}, // 'U'
    {0x66,0x66,0x66,0x66,0x66,0x3C,0x18,0x00}, // 'V'
    {0x63,0x63,0x63,0x6B,0x7F,0x77,0x63,0x00}, // 'W'
    {0x66,0x66,0x3C,0x18,0x3C,0x66,0x66,0x00}, // 'X'
    {0x66,0x66,0x66,0x3C,0x18,0x18,0x18,0x00}, // 'Y'
    {0x7E,0x06,0x0C,0x18,0x30,0x60,0x7E,0x00}, // 'Z'
    {0x3C,0x30,0x30,0x30,0x30,0x30,0x3C,0x00}, // '['
    {0x00,0x60,0x30,0x18,0x0C,0x06,0x03,0x00}, // '\'
    {0x3C,0x0C,0x0C,0x0C,0x0C,0x0C,0x3C,0x00}, // ']'
    {0x10,0x38,0x6C,0x00,0x00,0x00,0x00,0x00}, // '^'
    {0x00,0x00,0x00,0x00,0x00,0x00,0xFF,0x00}, // '_'
    {0x30,0x18,0x0C,0x00,0x00,0x00,0x00,0x00}, // '`'
    {0x00,0x00,0x3C,0x06,0x3E,0x66,0x3E,0x00}, // 'a'
    {0x60,0x60,0x7C,0x66,0x66,0x66,0x7C,0x00}, // 'b'
    {0x00,0x00,0x3C,0x60,0x60,0x66,0x3C,0x00}, // 'c'
    {0x06,0x06,0x3E,0x66,0x66,0x66,0x3E,0x00}, // 'd'
    {0x00,0x00,0x3C,0x66,0x7E,0x60,0x3C,0x00}, // 'e'
    {0x1C,0x30,0x7C,0x30,0x30,0x30,0x30,0x00}, // 'f'
    {0x00,0x00,0x3E,0x66,0x66,0x3E,0x06,0x3C}, // 'g'
    {0x60,0x60,0x7C,0x66,0x66,0x66,0x66,0x00}, // 'h'
    {0x18,0x00,0x38,0x18,0x18,0x18,0x3C,0x00}, // 'i'
    {0x06,0x00,0x06,0x06,0x06,0x06,0x66,0x3C}, // 'j'
    {0x60,0x60,0x6C,0x78,0x78,0x6C,0x66,0x00}, // 'k'
    {0x38,0x18,0x18,0x18,0x18,0x18,0x3C,0x00}, // 'l'
    {0x00,0x00,0x66,0x7F,0x7F,0x6B,0x63,0x00}, // 'm'
    {0x00,0x00,0x7C,0x66,0x66,0x66,0x66,0x00}, // 'n'
    {0x00,0x00,0x3C,0x66,0x66,0x66,0x3C,0x00}, // 'o'
    {0x00,0x00,0x7C,0x66,0x66,0x7C,0x60,0x60}, // 'p'
    {0x00,0x00,0x3E,0x66,0x66,0x3E,0x06,0x06}, // 'q'
    {0x00,0x00,0x7C,0x66,0x60,0x60,0x60,0x00}, // 'r'
    {0x00,0x00,0x3E,0x60,0x3C,0x06,0x7C,0x00}, // 's'
    {0x18,0x18,0x7E,0x18,0x18,0x18,0x0E,0x00}, // 't'
    {0x00,0x00,0x66,0x66,0x66,0x66,0x3E,0x00}, // 'u'
    {0x00,0x00,0x66,0x66,0x66,0x3C,0x18,0x00}, // 'v'
    {0x00,0x00,0x63,0x6B,0x7F,0x77,0x63,0x00}, // 'w'
    {0x00,0x00,0x66,0x3C,0x18,0x3C,0x66,0x00}, // 'x'
    {0x00,0x00,0x66,0x66,0x66,0x3E,0x06,0x3C}, // 'y'
    {0x00,0x00,0x7E,0x0C,0x18,0x30,0x7E,0x00}, // 'z'
    {0x0E,0x18,0x18,0x30,0x18,0x18,0x0E,0x00}, // '{'
    {0x18,0x18,0x18,0x00,0x18,0x18,0x18,0x00}, // '|'
    {0x70,0x18,0x18,0x0C,0x18,0x18,0x70,0x00}, // '}'
    {0x3B,0x6E,0x00,0x00,0x00,0x00,0x00,0x00}  // '~'
};

struct NativeWindow {
    int width = 800;
    int height = 600;
    bool shouldClose = false;
    bool isFullscreen = false;
    bool hasFocus = false; // updated by WM_SETFOCUS/KILLFOCUS (Win32) and FocusIn/FocusOut (X11); macOS queries NSWindow live instead
    int activeCameraId = -1; // -1 = no camera bound, cube/mesh render falls back to a default camera at the origin
    int activeLightId = -1;  // -1 = no light bound, faces render at flat/full brightness (old behavior)
    int aliasQuality2D = 0;  // anti-aliasing level for 2D primitives (lines, circles, filled polygons); 0 = original hard edges
    int aliasQuality3D = 0;  // anti-aliasing level for 3D primitives (cube/mesh edges, points, solid faces); 0 = original hard edges
    std::vector<uint32_t> canvasBuffer;

    // Per-pixel view-space depth for 3D draws ONLY (draw_cube/draw_mesh) --
    // this is what makes objects from SEPARATE draw calls occlude each
    // other correctly by actual distance instead of just draw order. 2D
    // primitives (rects/lines/circles/polygons/text) never touch this --
    // they're always drawn as flat overlay, same as before. Sentinel
    // kDepthFar means "nothing drawn here yet"; cleared every ClearCanvas.
    std::vector<float> depthBuffer;

    // ---- 3D drawing backend ----
    // The 3D scene is drawn through ONE interface (DrawBackendNS::DrawBackend), so the draw calls never care
    // which renderer is behind it:
    //   "opengl"   OpenGL 3.3 core         (GPU, loaded at run time)
    //   "vulkan"   Vulkan 1.1              (GPU, loaded at run time)
    //   "software" tiled, threaded, SIMD   (CPU, the engine's own renderer)
    //   "cpu"      the original single-threaded rasteriser; `backend` is null and draws go into canvasBuffer
    // `renderer` is what this window is ACTUALLY using (it can differ from what was asked for if that one
    // could not start). Textures are cached per backend, never shared between windows.
    std::unique_ptr<DrawBackendNS::DrawBackend> backend;
    std::string renderer = "cpu";
    std::string rendererNote;          // why the requested renderer was not used, or empty
    std::string glInitFailure;         // Linux: why the OpenGL-capable window could not be made, or empty
    float clearR = 0.094f, clearG = 0.094f, clearB = 0.094f;
    PlatformWindow platform;
};

// ---------------------------------------------------------------------
// RENDERER CHOICE
// ---------------------------------------------------------------------
// Names are lowercase strings. "auto" tries opengl, then vulkan, then software.
//   "auto" | "opengl" | "vulkan" | "software" | "cpu"      ("gpu" is accepted as an alias for "auto")
// A window can ask for one in window_create, change it later with set_renderer, or leave it to the
// process-wide default below, which comes from the MAXCORE_RENDERER environment variable.
static std::string NormalizeRendererName(std::string v) {
    for (auto& ch : v) ch = (char)std::tolower((unsigned char)ch);
    if (v == "gl" || v == "ogl") return "opengl";
    if (v == "vk") return "vulkan";
    if (v == "soft" || v == "sw" || v == "threaded") return "software";
    if (v == "gpu" || v == "default" || v.empty()) return "auto";
    if (v == "off" || v == "none" || v == "disabled" || v == "raster") return "cpu";
    if (v == "auto" || v == "opengl" || v == "vulkan" || v == "software" || v == "cpu") return v;
    return "";                        // unknown
}
// The default for windows that do not ask for anything. Read once per process; an unknown value means "auto".
static std::string DefaultRendererName() {
    static const std::string name = [] {
        const char* v = std::getenv("MAXCORE_RENDERER");
        if (!v) return std::string("auto");
        std::string n = NormalizeRendererName(v);
        return n.empty() ? std::string("auto") : n;
    }();
    return name;
}

static constexpr float kDepthFar = (std::numeric_limits<float>::max)();

#if !defined(_WIN32) && !defined(_WIN64) && !defined(__APPLE__)
// Body of TryInitX11Gpu. Declared near the top of the file with the other
// X11/GLX code, but defined here because it needs the complete NativeWindow.
static bool TryInitX11Gpu(NativeWindow* win, Display* display, int screen, Window root, const char* title, int width, int height) {
    void* libGL = dlopen("libGL.so.1", RTLD_LAZY | RTLD_LOCAL);
    if (!libGL) { win->glInitFailure = "libGL.so.1 is not installed"; return false; }

    auto glXChooseVisual = (glXChooseVisual_fn)dlsym(libGL, "glXChooseVisual");
    auto glXCreateContext = (glXCreateContext_fn)dlsym(libGL, "glXCreateContext");
    X11GpuFunctions gpu;
    gpu.libGLHandle = libGL;
    gpu.glXMakeCurrent = (glXMakeCurrent_fn)dlsym(libGL, "glXMakeCurrent");
    gpu.glXSwapBuffers = (glXSwapBuffers_fn)dlsym(libGL, "glXSwapBuffers");
    gpu.glXDestroyContext = (glXDestroyContext_fn)dlsym(libGL, "glXDestroyContext");
    gpu.glClearColor = (glClearColor_fn)dlsym(libGL, "glClearColor");
    gpu.glClear = (glClear_fn)dlsym(libGL, "glClear");
    gpu.glViewport = (glViewport_fn)dlsym(libGL, "glViewport");
    gpu.glMatrixMode = (glMatrixMode_fn)dlsym(libGL, "glMatrixMode");
    gpu.glLoadIdentity = (glLoadIdentity_fn)dlsym(libGL, "glLoadIdentity");
    gpu.glOrtho = (glOrtho_fn)dlsym(libGL, "glOrtho");
    gpu.glEnable = (glEnable_fn)dlsym(libGL, "glEnable");
    gpu.glGenTextures = (glGenTextures_fn)dlsym(libGL, "glGenTextures");
    gpu.glDeleteTextures = (glDeleteTextures_fn)dlsym(libGL, "glDeleteTextures");
    gpu.glBindTexture = (glBindTexture_fn)dlsym(libGL, "glBindTexture");
    gpu.glTexParameteri = (glTexParameteri_fn)dlsym(libGL, "glTexParameteri");
    gpu.glTexImage2D = (glTexImage2D_fn)dlsym(libGL, "glTexImage2D");
    gpu.glBegin = (glBegin_fn)dlsym(libGL, "glBegin");
    gpu.glEnd = (glEnd_fn)dlsym(libGL, "glEnd");
    gpu.glTexCoord2f = (glTexCoord2f_fn)dlsym(libGL, "glTexCoord2f");
    gpu.glVertex2f = (glVertex2f_fn)dlsym(libGL, "glVertex2f");

    bool allResolved = glXChooseVisual && glXCreateContext && gpu.glXMakeCurrent && gpu.glXSwapBuffers &&
        gpu.glXDestroyContext && gpu.glClearColor && gpu.glClear && gpu.glViewport && gpu.glMatrixMode &&
        gpu.glLoadIdentity && gpu.glOrtho && gpu.glEnable && gpu.glGenTextures && gpu.glDeleteTextures &&
        gpu.glBindTexture && gpu.glTexParameteri && gpu.glTexImage2D && gpu.glBegin && gpu.glEnd &&
        gpu.glTexCoord2f && gpu.glVertex2f;
    if (!allResolved) { win->glInitFailure = "libGL.so.1 is missing GLX functions"; dlclose(libGL); return false; }

    int attribs[] = { kGlxRgba, kGlxDepthSize, 24, kGlxDoublebuffer, 0 };
    XVisualInfo* visual = glXChooseVisual(display, screen, attribs);
    if (!visual) { win->glInitFailure = "no GLX visual with a depth buffer is available on this display"; dlclose(libGL); return false; }

    Colormap colormap = XCreateColormap(display, root, visual->visual, AllocNone);

    XSetWindowAttributes attrs{};
    attrs.colormap = colormap;
    attrs.border_pixel = 0;
    attrs.event_mask = ExposureMask | KeyPressMask | StructureNotifyMask | FocusChangeMask;

    Window glxWindow = XCreateWindow(
        display, root, 10, 10, width, height, 1,
        visual->depth, InputOutput, visual->visual,
        CWColormap | CWBorderPixel | CWEventMask, &attrs
    );

    GLXContext_t context = glXCreateContext(display, visual, nullptr, True);
    XFree(visual);
    if (!context) { win->glInitFailure = "glXCreateContext failed"; XFreeColormap(display, colormap); XDestroyWindow(display, glxWindow); dlclose(libGL); return false; }

    if (!gpu.glXMakeCurrent(display, (GLXDrawable_t)glxWindow, context)) {
        win->glInitFailure = "glXMakeCurrent failed";
        gpu.glXDestroyContext(display, context);
        XFreeColormap(display, colormap);
        XDestroyWindow(display, glxWindow);
        dlclose(libGL);
        return false;
    }

    // Committed -- wire everything onto the real window/platform now.
    win->platform.window = glxWindow;
    win->platform.gpuActive = true;
    win->platform.glxContext = context;
    win->platform.colormap = colormap;
    win->platform.gpu = gpu;

    XMapWindow(display, glxWindow);
    XStoreName(display, glxWindow, title);

    gpu.glGenTextures(1, &win->platform.textureId);
    gpu.glBindTexture(kGlTexture2D, win->platform.textureId);
    gpu.glTexParameteri(kGlTexture2D, kGlTextureMinFilter, kGlNearest);
    gpu.glTexParameteri(kGlTexture2D, kGlTextureMagFilter, kGlNearest);

    return true;
}
#endif

static std::unordered_map<int, NativeWindow*> g_windows;

#if defined(__APPLE__)
// =========================================================================
// macOS WINDOW EVENTS: close button, Dock restore, launch.
// =========================================================================
// The window is made from C++ through the Objective-C runtime, so nothing was listening for Cocoa's own notifications:
//   * Pressing the red close button ran AppKit's default (close the window) and the script was never told, so should_close
//     never turned true. A WINDOW DELEGATE now receives windowShouldClose:, records the request, and keeps the window open so
//     the script decides when it goes (the same contract as Windows' WM_CLOSE and X11's close request).
//   * Clicking the Dock icon of a minimized window sends the app a "reopen" event. With no application delegate it went
//     nowhere. An APPLICATION DELEGATE now handles applicationShouldHandleReopen:hasVisibleWindows: and restores the window
//     itself. The hasVisibleWindows flag AppKit passes is NOT trusted (it is YES even when the only window is minimized).
//
// One delegate class serves both roles. It is built at run time (objc_allocateClassPair) because this file has no
// Objective-C syntax. Every method's type string below is its exact encoding: a wrong one is not a compile error, it is a crash
// the first time Cocoa calls the method, so each is spelled out and checked by tests/macos/encoding_check.
namespace MacWin {

// What the red close button does. The script decides when a window really closes (as on Windows, where WM_CLOSE only sets a
// flag, and on X11): the click RECORDS the request and the window stays open, so should_close() turns true and the script can
// save, confirm, and then call destroy. Returns whether AppKit may close the window itself (never, here).
struct CloseDecision { bool markShouldClose; bool allowAppKitToClose; };
inline CloseDecision OnCloseButton(bool alreadyRequested) { (void)alreadyRequested; return { true, false }; }

// One window's state, as read from NSWindow.
struct WinState { uintptr_t handle; bool miniaturized; bool visible; bool destroying; };

// What to do when the Dock icon is clicked (applicationShouldHandleReopen:hasVisibleWindows:).
// `hasVisibleWindowsFlag` is what AppKit passed in. It is NOT trusted: AppKit reports YES even when the only window is
// minimized, which is exactly the situation that must restore it. The app's own windows are inspected instead.
struct ReopenDecision {
    std::vector<uintptr_t> toDeminiaturize;     // windows to restore from the Dock
    uintptr_t              toBringForward = 0;  // window to make key and order front (0 = none)
    bool                   activateApp = true;
    bool                   appKitShouldDoItsOwnThing = false;   // return value: we handled it, so NO
};
inline ReopenDecision OnReopen(const std::vector<WinState>& wins, bool hasVisibleWindowsFlag) {
    (void)hasVisibleWindowsFlag;
    ReopenDecision d;
    uintptr_t firstUsable = 0, firstVisible = 0;
    for (const WinState& w : wins) {
        if (w.destroying) continue;
        if (!firstUsable) firstUsable = w.handle;
        if (w.miniaturized) d.toDeminiaturize.push_back(w.handle);
        else if (w.visible && !firstVisible) firstVisible = w.handle;
    }
    // Prefer a window that is already on screen; otherwise the first one just restored; otherwise any live one (it may be hidden).
    d.toBringForward = firstVisible ? firstVisible : (!d.toDeminiaturize.empty() ? d.toDeminiaturize.front() : firstUsable);
    d.activateApp = true;
    d.appKitShouldDoItsOwnThing = false;
    return d;
}

// Closing the last window must not quit the process: the script owns the lifetime (it polls should_close).
inline bool ShouldTerminateAfterLastWindowClosed() { return false; }

} // namespace MacWin

// Objective-C's BOOL is `signed char` on Intel and `bool` on Apple Silicon, so its type-encoding letter differs ('c' vs 'B').
#if defined(__x86_64__)
    typedef signed char ObjcBool;
    #define OBJC_BOOL_ENC "c"
#else
    typedef bool ObjcBool;
    #define OBJC_BOOL_ENC "B"
#endif

static std::unordered_map<uintptr_t, NativeWindow*> g_macWindowByHandle;   // NSWindow* -> its NativeWindow, so a callback can find it
static id g_macDelegate = nullptr;                                          // the one shared delegate instance
static bool g_macAppReady = false;
static bool g_macIconSetByScript = false;    // set_window_icon ran: never overwrite the script's icon with the default
static id   g_macIconImage = nullptr;        // the icon the Dock tile SHOULD show (the script's, or the default). Owned here, one reference.
static int  g_macIconReassertLeft = 0;       // how many more poll passes should put g_macIconImage back on the Dock tile

// Sets the Dock tile and the application icon. Two calls on purpose:
//   * setApplicationIconImage: changes what Cmd-Tab and the app switcher show.
//   * the dock tile's own view makes the Dock itself redraw. For an unbundled process that is not a bundled app, the Dock keeps
//     the icon of the process that LAUNCHED it (the "responsible process": VS Code, Terminal) until its tile is told to redraw.
static void MacShowIcon(id app) {
    if (!g_macIconImage) return;
    msgSend<void>(app, sel_registerName("setApplicationIconImage:"), g_macIconImage);
    id tile = msgSend<id>(app, sel_registerName("dockTile"));
    if (tile) msgSend<void>(tile, sel_registerName("display"));
}
// Replaces the remembered icon (taking one reference to `image`) and shows it now. It is shown again over the next few poll
// passes, because macOS attributes an unbundled process to its launcher only AFTER the app has activated and handled its first
// events, and that step can put the launcher's icon back over one set earlier.
static void MacSetIcon(id app, id image) {
    if (g_macIconImage && g_macIconImage != image) msgSend<void>(g_macIconImage, sel_registerName("release"));
    g_macIconImage = image;
    MacShowIcon(app);
    g_macIconReassertLeft = 90;      // about one and a half seconds at 60 polls a second, then it stops: no per-frame cost
}

// Gives the process an icon of its own. A plain executable launched from a terminal has no bundle, so macOS shows the PARENT's
// icon (VS Code, Terminal) on its Dock tile and in Cmd-Tab. That looks like the app "inheriting" another program's identity.
// Until the script supplies its own icon (set_window_icon), a neutral rounded tile is drawn in memory and used instead, so the
// Dock tile is clearly this program's. Built with CoreGraphics from raw pixels: no image file, no extra dependency.
static void MacApplyDefaultIcon(id app) {
    const int N = 256;
    std::vector<uint8_t> px((size_t)N * N * 4, 0);
    const float r = 52.0f, cx = N * 0.5f, cy = N * 0.5f, half = N * 0.5f - 12.0f;       // rounded square, radius r
    for (int y = 0; y < N; ++y) for (int x = 0; x < N; ++x) {
        const float dx = std::fabs((float)x + 0.5f - cx) - (half - r), dy = std::fabs((float)y + 0.5f - cy) - (half - r);
        const float ox = dx > 0 ? dx : 0.0f, oy = dy > 0 ? dy : 0.0f;
        const float d = std::sqrt(ox * ox + oy * oy) - r;                                   // signed distance to the tile edge
        float a = 0.5f - d; a = a < 0 ? 0 : a > 1 ? 1 : a;                                  // one pixel of antialiasing
        const float t = (float)y / (float)N;                                                // top-to-bottom gradient
        const uint8_t R = (uint8_t)(70 + 40 * t), G = (uint8_t)(110 + 50 * t), B = (uint8_t)(210 - 30 * t);
        uint8_t* o = &px[((size_t)y * N + x) * 4];                                          // premultiplied RGBA, as the bitmap context expects
        o[0] = (uint8_t)(R * a); o[1] = (uint8_t)(G * a); o[2] = (uint8_t)(B * a); o[3] = (uint8_t)(255 * a);
    }
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGContextRef ctx = CGBitmapContextCreate(px.data(), N, N, 8, (size_t)N * 4, cs, kCGImageAlphaPremultipliedLast | kCGBitmapByteOrder32Big);
    CGColorSpaceRelease(cs);
    if (!ctx) return;
    CGImageRef cg = CGBitmapContextCreateImage(ctx);       // copies the pixels, so `px` may go out of scope
    CGContextRelease(ctx);
    if (!cg) return;
    id image = msgSend<id>(msgSend<id>(reinterpret_cast<id>(objc_getClass("NSImage")), sel_registerName("alloc")),
        sel_registerName("initWithCGImage:size:"), cg, CGSizeMake(N, N));
    CGImageRelease(cg);
    if (!image) return;
    MacSetIcon(app, image);          // takes over the reference from initWithCGImage
}

static NativeWindow* MacWindowFor(id nsWindow) {
    auto it = g_macWindowByHandle.find(reinterpret_cast<uintptr_t>(nsWindow));
    return it == g_macWindowByHandle.end() ? nullptr : it->second;
}

// -[NSWindowDelegate windowShouldClose:]  (BOOL, id sender)
static ObjcBool MacWindowShouldClose(id /*self*/, SEL /*cmd*/, id sender) {
    if (NativeWindow* w = MacWindowFor(sender)) {
        const MacWin::CloseDecision d = MacWin::OnCloseButton(w->shouldClose);
        if (d.markShouldClose) w->shouldClose = true;
        return d.allowAppKitToClose ? 1 : 0;
    }
    return 1;       // not one of ours (e.g. an alert panel): let AppKit close it normally
}
// -[NSWindowDelegate windowDidBecomeKey:] / windowDidResignKey:  (void, id notification)
static void MacWindowDidBecomeKey(id, SEL, id note) { if (NativeWindow* w = MacWindowFor(msgSend<id>(note, sel_registerName("object")))) w->hasFocus = true; }
static void MacWindowDidResignKey(id, SEL, id note) { if (NativeWindow* w = MacWindowFor(msgSend<id>(note, sel_registerName("object")))) w->hasFocus = false; }

// -[NSApplicationDelegate applicationShouldHandleReopen:hasVisibleWindows:]  (BOOL, id app, BOOL flag)
static ObjcBool MacAppShouldHandleReopen(id, SEL, id app, ObjcBool flag) {
    std::vector<MacWin::WinState> states; states.reserve(g_macWindowByHandle.size());
    for (auto& kv : g_macWindowByHandle) {
        id nsw = reinterpret_cast<id>(kv.first);
        states.push_back({ kv.first, msgSend<bool>(nsw, sel_registerName("isMiniaturized")), msgSend<bool>(nsw, sel_registerName("isVisible")), false });
    }
    const MacWin::ReopenDecision d = MacWin::OnReopen(states, flag != 0);
    for (uintptr_t h : d.toDeminiaturize) msgSend<void>(reinterpret_cast<id>(h), sel_registerName("deminiaturize:"), static_cast<id>(nullptr));
    if (d.activateApp) msgSend<void>(app, sel_registerName("activateIgnoringOtherApps:"), true);
    if (d.toBringForward) msgSend<void>(reinterpret_cast<id>(d.toBringForward), sel_registerName("makeKeyAndOrderFront:"), static_cast<id>(nullptr));
    return d.appKitShouldDoItsOwnThing ? 1 : 0;
}
// -[NSApplicationDelegate applicationShouldTerminateAfterLastWindowClosed:]  (BOOL, id app)
static ObjcBool MacAppShouldTerminateAfterLastWindowClosed(id, SEL, id) { return MacWin::ShouldTerminateAfterLastWindowClosed() ? 1 : 0; }

// Builds the delegate class once and returns a shared instance. Returns nullptr (and leaves the window working, just without
// close and reopen events) if the runtime refuses, rather than crashing.
static id MacEnsureDelegate() {
    if (g_macDelegate) return g_macDelegate;
    const char* className = "MaxCoreWindowDelegate";
    Class cls = objc_getClass(className) ? reinterpret_cast<Class>(objc_getClass(className)) : nullptr;
    if (!cls) {
        cls = objc_allocateClassPair(reinterpret_cast<Class>(objc_getClass("NSObject")), className, 0);
        if (!cls) return nullptr;
        class_addMethod(cls, sel_registerName("windowShouldClose:"), reinterpret_cast<IMP>(MacWindowShouldClose), OBJC_BOOL_ENC "@:@");
        class_addMethod(cls, sel_registerName("windowDidBecomeKey:"), reinterpret_cast<IMP>(MacWindowDidBecomeKey), "v@:@");
        class_addMethod(cls, sel_registerName("windowDidResignKey:"), reinterpret_cast<IMP>(MacWindowDidResignKey), "v@:@");
        class_addMethod(cls, sel_registerName("applicationShouldHandleReopen:hasVisibleWindows:"), reinterpret_cast<IMP>(MacAppShouldHandleReopen), OBJC_BOOL_ENC "@:@" OBJC_BOOL_ENC);
        class_addMethod(cls, sel_registerName("applicationShouldTerminateAfterLastWindowClosed:"), reinterpret_cast<IMP>(MacAppShouldTerminateAfterLastWindowClosed), OBJC_BOOL_ENC "@:@");
        objc_registerClassPair(cls);
    }
    g_macDelegate = msgSend<id>(msgSend<id>(reinterpret_cast<id>(cls), sel_registerName("alloc")), sel_registerName("init"));
    return g_macDelegate;
}
#endif // __APPLE__


// The single place a window's drawable size changes. Every platform calls
// this with its CLIENT area size (the part you draw into, top-left origin),
// whether the change came from Lua, the user dragging an edge, fullscreen, or
// the OS. Keeping one implementation is what keeps the canvas, depth buffer,
// GPU viewport and get_mouse_position agreeing on every OS.
static void ApplyClientSize(NativeWindow* win, int w, int h) {
    if (!win || w <= 0 || h <= 0) return;
    if (w == win->width && h == win->height && win->canvasBuffer.size() == (size_t)w * h) return;
    win->width = w;
    win->height = h;
    win->canvasBuffer.assign((size_t)w * h, 0xFF181818);
    win->depthBuffer.assign((size_t)w * h, kDepthFar);
#if defined(_WIN32) || defined(_WIN64)
    win->platform.bmi.bmiHeader.biWidth = w;
    win->platform.bmi.bmiHeader.biHeight = -h;
#endif
    if (win->backend) win->backend->Resize(w, h);
}
// Single owner of every pixel buffer (see texture_store.hpp). Replaces the
// old raw map so destroy_image can actually free memory and so a draw call
// can hold a safe snapshot of an image that gets destroyed mid-frame.
static Graphics::ImageRegistry g_images;
// Per-mesh/cube texture bindings, keyed by a caller-chosen object key. Holds
// image IDs only (never pixels), so it cannot keep an image alive.
static std::unordered_map<int, Graphics::TextureSet> g_textureSets;
static int g_next_texture_set_id = 1;
static std::unordered_map<int, Graphics::Camera> g_cameras;
static std::unordered_map<int, Graphics::Light> g_lights;
static int g_next_window_id = 1;
static int g_next_camera_id = 1;
static int g_next_light_id = 1;

#if defined(_WIN32) || defined(_WIN64)
    static LRESULT CALLBACK Win32Proc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        NativeWindow* win = reinterpret_cast<NativeWindow*>(GetWindowLongPtr(hwnd, GWLP_USERDATA));
        switch (msg) {
            case WM_SETFOCUS:
                if (win) win->hasFocus = true;
                return 0;
            case WM_KILLFOCUS:
                if (win) win->hasFocus = false;
                return 0;
            case WM_SIZE:
                // The client area changed (user dragged an edge, maximised,
                // restored). Keep the canvas, depth buffer and GPU viewport
                // equal to it so drawing and get_mouse_position still agree.
                // A minimised window reports 0x0; leave the buffers alone.
                if (win && wParam != SIZE_MINIMIZED) ApplyClientSize(win, LOWORD(lParam), HIWORD(lParam));
                return 0;
            case WM_CLOSE:
                if (win) win->shouldClose = true;
                return 0;
            case WM_DESTROY:
                PostQuitMessage(0);
                return 0;
        }
        return DefWindowProcA(hwnd, msg, wParam, lParam);
    }

    // Windows takes the OUTER size (frame, title bar and borders included) when
    // creating or resizing a window, but everything in this engine, the
    // canvas, the depth buffer, the GPU viewport and get_mouse_position, means
    // the CLIENT area: the part you draw into, measured from its top-left.
    // Passing width/height straight through made the drawable area smaller
    // than the canvas (the bottom and right edges were cut off and the cursor
    // no longer lined up with canvas pixels). This turns the size you want to
    // draw into the outer size Windows needs for that.
    static void ClientToOuterSize(DWORD style, DWORD exStyle, int clientW, int clientH, int& outerW, int& outerH) {
        RECT r = { 0, 0, clientW, clientH };
        if (AdjustWindowRectEx(&r, style, FALSE, exStyle)) {
            outerW = r.right - r.left;
            outerH = r.bottom - r.top;
        } else {
            outerW = clientW; outerH = clientH; // could not measure: keep the old behaviour
        }
    }
#endif

// =========================================================================
// HELPER RASTERIZER FOR FILLED TRIANGLES
// =========================================================================
static void FillTriangle(uint32_t* buffer, int width, int height, Graphics::Vec2 p0, Graphics::Vec2 p1, Graphics::Vec2 p2, uint32_t color, int quality = 0) {
    int minX = (std::max)(0, (int)std::floor((std::min)({p0.x, p1.x, p2.x})));
    int maxX = (std::min)(width - 1, (int)std::ceil((std::max)({p0.x, p1.x, p2.x})));
    int minY = (std::max)(0, (int)std::floor((std::min)({p0.y, p1.y, p2.y})));
    int maxY = (std::min)(height - 1, (int)std::ceil((std::max)({p0.y, p1.y, p2.y})));

    auto edge = [](Graphics::Vec2 a, Graphics::Vec2 b, float px, float py) {
        return (px - a.x) * (b.y - a.y) - (py - a.y) * (b.x - a.x);
    };

    float area = edge(p0, p1, p2.x, p2.y);
    if (std::abs(area) < 0.0001f) return;

    if (quality < 1) {
        for (int y = minY; y <= maxY; ++y) {
            for (int x = minX; x <= maxX; ++x) {
                float px = x + 0.5f;
                float py = y + 0.5f;

                float w0 = edge(p1, p2, px, py);
                float w1 = edge(p2, p0, px, py);
                float w2 = edge(p0, p1, px, py);

                if ((area > 0 && w0 >= 0 && w1 >= 0 && w2 >= 0) ||
                    (area < 0 && w0 <= 0 && w1 <= 0 && w2 <= 0)) {
                    buffer[y * width + x] = color;
                }
            }
        }
        return;
    }

    // Anti-aliased path: same inside/outside edge-function test, just
    // supersampled per pixel so shared/silhouette edges -- very visible on
    // cube/mesh faces and filled 2D polygons -- get smooth coverage
    // instead of a jagged hard boundary.
    Graphics::RasterizeAA(buffer, width, height, minX, maxX, minY, maxY, color, quality, [&](float px, float py) {
        float w0 = edge(p1, p2, px, py);
        float w1 = edge(p2, p0, px, py);
        float w2 = edge(p0, p1, px, py);
        return (area > 0 && w0 >= 0 && w1 >= 0 && w2 >= 0) ||
               (area < 0 && w0 <= 0 && w1 <= 0 && w2 <= 0);
    });
}

// Depth-tested variant of FillTriangle, used ONLY by draw_cube/draw_mesh
// (real 3D geometry that can occlude other separately-drawn 3D objects).
// z0/z1/z2 are each vertex's view-space depth (smaller = closer to the
// camera, since the camera looks down +Z -- see Graphics::WorldToView).
// Per pixel: interpolate depth from the same barycentric weights already
// used for the inside/outside test, and only draw (and claim the depth
// buffer) if this pixel is closer than whatever's already there. This is
// what makes two SEPARATE draw_cube/draw_mesh calls occlude each other by
// actual distance instead of by draw order -- the per-mesh avgZ sort
// upstream only ever ordered a single mesh's OWN faces against each
// other, never against a different object's geometry.
static void FillTriangleDepth(uint32_t* buffer, float* depthBuffer, int width, int height, Graphics::Vec2 p0, Graphics::Vec2 p1, Graphics::Vec2 p2, float z0, float z1, float z2, uint32_t color, int quality = 0) {
    int minX = (std::max)(0, (int)std::floor((std::min)({p0.x, p1.x, p2.x})));
    int maxX = (std::min)(width - 1, (int)std::ceil((std::max)({p0.x, p1.x, p2.x})));
    int minY = (std::max)(0, (int)std::floor((std::min)({p0.y, p1.y, p2.y})));
    int maxY = (std::min)(height - 1, (int)std::ceil((std::max)({p0.y, p1.y, p2.y})));

    auto edge = [](Graphics::Vec2 a, Graphics::Vec2 b, float px, float py) {
        return (px - a.x) * (b.y - a.y) - (py - a.y) * (b.x - a.x);
    };

    float area = edge(p0, p1, p2.x, p2.y);
    if (std::abs(area) < 0.0001f) return;

    int q = (std::max)(1, quality);

    for (int y = minY; y <= maxY; ++y) {
        for (int x = minX; x <= maxX; ++x) {
            float px = x + 0.5f;
            float py = y + 0.5f;

            float w0 = edge(p1, p2, px, py);
            float w1 = edge(p2, p0, px, py);
            float w2 = edge(p0, p1, px, py);

            bool inside = (area > 0 && w0 >= 0 && w1 >= 0 && w2 >= 0) ||
                          (area < 0 && w0 <= 0 && w1 <= 0 && w2 <= 0);
            if (!inside) continue;

            // Barycentric weights (w0/area, w1/area, w2/area correspond to
            // p0, p1, p2 respectively -- w0 comes from the edge opposite p0).
            float depth = (w0 * z0 + w1 * z1 + w2 * z2) / area;

            int idx = y * width + x;
            if (depth >= depthBuffer[idx]) continue; // something closer already occupies this pixel

            if (quality < 1) {
                buffer[idx] = color;
            } else {
                // Same supersampled coverage idea as RasterizeAA, just
                // inlined here so the depth test/write above can gate it.
                float coverage = 0.0f;
                for (int sy = 0; sy < q; ++sy) {
                    for (int sx = 0; sx < q; ++sx) {
                        float spx = x + (sx + 0.5f) / (float)q;
                        float spy = y + (sy + 0.5f) / (float)q;
                        float sw0 = edge(p1, p2, spx, spy);
                        float sw1 = edge(p2, p0, spx, spy);
                        float sw2 = edge(p0, p1, spx, spy);
                        bool sInside = (area > 0 && sw0 >= 0 && sw1 >= 0 && sw2 >= 0) ||
                                       (area < 0 && sw0 <= 0 && sw1 <= 0 && sw2 <= 0);
                        if (sInside) coverage += 1.0f;
                    }
                }
                coverage /= (float)(q * q);
                if (coverage <= 0.0f) continue;
                Graphics::BlendPixel(buffer, width, height, x, y, color, coverage);
            }

            depthBuffer[idx] = depth;
        }
    }
}


// =========================================================================
// WHOLE-POLYGON FILL (no internal seams, fast anti-aliasing)
// =========================================================================
// Fills ONE convex polygon in a single pass, instead of as a fan of
// triangles. With 3D anti-aliasing on, filling triangle by triangle left a
// faint line along the shared diagonal of every quad: a pixel on that
// diagonal is, say, half covered by each triangle, the first one blends at
// half strength, and the depth test then rejects the second (equal depth),
// so the pixel ends up half dark where the surface is solid. A whole-polygon
// fill has no internal edges, so only the real OUTLINE of the face is ever
// anti-aliased and the interior is always fully opaque.
//
// WHY IT IS FAST
//   The expensive part of anti-aliasing is the q*q coverage samples per
//   pixel, and almost every pixel of a big face is nowhere near an edge.
//   Each edge is a linear function of (x, y), so for one scanline it is
//   "base + x * step". For every row this works out the span of pixels that
//   can possibly be inside (no visiting the empty corners of a bounding
//   box), and splits it into
//     - INTERIOR pixels: all four pixel corners are inside every edge, so
//       the pixel is fully covered. Written directly: no samples, no blend.
//     - EDGE pixels: only these run the q*q sub-samples, with the edge
//       values stepped incrementally instead of recomputed from scratch.
//   Depth is a plane, so it too is "base + x * step".
//
//   pts     screen-space corners, in order (either winding)
//   zs      view-space depth at each corner (interpolated across the face)
//   quality 0 = hard edges; >=1 = supersampled outline coverage
static void FillConvexPolygonDepth(
    uint32_t* buffer, float* depthBuffer, int width, int height,
    const Graphics::Vec2* pts, const float* zs, size_t n,
    uint32_t color, int quality)
{
    if (n < 3 || n > 64 || width <= 0 || height <= 0) return;

    float fminX = pts[0].x, fmaxX = pts[0].x, fminY = pts[0].y, fmaxY = pts[0].y;
    for (size_t i = 1; i < n; ++i) {
        fminX = (std::min)(fminX, pts[i].x); fmaxX = (std::max)(fmaxX, pts[i].x);
        fminY = (std::min)(fminY, pts[i].y); fmaxY = (std::max)(fmaxY, pts[i].y);
    }
    if (!(fmaxX >= 0) || !(fminX <= (float)width) || !(fmaxY >= 0) || !(fminY <= (float)height)) return;

    // Clamp as FLOATS before converting: float->int of an out-of-range value
    // is undefined behaviour, and a grazing-angle vertex can be enormous.
    auto clampToInt = [](float v, float lo, float hi) { return (int)(std::max)(lo, (std::min)(hi, v)); };
    const int minX = clampToInt(std::floor(fminX), 0.0f, (float)(width - 1));
    const int maxX = clampToInt(std::ceil(fmaxX),  0.0f, (float)(width - 1));
    const int minY = clampToInt(std::floor(fminY), 0.0f, (float)(height - 1));
    const int maxY = clampToInt(std::ceil(fmaxY),  0.0f, (float)(height - 1));

    // Signed area (shoelace). Its sign is the winding; ~0 means degenerate.
    double area2 = 0.0;
    for (size_t i = 0; i < n; ++i) {
        const Graphics::Vec2& a = pts[i];
        const Graphics::Vec2& b = pts[(i + 1) % n];
        area2 += (double)a.x * b.y - (double)b.x * a.y;
    }
    if (std::fabs(area2) < 1e-4) return;
    const float sgn = area2 > 0 ? 1.0f : -1.0f;

    // Each edge i: e(x,y) = (x - ax) * dy - (y - ay) * dx, scaled by the
    // winding so that "inside" is e <= 0 for every edge.
    //   e(x,y) = A*x + B*y + C
    struct Edge { float A, B, C; };
    Edge edges[64];
    for (size_t i = 0; i < n; ++i) {
        const Graphics::Vec2& a = pts[i];
        const Graphics::Vec2& b = pts[(i + 1) % n];
        const float dx = b.x - a.x, dy = b.y - a.y;
        edges[i].A =  dy * sgn;
        edges[i].B = -dx * sgn;
        edges[i].C = (-a.x * dy + a.y * dx) * sgn;
    }

    // Depth plane through the first three corners: z = Z0 + ZX*x + ZY*y.
    const Graphics::Vec2 &a0 = pts[0], &a1 = pts[1], &a2 = pts[2];
    const float tArea = (a1.x - a0.x) * (a2.y - a0.y) - (a1.y - a0.y) * (a2.x - a0.x);
    float ZX = 0.0f, ZY = 0.0f, Z0 = zs[0];
    if (std::fabs(tArea) > 1e-6f) {
        const float inv = 1.0f / tArea;
        // w1 = ((x-a0x)*(a2y-a0y) - (y-a0y)*(a2x-a0x)) * inv
        // w2 = ((a1x-a0x)*(y-a0y) - (a1y-a0y)*(x-a0x)) * inv
        const float w1x =  (a2.y - a0.y) * inv, w1y = -(a2.x - a0.x) * inv;
        const float w2x = -(a1.y - a0.y) * inv, w2y =  (a1.x - a0.x) * inv;
        const float dz1 = zs[1] - zs[0], dz2 = zs[2] - zs[0];
        ZX = dz1 * w1x + dz2 * w2x;
        ZY = dz1 * w1y + dz2 * w2y;
        Z0 = zs[0] - ZX * a0.x - ZY * a0.y;   // so that z(a0) == zs[0]
    }

    const int q = (std::max)(1, quality);
    const float invQ = 1.0f / (float)q;
    const float invSamples = 1.0f / (float)(q * q);

    // Anything that writes one pixel, shared by the span and edge paths.
    // Depth compare, then colour: coverage < 1 blends over what is there.
    for (int y = minY; y <= maxY; ++y) {
        const float yTop = (float)y, yBot = (float)y + 1.0f;

        // Two horizontal ranges for this row, from the edge lines:
        //   [outL, outR]  every pixel that can touch the polygon at all
        //   [inL,  inR]   every pixel whose WHOLE area is inside every edge
        // Between them, at most a pixel or two at each end are partial.
        float outL = (float)minX, outR = (float)(maxX + 1);
        float inL  = (float)minX, inR  = (float)(maxX + 1);
        bool rowEmpty = false, noInterior = false;
        for (size_t i = 0; i < n; ++i) {
            const Edge& e = edges[i];
            if (std::fabs(e.A) < 1e-9f) {
                // Horizontal edge: the row is in or out together.
                const float lo = (std::min)(e.B * yTop, e.B * yBot) + e.C;   // most inside
                const float hi = (std::max)(e.B * yTop, e.B * yBot) + e.C;   // least inside
                if (lo > 0.0f) { rowEmpty = true; break; }
                if (hi > 0.0f) noInterior = true;
                continue;
            }
            // Boundary x of this edge at the row's top and bottom.
            const float xa = -(e.B * yTop + e.C) / e.A;
            const float xb = -(e.B * yBot + e.C) / e.A;
            const float xmin = (std::min)(xa, xb), xmax = (std::max)(xa, xb);
            if (e.A > 0.0f) {                       // inside is x <= boundary
                outR = (std::min)(outR, xmax);      // loosest bound: a pixel may touch
                inR  = (std::min)(inR,  xmin - 1.0f); // tightest bound, less one pixel width
            } else {                                // inside is x >= boundary
                outL = (std::max)(outL, xmin);
                inL  = (std::max)(inL,  xmax);
            }
        }
        if (rowEmpty || outL > outR) continue;

        const int x0 = (std::max)(minX, (int)std::floor(outL) - 1);
        const int x1 = (std::min)(maxX, (int)std::ceil(outR));
        if (x0 > x1) continue;

        // Interior run, in whole pixels (clamped inside the touched range).
        int ia = (int)std::ceil(inL), ib = (int)std::floor(inR);
        if (noInterior || ia > ib) { ia = x1 + 1; ib = x1; }          // no solid run on this row
        if (ia < x0) ia = x0;
        if (ib > x1) ib = x1;

        // The run above comes from edge lines evaluated at the row's top and
        // bottom. On a very thin or steep sliver that algebra can be off by a
        // pixel, which would paint a partly covered pixel as solid. So check
        // each end of the run against all four pixel corners and shrink it
        // until its end pixels are genuinely inside. Only the two ends are
        // tested; a convex polygon's inside is one unbroken run, so if both
        // ends are solid everything between them is too.
        auto pixelSolid = [&](int x) {
            for (size_t i = 0; i < n; ++i) {
                const float A = edges[i].A, B = edges[i].B;
                const float worst = edges[i].A * (float)x + edges[i].B * (float)y + edges[i].C
                                  + (A > 0.0f ? A : 0.0f) + (B > 0.0f ? B : 0.0f);
                if (worst > 0.0f) return false;
            }
            return true;
        };
        while (ia <= ib && !pixelSolid(ia)) ++ia;
        while (ib >= ia && !pixelSolid(ib)) --ib;

        uint32_t* const row = buffer + (size_t)y * (size_t)width;
        float* const drow = depthBuffer + (size_t)y * (size_t)width;
        const float dStart = Z0 + ZX * 0.5f + ZY * (y + 0.5f);   // depth at x = 0 centre; + ZX*x below

        // ---- Edge pixels (anything outside the solid run), with full coverage tests ----
        auto edgePixel = [&](int x) {
            const float cx = x + 0.5f, cy = y + 0.5f;
            const float d = Z0 + ZX * cx + ZY * cy;
            if (d >= drow[x]) return;
            if (quality < 1) {
                bool in = true;
                for (size_t i = 0; i < n; ++i) if (edges[i].A * cx + edges[i].B * cy + edges[i].C > 0.0f) { in = false; break; }
                if (in) { row[x] = color; drow[x] = d; }
                return;
            }
            int hit = 0;
            for (int sy = 0; sy < q; ++sy) {
                const float py = y + (sy + 0.5f) * invQ;
                for (int sx = 0; sx < q; ++sx) {
                    const float px = x + (sx + 0.5f) * invQ;
                    bool in = true;
                    for (size_t i = 0; i < n; ++i) if (edges[i].A * px + edges[i].B * py + edges[i].C > 0.0f) { in = false; break; }
                    if (in) ++hit;
                }
            }
            if (hit == 0) return;
            const float coverage = (float)hit * invSamples;
            if (coverage >= 1.0f) row[x] = color;
            else Graphics::BlendPixel(buffer, width, height, x, y, color, coverage);
            drow[x] = d;
        };

        for (int x = x0; x < ia && x <= x1; ++x) edgePixel(x);

        // ---- Solid run: no edge maths at all, just depth test and store ----
        {
            float d = Z0 + ZX * (ia + 0.5f) + ZY * (y + 0.5f);
            for (int x = ia; x <= ib; ++x, d += ZX) {
                if (d < drow[x]) { row[x] = color; drow[x] = d; }
            }
        }

        for (int x = (std::max)(ib + 1, ia); x <= x1; ++x) edgePixel(x);
        (void)dStart;
    }
}

// =========================================================================
// CAMERA FUNCTIONS
// =========================================================================
// A camera is a standalone native resource (like an image) -- create one,
// position/rotate it, then bind it to a window with set_active_camera so
// draw_cube/draw_mesh render through its viewpoint. A window with no bound
// camera renders exactly like before: a fixed camera sitting at the origin
// looking down +Z with a 90 degree FOV.
static int camera_create(lua_State* L) {
    float px = static_cast<float>(luaL_optnumber(L, 1, 0.0));
    float py = static_cast<float>(luaL_optnumber(L, 2, 0.0));
    float pz = static_cast<float>(luaL_optnumber(L, 3, 0.0));
    float fov = static_cast<float>(luaL_optnumber(L, 4, 90.0));
    float nearPlane = static_cast<float>(luaL_optnumber(L, 5, 0.1));
    float farPlane = static_cast<float>(luaL_optnumber(L, 6, 100.0));

    Graphics::Camera cam;
    cam.position = {px, py, pz};
    cam.fov = fov;
    cam.nearPlane = nearPlane;
    cam.farPlane = farPlane;

    int camId = g_next_camera_id++;
    g_cameras[camId] = cam;
    lua_pushinteger(L, camId);
    return 1;
}

static int camera_destroy(lua_State* L) {
    int camId = static_cast<int>(luaL_checkinteger(L, 1));
    g_cameras.erase(camId);

    // Detach from any window still pointing at this camera so draw_cube/
    // draw_mesh safely fall back to the default camera instead of
    // dereferencing a dead id.
    for (auto& pair : g_windows) {
        if (pair.second->activeCameraId == camId) {
            pair.second->activeCameraId = -1;
        }
    }
    return 0;
}

static int camera_set_position(lua_State* L) {
    int camId = static_cast<int>(luaL_checkinteger(L, 1));
    float x = static_cast<float>(luaL_checknumber(L, 2));
    float y = static_cast<float>(luaL_checknumber(L, 3));
    float z = static_cast<float>(luaL_checknumber(L, 4));

    auto it = g_cameras.find(camId);
    if (it != g_cameras.end()) {
        it->second.position = {x, y, z};
    }
    return 0;
}

static int camera_get_position(lua_State* L) {
    int camId = static_cast<int>(luaL_checkinteger(L, 1));
    auto it = g_cameras.find(camId);
    if (it != g_cameras.end()) {
        lua_pushnumber(L, it->second.position.x);
        lua_pushnumber(L, it->second.position.y);
        lua_pushnumber(L, it->second.position.z);
        return 3;
    }
    lua_pushnil(L);
    lua_pushnil(L);
    lua_pushnil(L);
    return 3;
}

static int camera_set_rotation(lua_State* L) {
    int camId = static_cast<int>(luaL_checkinteger(L, 1));
    float pitch = static_cast<float>(luaL_checknumber(L, 2));
    float yaw = static_cast<float>(luaL_checknumber(L, 3));
    float roll = static_cast<float>(luaL_optnumber(L, 4, 0.0));

    auto it = g_cameras.find(camId);
    if (it != g_cameras.end()) {
        it->second.pitch = pitch;
        it->second.yaw = yaw;
        it->second.roll = roll;
    }
    return 0;
}

static int camera_get_rotation(lua_State* L) {
    int camId = static_cast<int>(luaL_checkinteger(L, 1));
    auto it = g_cameras.find(camId);
    if (it != g_cameras.end()) {
        lua_pushnumber(L, it->second.pitch);
        lua_pushnumber(L, it->second.yaw);
        lua_pushnumber(L, it->second.roll);
        return 3;
    }
    lua_pushnil(L);
    lua_pushnil(L);
    lua_pushnil(L);
    return 3;
}

static int camera_set_fov(lua_State* L) {
    int camId = static_cast<int>(luaL_checkinteger(L, 1));
    float fov = static_cast<float>(luaL_checknumber(L, 2));
    auto it = g_cameras.find(camId);
    if (it != g_cameras.end()) it->second.fov = fov;
    return 0;
}

static int camera_get_fov(lua_State* L) {
    int camId = static_cast<int>(luaL_checkinteger(L, 1));
    auto it = g_cameras.find(camId);
    if (it != g_cameras.end()) {
        lua_pushnumber(L, it->second.fov);
        return 1;
    }
    lua_pushnil(L);
    return 1;
}

static int camera_set_clip_planes(lua_State* L) {
    int camId = static_cast<int>(luaL_checkinteger(L, 1));
    float nearPlane = static_cast<float>(luaL_checknumber(L, 2));
    float farPlane = static_cast<float>(luaL_checknumber(L, 3));
    auto it = g_cameras.find(camId);
    if (it != g_cameras.end()) {
        it->second.nearPlane = nearPlane;
        it->second.farPlane = farPlane;
    }
    return 0;
}

static int window_set_active_camera(lua_State* L) {
    int winId = static_cast<int>(luaL_checkinteger(L, 1));
    int camId = static_cast<int>(luaL_checkinteger(L, 2));
    auto it = g_windows.find(winId);
    if (it != g_windows.end()) {
        it->second->activeCameraId = camId;
    }
    return 0;
}

static int window_get_active_camera(lua_State* L) {
    int winId = static_cast<int>(luaL_checkinteger(L, 1));
    auto it = g_windows.find(winId);
    if (it != g_windows.end() && it->second->activeCameraId != -1) {
        lua_pushinteger(L, it->second->activeCameraId);
        return 1;
    }
    lua_pushnil(L);
    return 1;
}

// =========================================================================
// LIGHT FUNCTIONS ("BASIC SHADERS")
// =========================================================================
// Same resource pattern as cameras: create a light, position/tune it, then
// bind it to a window with set_active_light. With no light bound, solid
// faces render at their flat input color exactly like before this feature
// existed -- shading is strictly opt-in.
static int light_create(lua_State* L) {
    float dx = static_cast<float>(luaL_optnumber(L, 1, 0.4));
    float dy = static_cast<float>(luaL_optnumber(L, 2, -0.7));
    float dz = static_cast<float>(luaL_optnumber(L, 3, 0.6));
    float ambient = static_cast<float>(luaL_optnumber(L, 4, 0.35));
    float intensity = static_cast<float>(luaL_optnumber(L, 5, 1.0));

    Graphics::Light light;
    light.direction = {dx, dy, dz};
    light.ambient = ambient;
    light.intensity = intensity;

    int lightId = g_next_light_id++;
    g_lights[lightId] = light;
    lua_pushinteger(L, lightId);
    return 1;
}

static int light_destroy(lua_State* L) {
    int lightId = static_cast<int>(luaL_checkinteger(L, 1));
    g_lights.erase(lightId);

    for (auto& pair : g_windows) {
        if (pair.second->activeLightId == lightId) {
            pair.second->activeLightId = -1;
        }
    }
    return 0;
}

static int light_set_direction(lua_State* L) {
    int lightId = static_cast<int>(luaL_checkinteger(L, 1));
    float dx = static_cast<float>(luaL_checknumber(L, 2));
    float dy = static_cast<float>(luaL_checknumber(L, 3));
    float dz = static_cast<float>(luaL_checknumber(L, 4));
    auto it = g_lights.find(lightId);
    if (it != g_lights.end()) it->second.direction = {dx, dy, dz};
    return 0;
}

static int light_get_direction(lua_State* L) {
    int lightId = static_cast<int>(luaL_checkinteger(L, 1));
    auto it = g_lights.find(lightId);
    if (it != g_lights.end()) {
        lua_pushnumber(L, it->second.direction.x);
        lua_pushnumber(L, it->second.direction.y);
        lua_pushnumber(L, it->second.direction.z);
        return 3;
    }
    lua_pushnil(L);
    lua_pushnil(L);
    lua_pushnil(L);
    return 3;
}

static int light_set_ambient(lua_State* L) {
    int lightId = static_cast<int>(luaL_checkinteger(L, 1));
    float ambient = static_cast<float>(luaL_checknumber(L, 2));
    auto it = g_lights.find(lightId);
    if (it != g_lights.end()) it->second.ambient = ambient;
    return 0;
}

static int light_get_ambient(lua_State* L) {
    int lightId = static_cast<int>(luaL_checkinteger(L, 1));
    auto it = g_lights.find(lightId);
    if (it != g_lights.end()) {
        lua_pushnumber(L, it->second.ambient);
        return 1;
    }
    lua_pushnil(L);
    return 1;
}

static int light_set_intensity(lua_State* L) {
    int lightId = static_cast<int>(luaL_checkinteger(L, 1));
    float intensity = static_cast<float>(luaL_checknumber(L, 2));
    auto it = g_lights.find(lightId);
    if (it != g_lights.end()) it->second.intensity = intensity;
    return 0;
}

static int light_get_intensity(lua_State* L) {
    int lightId = static_cast<int>(luaL_checkinteger(L, 1));
    auto it = g_lights.find(lightId);
    if (it != g_lights.end()) {
        lua_pushnumber(L, it->second.intensity);
        return 1;
    }
    lua_pushnil(L);
    return 1;
}

static int window_set_active_light(lua_State* L) {
    int winId = static_cast<int>(luaL_checkinteger(L, 1));
    int lightId = static_cast<int>(luaL_checkinteger(L, 2));
    auto it = g_windows.find(winId);
    if (it != g_windows.end()) {
        it->second->activeLightId = lightId;
    }
    return 0;
}

static int window_get_active_light(lua_State* L) {
    int winId = static_cast<int>(luaL_checkinteger(L, 1));
    auto it = g_windows.find(winId);
    if (it != g_windows.end() && it->second->activeLightId != -1) {
        lua_pushinteger(L, it->second->activeLightId);
        return 1;
    }
    lua_pushnil(L);
    return 1;
}

// =========================================================================
// CUBE / MESH FILL MODE PARSING
// =========================================================================
// Shared by draw_cube and draw_mesh -- both are "how do I rasterize this set
// of faces" and the three modes mean the same thing for either.
enum class CubeFillMode : int { Wireframe = 0, Solid = 1, Point = 2 };

static bool EqualsIgnoreCase(const char* a, const char* b) {
    while (*a && *b) {
        if (std::tolower((unsigned char)*a) != std::tolower((unsigned char)*b)) return false;
        ++a; ++b;
    }
    return *a == *b;
}

// Accepts: "wireframe" | "solid" | "point"/"points" (new), a plain
// boolean (legacy: true = wireframe, false = solid), or an integer
// (0 = wireframe, 1 = solid, 2 = point). Defaults to solid.
static CubeFillMode ParseFillMode(lua_State* L, int idx) {
    if (lua_isnoneornil(L, idx)) return CubeFillMode::Solid;

    if (lua_isstring(L, idx) && !lua_isnumber(L, idx)) {
        const char* s = lua_tostring(L, idx);
        if (EqualsIgnoreCase(s, "wireframe")) return CubeFillMode::Wireframe;
        if (EqualsIgnoreCase(s, "point") || EqualsIgnoreCase(s, "points")) return CubeFillMode::Point;
        return CubeFillMode::Solid;
    }
    if (lua_isboolean(L, idx)) {
        return lua_toboolean(L, idx) ? CubeFillMode::Wireframe : CubeFillMode::Solid;
    }
    if (lua_isnumber(L, idx)) {
        int v = static_cast<int>(lua_tointeger(L, idx));
        if (v == 0) return CubeFillMode::Wireframe;
        if (v == 2) return CubeFillMode::Point;
        return CubeFillMode::Solid;
    }
    return CubeFillMode::Solid;
}

// =========================================================================
// ANTI-ALIASING QUALITY ("SetAliasingQuality")
// =========================================================================
// Two independent per-window knobs -- aliasQuality2D for lines/circles/
// filled polygons, aliasQuality3D for cube/mesh wireframe edges, points,
// and solid faces -- both defaulting to 0 (the original hard-edge
// rendering, unchanged). Raising either routes the matching draw calls
// through Graphics::RasterizeAA-backed supersampling instead. Past
// kMaxAliasQuality the extra samples aren't worth their cost for a
// software rasterizer at these primitive sizes, so requests are clamped.
static const int kMaxAliasQuality = 8;

static int get_max_alias_quality(lua_State* L) {
    lua_pushinteger(L, kMaxAliasQuality);
    return 1;
}

// mode: "2d" or "3d" (case-insensitive; anything else falls back to "2d",
// the more common case, rather than silently doing nothing). Returns the
// quality level actually applied, after clamping.
static int window_set_aliasing_quality(lua_State* L) {
    int winId = static_cast<int>(luaL_checkinteger(L, 1));
    const char* modeStr = luaL_checkstring(L, 2);
    int quality = static_cast<int>(luaL_optinteger(L, 3, 0));
    if (quality < 0) quality = 0;
    if (quality > kMaxAliasQuality) quality = kMaxAliasQuality;

    auto it = g_windows.find(winId);
    if (it != g_windows.end()) {
        if (EqualsIgnoreCase(modeStr, "3d")) {
            it->second->aliasQuality3D = quality;
        } else {
            it->second->aliasQuality2D = quality;
        }
    }

    lua_pushinteger(L, quality);
    return 1;
}

static int window_get_aliasing_quality(lua_State* L) {
    int winId = static_cast<int>(luaL_checkinteger(L, 1));
    const char* modeStr = luaL_checkstring(L, 2);

    auto it = g_windows.find(winId);
    if (it == g_windows.end()) {
        lua_pushinteger(L, 0);
        return 1;
    }

    if (EqualsIgnoreCase(modeStr, "3d")) {
        lua_pushinteger(L, it->second->aliasQuality3D);
    } else {
        lua_pushinteger(L, it->second->aliasQuality2D);
    }
    return 1;
}


// =========================================================================
// TEXTURE SETS (per-face texturing for draw_cube / draw_mesh)
// =========================================================================
// A texture set is an open map of faceSlot -> binding (see texture_store.hpp).
// Slot 0 is "all faces without their own binding"; slots 1..N are the
// 1-based position of a face in the face list passed to draw_mesh (or the
// cube's own face order for draw_cube). Nothing here knows how many faces
// a shape has, so cubes, pyramids, and arbitrary meshes all work the same.
//
// Sets hold image IDS only. Destroying an image never needs the set to be
// touched, and destroying a set never frees an image -- two independent
// lifetimes with no way to leak or dangle into each other.

static Graphics::TextureWrap ParseWrap(lua_State* L, int idx) {
    if (lua_isstring(L, idx) && !lua_isnumber(L, idx)) {
        const char* w = lua_tostring(L, idx);
        if (EqualsIgnoreCase(w, "repeat")) return Graphics::TextureWrap::Repeat;
        if (EqualsIgnoreCase(w, "mirror")) return Graphics::TextureWrap::Mirror;
    }
    return Graphics::TextureWrap::Clamp;
}

static Graphics::TextureFilter ParseFilter(lua_State* L, int idx) {
    if (lua_isstring(L, idx) && !lua_isnumber(L, idx)) {
        const char* f = lua_tostring(L, idx);
        if (EqualsIgnoreCase(f, "bilinear") || EqualsIgnoreCase(f, "linear")) return Graphics::TextureFilter::Bilinear;
    }
    return Graphics::TextureFilter::Nearest;
}

// create_texture_set() -> setId
// Strict versions for texture_set_bind: a value that is present but not a recognised word is an ERROR, because
// silently falling back to a default hid typos like filter = "bilnear". A missing value still means "default".
static bool ParseWrapStrict(lua_State* L, int idx, Graphics::TextureWrap& out, std::string& err) {
    idx = lua_absindex(L, idx);
    if (lua_isnil(L, idx)) return true;
    if (!lua_isstring(L, idx) || lua_isnumber(L, idx)) { err = "wrap must be a string: 'clamp', 'repeat' or 'mirror'"; return false; }
    const char* w = lua_tostring(L, idx);
    if (EqualsIgnoreCase(w, "clamp") || EqualsIgnoreCase(w, "edge")) { out = Graphics::TextureWrap::Clamp; return true; }
    if (EqualsIgnoreCase(w, "repeat") || EqualsIgnoreCase(w, "tile")) { out = Graphics::TextureWrap::Repeat; return true; }
    if (EqualsIgnoreCase(w, "mirror")) { out = Graphics::TextureWrap::Mirror; return true; }
    err = std::string("unknown wrap '") + w + "' (use 'clamp', 'repeat' or 'mirror')";
    return false;
}
static bool ParseFilterStrict(lua_State* L, int idx, Graphics::TextureFilter& out, std::string& err) {
    idx = lua_absindex(L, idx);
    if (lua_isnil(L, idx)) return true;
    if (!lua_isstring(L, idx) || lua_isnumber(L, idx)) { err = "filter must be a string: 'nearest' or 'bilinear'"; return false; }
    const char* f = lua_tostring(L, idx);
    if (EqualsIgnoreCase(f, "nearest") || EqualsIgnoreCase(f, "point")) { out = Graphics::TextureFilter::Nearest; return true; }
    if (EqualsIgnoreCase(f, "bilinear") || EqualsIgnoreCase(f, "linear")) { out = Graphics::TextureFilter::Bilinear; return true; }
    err = std::string("unknown filter '") + f + "' (use 'nearest' or 'bilinear')";
    return false;
}

static int texture_set_create(lua_State* L) {
    int id = g_next_texture_set_id++;
    g_textureSets[id] = Graphics::TextureSet{};
    lua_pushinteger(L, id);
    return 1;
}

// texture_set_bind(setId, faceSlot, imageId, opts?) -> boolean
// opts (all optional): { uOffset, vOffset, uScale, vScale, wrap, filter }
// Rebinding a slot replaces it. Returns false for an unknown set or image.
// texture_set_bind(set, faceSlot, imageId [, options]) -> true | nil, reason
// options: uOffset, vOffset, uScale, vScale (numbers), wrap = 'clamp'|'repeat'|'mirror', filter = 'nearest'|'bilinear'
// Every failure says why, so a nil can be traced: unknown set, bad slot, image missing/destroyed, bad option.
static int texture_set_bind(lua_State* L) {
    auto fail = [&](const std::string& why) { lua_pushnil(L); lua_pushstring(L, ("texture_set_bind: " + why).c_str()); return 2; };
    if (!lua_isnumber(L, 1)) return fail("the first argument must be a texture set id (from create_texture_set)");
    if (!lua_isnumber(L, 2)) return fail("the second argument must be a face slot number (0 = every face)");
    if (!lua_isnumber(L, 3)) return fail("the third argument must be an image id; got " + std::string(luaL_typename(L, 3)) + " (did the image fail to load?)");
    const int setId = static_cast<int>(lua_tointeger(L, 1));
    const int faceSlot = static_cast<int>(lua_tointeger(L, 2));
    const int imageId = static_cast<int>(lua_tointeger(L, 3));

    auto it = g_textureSets.find(setId);
    if (it == g_textureSets.end()) return fail("texture set " + std::to_string(setId) + " does not exist (destroyed or never created)");
    if (faceSlot < 0) return fail("face slot must be 0 or more (0 = every face), got " + std::to_string(faceSlot));
    if (!g_images.Contains(imageId)) return fail("image " + std::to_string(imageId) + " does not exist (destroyed or never created)");

    Graphics::TextureBinding b;
    b.imageId = imageId;
    if (lua_istable(L, 4)) {
        std::string err;
        const char* numFields[] = {"uOffset", "vOffset", "uScale", "vScale"};
        float* numDest[] = {&b.uOffset, &b.vOffset, &b.uScale, &b.vScale};
        for (int i = 0; i < 4; ++i) {
            lua_getfield(L, 4, numFields[i]);
            if (!lua_isnil(L, -1)) {
                if (!lua_isnumber(L, -1)) { lua_pop(L, 1); return fail(std::string(numFields[i]) + " must be a number"); }
                *numDest[i] = static_cast<float>(lua_tonumber(L, -1));
                if (!std::isfinite(*numDest[i])) { lua_pop(L, 1); return fail(std::string(numFields[i]) + " must be a finite number"); }
            }
            lua_pop(L, 1);
        }
        lua_getfield(L, 4, "wrap");   bool okW = ParseWrapStrict(L, -1, b.wrap, err);     lua_pop(L, 1); if (!okW) return fail(err);
        lua_getfield(L, 4, "filter"); bool okF = ParseFilterStrict(L, -1, b.filter, err); lua_pop(L, 1); if (!okF) return fail(err);
    } else if (!lua_isnoneornil(L, 4)) {
        return fail("the options argument must be a table, got " + std::string(luaL_typename(L, 4)));
    }
    it->second.bindings[faceSlot] = b;
    lua_pushboolean(L, 1);
    return 1;
}
static int texture_set_unbind(lua_State* L) {
    const int setId = static_cast<int>(luaL_checkinteger(L, 1));
    const int faceSlot = static_cast<int>(luaL_checkinteger(L, 2));
    auto it = g_textureSets.find(setId);
    if (it == g_textureSets.end()) { lua_pushnil(L); lua_pushstring(L, ("texture_set_unbind: texture set " + std::to_string(setId) + " does not exist").c_str()); return 2; }
    if (it->second.bindings.erase(faceSlot) == 0) { lua_pushnil(L); lua_pushstring(L, ("texture_set_unbind: face slot " + std::to_string(faceSlot) + " has no texture bound").c_str()); return 2; }
    lua_pushboolean(L, 1);
    return 1;
}

// texture_set_destroy(setId) -> boolean. Frees the set only; images are
// untouched (destroy those with destroy_image).
static int texture_set_destroy(lua_State* L) {
    int setId = static_cast<int>(luaL_checkinteger(L, 1));
    lua_pushboolean(L, g_textureSets.erase(setId) > 0 ? 1 : 0);
    return 1;
}

// Resolves arg `idx` (a texture set id, or nil/none) to a set pointer.
// nullptr means "no texturing" -- flat colors, byte-for-byte the old path.
static const Graphics::TextureSet* ReadTextureSetArg(lua_State* L, int idx) {
    if (lua_isnoneornil(L, idx) || !lua_isnumber(L, idx)) return nullptr;
    auto it = g_textureSets.find(static_cast<int>(lua_tointeger(L, idx)));
    if (it == g_textureSets.end() || it->second.Empty()) return nullptr;
    return &it->second;
}

// Everything draw_cube/draw_mesh need to try texturing ONE face. Built per
// face; owns a shared_ptr snapshot, so the image can be destroyed by
// anyone while this lives and the pixels stay valid until it goes out of
// scope (RAII -- there is no manual release to forget).
struct FaceTexture {
    Graphics::ImageRegistry::ImagePtr image;   // keeps pixels alive for this draw
    const Graphics::TextureBinding* binding = nullptr;
    explicit operator bool() const { return image && binding; }
};

static FaceTexture ResolveFaceTexture(const Graphics::TextureSet* set, int faceSlot) {
    FaceTexture ft;
    if (!set) return ft;
    const Graphics::TextureBinding* b = set->Resolve(faceSlot);
    if (!b) return ft;
    auto img = g_images.Acquire(b->imageId);
    if (!img) {
        // A bound image was destroyed. The face falls back to its flat colour (never a crash), but say so ONCE per
        // image id, otherwise "my texture vanished" has no visible cause and a per-frame message would flood the console.
        static std::unordered_set<int> warned;
        if (warned.insert(b->imageId).second)
            std::fprintf(stderr, "[window_management] a texture set still points at image %d, which no longer exists (destroyed?); "
                                 "faces using it are drawn in their flat colour. Rebind the set or recreate the image.\n", b->imageId);
        return ft;
    }
    ft.image = std::move(img);
    ft.binding = b;
    return ft;
}

// =========================================================================
// 3D BACKEND HELPERS
// =========================================================================
// The texture for `imageId` on this window's backend: uploaded the first time, and again only when its
// pixels or sampler settings changed (the version comes from the image registry). 0 if there is none.
static DrawBackendNS::TextureId BackendTextureFor(NativeWindow* win, int imageId, const Graphics::ImageBuffer& img,
                                                  const Graphics::TextureBinding& binding)
{
    return win->backend->TextureFor(imageId, g_images.Version(imageId), img, binding);
}

// Drops every window's cached copy of an image (called when the image is destroyed, so video memory is returned
// right away instead of when the window closes).
static void BackendForgetImage(int imageId) {
    for (auto& kv : g_windows) if (kv.second->backend) kv.second->backend->ForgetImage(imageId);
}

static DrawBackendNS::Vertex MakeGpuVertex(float x, float y, float z, float u, float v, uint32_t argb, float texMix) {
    DrawBackendNS::Vertex g;
    g.x = x; g.y = y; g.z = z;
    g.invW = z > 0.0f ? 1.0f / z : 0.0f;
    g.u = u; g.v = v;
    g.r = ((argb >> 16) & 255) / 255.0f;
    g.g = ((argb >> 8) & 255) / 255.0f;
    g.b = (argb & 255) / 255.0f;
    g.a = ((argb >> 24) & 255) / 255.0f;
    g.texMix = texMix;
    return g;
}

// =========================================================================
// NEAR-PLANE-CLIPPED FACE DRAWING
// =========================================================================
// Every solid face goes through here. The face arrives as VIEW-SPACE
// vertices (already transformed by the camera), is clipped against the near
// plane, and only the surviving vertices are projected. Projecting first and
// clipping never is what turned geometry straddling the camera into huge
// mirrored wedges: a vertex behind the camera divides by a negative w and
// lands on the wrong side of the screen.
//
//   viewVerts   the face's corners in view space, in order
//   uvs         optional UVs, same length (empty = flat colour / generated UVs)
//   tex         optional texture; when absent or unusable the flat path is used
//
// Returns the number of triangles drawn (0 if the face is entirely behind
// the camera), which the tests use to confirm clipping happened.
static int DrawFaceClipped(
    NativeWindow* win,
    const Graphics::Camera& cam,
    const Graphics::Matrix4x4& matProj,
    const std::vector<Graphics::Vec3>& viewVerts,
    const std::vector<Graphics::UV>* uvs,
    uint32_t flatColor, float shade,
    const FaceTexture& tex)
{
    const size_t n = viewVerts.size();
    if (n < 3 || n > Graphics::kMaxClipInput) return 0;

    // Generate UVs from the face's own positions when texturing without
    // explicit UVs, BEFORE clipping so the mapping stays stable as the
    // camera moves (generating after would change the texture per frame).
    std::vector<Graphics::UV> generated;
    const std::vector<Graphics::UV>* useUV = nullptr;
    if (tex) {
        if (uvs && uvs->size() == n) {
            useUV = uvs;
        } else if (Graphics::GenerateFaceUVs(viewVerts, generated) && generated.size() == n) {
            useUV = &generated;
        }
    }

    Graphics::ClipVertex in[Graphics::kMaxClipInput];
    for (size_t i = 0; i < n; ++i) {
        in[i].pos = viewVerts[i];
        in[i].u = useUV ? (*useUV)[i].u : 0.0f;
        in[i].v = useUV ? (*useUV)[i].v : 0.0f;
    }

    Graphics::ClipVertex out[Graphics::kMaxClipVertices];
    const size_t m = Graphics::ClipPolygonNear(in, n, cam.nearPlane, out);
    if (m < 3) return 0;

    Graphics::Vec2 scr[Graphics::kMaxClipVertices];
    for (size_t i = 0; i < m; ++i) {
        scr[i] = Graphics::Project3DPoint(out[i].pos, matProj, win->width, win->height);
        // A clipped vertex can still land absurdly far away at a grazing
        // angle (it is divided by a tiny depth). Clamp so the rasteriser's
        // float->int conversions can never overflow (that is undefined
        // behaviour). The clamp is far outside any window, so it changes
        // nothing visible.
        scr[i].x = (std::max)(-1.0e7f, (std::min)(1.0e7f, scr[i].x));
        scr[i].y = (std::max)(-1.0e7f, (std::min)(1.0e7f, scr[i].y));
        if (!std::isfinite(scr[i].x) || !std::isfinite(scr[i].y)) return 0;
    }

    if (win->backend) {
        // Backend: hand the clipped polygon over as a triangle fan. The backend does the depth test, texture
        // sampling and blending; everything above (lighting, clipping, UVs, projection) is shared with the CPU path.
        const bool textured = useUV && tex;
        DrawBackendNS::TextureId glTex = 0;
        if (textured) {
            glTex = BackendTextureFor(win, tex.binding->imageId, *tex.image, *tex.binding);
            if (!glTex) return 0;
        }
        // The texture is lit by multiplying with the shade; a flat face carries its lit colour.
        const uint32_t tint = textured ? Graphics::ShadeColor(0xFFFFFFFFu, shade) : flatColor;
        DrawBackendNS::Vertex fan[Graphics::kMaxClipVertices];
        for (size_t i = 0; i < m; ++i) {
            // Textures follow the binding's offset/scale, same as the CPU sampler.
            float u = out[i].u, v = out[i].v;
            if (textured) { u = u * tex.binding->uScale + tex.binding->uOffset; v = v * tex.binding->vScale + tex.binding->vOffset; }
            fan[i] = MakeGpuVertex(scr[i].x, scr[i].y, out[i].pos.z, u, v, tint, textured ? 1.0f : 0.0f);
        }
        DrawBackendNS::Vertex tri[3 * (Graphics::kMaxClipVertices - 2)];
        size_t t = 0;
        for (size_t i = 1; i + 1 < m; ++i) { tri[t++] = fan[0]; tri[t++] = fan[i]; tri[t++] = fan[i + 1]; }
        win->backend->Triangles(tri, t, glTex);
        return (int)(m - 2);
    }

    int drawn = 0;
    if (!(useUV && tex)) {
        // Flat colour: one whole-polygon fill, so there is no diagonal seam.
        float zs[Graphics::kMaxClipVertices];
        for (size_t i = 0; i < m; ++i) zs[i] = out[i].pos.z;
        FillConvexPolygonDepth(win->canvasBuffer.data(), win->depthBuffer.data(), win->width, win->height,
            scr, zs, m, flatColor, win->aliasQuality3D);
        return (int)(m - 2);
    }
    for (size_t i = 1; i + 1 < m; ++i) {
        if (useUV && tex) {
            Graphics::TexVertex a{scr[0].x,     scr[0].y,     out[0].pos.z,     out[0].u,     out[0].v};
            Graphics::TexVertex b{scr[i].x,     scr[i].y,     out[i].pos.z,     out[i].u,     out[i].v};
            Graphics::TexVertex c{scr[i + 1].x, scr[i + 1].y, out[i + 1].pos.z, out[i + 1].u, out[i + 1].v};
            Graphics::FillTriangleTexturedDepth(
                win->canvasBuffer.data(), win->depthBuffer.data(), win->width, win->height,
                a, b, c, *tex.image, *tex.binding, shade);
        } else {
            FillTriangleDepth(win->canvasBuffer.data(), win->depthBuffer.data(), win->width, win->height,
                scr[0], scr[i], scr[i + 1],
                out[0].pos.z, out[i].pos.z, out[i + 1].pos.z,
                flatColor, win->aliasQuality3D);
        }
        ++drawn;
    }
    return drawn;
}

// Draws a line between two view-space points, clipped to the near plane.
static void DrawLineClipped(
    NativeWindow* win, const Graphics::Camera& cam, const Graphics::Matrix4x4& matProj,
    const Graphics::Vec3& va, const Graphics::Vec3& vb, uint32_t color)
{
    Graphics::ClipVertex a, b;
    a.pos = va; b.pos = vb;
    if (!Graphics::ClipSegmentNear(a, b, cam.nearPlane)) return;
    Graphics::Vec2 pa = Graphics::Project3DPoint(a.pos, matProj, win->width, win->height);
    Graphics::Vec2 pb = Graphics::Project3DPoint(b.pos, matProj, win->width, win->height);
    if (!Graphics::ScreenPointSane(pa, win->width, win->height) || !Graphics::ScreenPointSane(pb, win->width, win->height)) return;
    if (win->backend) {
        // A line has no area, so draw a quad 1.5 pixels wide (the CPU
        // anti-aliased line uses the same half-width). Both ends keep their
        // own depth so it occludes and is occluded like any other geometry.
        const float half = 0.75f;
        float dx = pb.x - pa.x, dy = pb.y - pa.y, len = std::sqrt(dx * dx + dy * dy);
        if (len < 1e-4f) return;
        float nx = -dy / len * half, ny = dx / len * half;
        DrawBackendNS::Vertex q[6] = {
            MakeGpuVertex(pa.x + nx, pa.y + ny, a.pos.z, 0, 0, color, 0), MakeGpuVertex(pa.x - nx, pa.y - ny, a.pos.z, 0, 0, color, 0),
            MakeGpuVertex(pb.x + nx, pb.y + ny, b.pos.z, 0, 0, color, 0), MakeGpuVertex(pb.x + nx, pb.y + ny, b.pos.z, 0, 0, color, 0),
            MakeGpuVertex(pa.x - nx, pa.y - ny, a.pos.z, 0, 0, color, 0), MakeGpuVertex(pb.x - nx, pb.y - ny, b.pos.z, 0, 0, color, 0)};
        win->backend->Triangles(q, 6, 0);
        return;
    }
    // DrawLineDepth takes ints; keep them in range (see DrawFaceClipped).
    auto clampI = [](float v) { return (int)(std::max)(-1.0e7f, (std::min)(1.0e7f, v)); };
    Graphics::DrawLineDepth(win->canvasBuffer.data(), win->depthBuffer.data(), win->width, win->height,
        clampI(pa.x), clampI(pa.y), a.pos.z, clampI(pb.x), clampI(pb.y), b.pos.z, color, win->aliasQuality3D);
}

// Draws a filled point at a view-space position, skipped if behind the near plane.
static void DrawPointClipped(
    NativeWindow* win, const Graphics::Camera& cam, const Graphics::Matrix4x4& matProj,
    const Graphics::Vec3& v, uint32_t color)
{
    if (!Graphics::PointInFrontOfNear(v, cam.nearPlane)) return;
    Graphics::Vec2 p = Graphics::Project3DPoint(v, matProj, win->width, win->height);
    if (!Graphics::ScreenPointSane(p, win->width, win->height)) return;
    if (win->backend) {
        const int seg = 12; const float rad = 3.0f;
        DrawBackendNS::Vertex fan[seg * 3];
        for (int i = 0; i < seg; ++i) {
            float a0 = 6.2831853f * i / seg, a1 = 6.2831853f * (i + 1) / seg;
            fan[i * 3 + 0] = MakeGpuVertex(p.x, p.y, v.z, 0, 0, color, 0);
            fan[i * 3 + 1] = MakeGpuVertex(p.x + std::cos(a0) * rad, p.y + std::sin(a0) * rad, v.z, 0, 0, color, 0);
            fan[i * 3 + 2] = MakeGpuVertex(p.x + std::cos(a1) * rad, p.y + std::sin(a1) * rad, v.z, 0, 0, color, 0);
        }
        win->backend->Triangles(fan, seg * 3, 0);
        return;
    }
    Graphics::DrawCircleDepth(win->canvasBuffer.data(), win->depthBuffer.data(), win->width, win->height,
        (int)p.x, (int)p.y, 3, v.z, color, win->aliasQuality3D);
}

// =========================================================================
// LUA TABLE READERS FOR draw_mesh
// =========================================================================
// Vertices: a table of {x, y, z} triples, e.g. {{0,0,0}, {1,0,0}, ...}.
static bool ReadVec3Array(lua_State* L, int idx, std::vector<Graphics::Vec3>& out) {
    if (!lua_istable(L, idx)) return false;
    size_t len = lua_rawlen(L, idx);
    out.reserve(len);
    for (size_t i = 1; i <= len; ++i) {
        lua_rawgeti(L, idx, (lua_Integer)i);
        if (lua_istable(L, -1)) {
            lua_rawgeti(L, -1, 1);
            lua_rawgeti(L, -2, 2);
            lua_rawgeti(L, -3, 3);
            float x = static_cast<float>(lua_tonumber(L, -3));
            float y = static_cast<float>(lua_tonumber(L, -2));
            float z = static_cast<float>(lua_tonumber(L, -1));
            out.push_back({x, y, z});
            lua_pop(L, 3);
        }
        lua_pop(L, 1);
    }
    return true;
}

// Faces: a table of index arrays (1-based, Lua-style), e.g.
// {{1,2,3,4}, {5,6,7,8}, ...}. Each face should be planar and wound
// consistently (counter-clockwise viewed from outside the mesh) for
// correct-facing normals when a light is bound. Indices are converted to
// 0-based here.
static bool ReadFaceArray(lua_State* L, int idx, std::vector<std::vector<int>>& out) {
    if (!lua_istable(L, idx)) return false;
    size_t len = lua_rawlen(L, idx);
    out.reserve(len);
    for (size_t i = 1; i <= len; ++i) {
        lua_rawgeti(L, idx, (lua_Integer)i);
        std::vector<int> face;
        if (lua_istable(L, -1)) {
            size_t flen = lua_rawlen(L, -1);
            face.reserve(flen);
            for (size_t j = 1; j <= flen; ++j) {
                lua_rawgeti(L, -1, (lua_Integer)j);
                int vertIdx = static_cast<int>(lua_tointeger(L, -1)) - 1;
                face.push_back(vertIdx);
                lua_pop(L, 1);
            }
        }
        out.push_back(std::move(face));
        lua_pop(L, 1);
    }
    return true;
}

// =========================================================================
// WINDOW CORE FUNCTIONS
// =========================================================================
// Puts a finished frame (w*h AARRGGBB, top row first) on screen. This is the one place that knows how each OS
// copies pixels into a window: the original CPU path uses it, and so do the software and Vulkan backends.
static void ShowPixels(NativeWindow* win, const uint32_t* pixels, int w, int h) {
#if defined(_WIN32) || defined(_WIN64)
    if (w != win->width || h != win->height) return;           // the DIB header describes the window's current size
    SetDIBitsToDevice(
        win->platform.hdc, 0, 0, w, h,
        0, 0, 0, h,
        pixels, &win->platform.bmi, DIB_RGB_COLORS
    );
#elif defined(__APPLE__)
    CGColorSpaceRef colorSpace = CGColorSpaceCreateDeviceRGB();
    CGContextRef ctx = CGBitmapContextCreate(
        const_cast<uint32_t*>(pixels), w, h, 8, w * 4,
        colorSpace, kCGImageAlphaPremultipliedLast | kCGBitmapByteOrder32Big
    );
    CGImageRef image = CGBitmapContextCreateImage(ctx);
    id windowView = msgSend<id>(win->platform.window, sel_registerName("contentView"));
    id layer = msgSend<id>(windowView, sel_registerName("layer"));
    msgSend<void>(layer, sel_registerName("setContents:"), reinterpret_cast<id>(image));
    CGImageRelease(image);
    CGContextRelease(ctx);
    CGColorSpaceRelease(colorSpace);
#else
    XImage* img = XCreateImage(
        win->platform.display, DefaultVisual(win->platform.display, DefaultScreen(win->platform.display)),
        24, ZPixmap, 0, reinterpret_cast<char*>(const_cast<uint32_t*>(pixels)),
        w, h, 32, 0
    );
    XPutImage(win->platform.display, win->platform.window, win->platform.gc, img, 0, 0, 0, 0, w, h);
    img->data = nullptr;                       // the pixels belong to the caller; XDestroyImage must not free them
    XDestroyImage(img);
    XFlush(win->platform.display);
#endif
}

#if defined(_WIN32) || defined(_WIN64)
// Without declaring DPI awareness, Windows at 125% / 150% / 200% display
// scaling bitmap-stretches the whole window and reports cursor positions in
// a scaled space that no longer matches the pixels being drawn, so the
// cursor drifts away from what is under it, more toward the bottom-right.
// Declaring the process DPI-aware makes one window pixel equal one screen
// pixel. Must happen before the first window exists. Looked up at run time
// so this still loads on Windows versions that predate each API; the newest
// one available wins.
static void EnsureDpiAware() {
    static bool done = false;
    if (done) return;
    done = true;
    HMODULE user32 = GetModuleHandleA("user32.dll");
    if (!user32) return;
    // Windows 10 1703+: per-monitor v2 (DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 == -4)
    typedef BOOL (WINAPI *SetCtxFn)(HANDLE);
    if (auto setCtx = reinterpret_cast<SetCtxFn>(GetProcAddress(user32, "SetProcessDpiAwarenessContext"))) {
        if (setCtx(reinterpret_cast<HANDLE>(-4))) return;
    }
    // Windows 8.1+: shcore SetProcessDpiAwareness(PROCESS_PER_MONITOR_DPI_AWARE == 2)
    if (HMODULE shcore = LoadLibraryA("shcore.dll")) {
        typedef HRESULT (WINAPI *SetAwFn)(int);
        if (auto setAw = reinterpret_cast<SetAwFn>(GetProcAddress(shcore, "SetProcessDpiAwareness"))) {
            if (SUCCEEDED(setAw(2))) { FreeLibrary(shcore); return; }
        }
        FreeLibrary(shcore);
    }
    // Windows Vista+: system DPI aware.
    typedef BOOL (WINAPI *SetFn)();
    if (auto set = reinterpret_cast<SetFn>(GetProcAddress(user32, "SetProcessDPIAware"))) set();
}
#endif

// ---------------------------------------------------------------------------------------------------------------
// Should Vulkan be used on this machine? Decided once from what the machine really has, not from whether a library opens.
// ---------------------------------------------------------------------------------------------------------------
// Creating a Vulkan instance and listing devices is not free, and the answer does not change while the program runs, so the
// probe runs once and its verdict is kept. MAXCORE_VULKAN_PROBE=refresh forces a new probe (useful after installing MoltenVK).
struct VulkanVerdict {
    bool use = false;                 // AUTO should pick Vulkan
    DrawBackendNS::VkLoad::ProbeResult probe;
    std::string why;                  // one line, for rendererNote and the log: why Vulkan was or was not chosen
};
static const VulkanVerdict& GetVulkanVerdict() {
    static VulkanVerdict v; static bool done = false;
    const char* refresh = std::getenv("MAXCORE_VULKAN_PROBE");
    if (done && !(refresh && std::string(refresh) == "refresh")) return v;
    done = true; v = VulkanVerdict();
    v.probe = DrawBackendNS::VkLoad::Probe();
    if (!v.probe.usable) { v.use = false; v.why = v.probe.reason; return v; }
    if (!v.probe.realGpu) {
        // A CPU rasteriser reached through Vulkan (llvmpipe, SwiftShader) is slower than the engine's own tiled software renderer,
        // so AUTO does not choose it. An explicit renderer = "vulkan" request still can use it.
        v.use = false; v.why = "the only Vulkan device is a CPU rasteriser (" + v.probe.deviceName + "), which the built-in software renderer beats";
        return v;
    }
    v.use = true;
    v.why = "Vulkan device '" + v.probe.deviceName + "' via " + v.probe.library + (v.probe.viaLoader ? " (loader)" : " (MoltenVK direct)");
    return v;
}

// Starts the 3D backend `name` ("opengl", "vulkan" or "software") on `win`.
// Returns nullptr and fills `why` on failure.
static std::unique_ptr<DrawBackendNS::DrawBackend> MakeBackend(
    NativeWindow* win,
    const std::string& name,
    std::string& why)
{
    why.clear();

    if (!win) {
        why = "cannot initialize a renderer without a valid window";
        return nullptr;
    }

    // Software renderer.
    if (name == "software") {
        return std::make_unique<DrawBackendNS::SoftDrawBackend>(
            win->width,
            win->height,
            0,
            [win](const uint32_t* px, int w, int h) {
                ShowPixels(win, px, w, h);
            }
        );
    }

    // Vulkan renderer.
    if (name == "vulkan") {
        return DrawBackendNS::VulkanDrawBackend::Create(
            win->width,
            win->height,
            [win](const uint32_t* px, int w, int h) {
                ShowPixels(win, px, w, h);
            },
            why
        );
    }

    // OpenGL renderer.
    if (name == "opengl") {

        // Reject previously detected OpenGL initialization failures.
        if (!win->glInitFailure.empty()) {
            why = win->glInitFailure;
            return nullptr;
        }

        GlContext::Context ctx;

#if defined(_WIN32) || defined(_WIN64)

        // Validate native Windows handles.
        if (!win->platform.hwnd || !win->platform.hdc) {
            why = "OpenGL unavailable: invalid Windows window or device context";
            return nullptr;
        }

        if (!GlContext::Create(
                ctx,
                win->platform.hwnd,
                win->platform.hdc,
                why)) {
            return nullptr;
        }

#elif defined(__APPLE__)

        // Validate native macOS window.
        if (!win->platform.window) {
            why = "OpenGL unavailable: invalid macOS window";
            return nullptr;
        }

        {
            id contentView = msgSend<id>(
                win->platform.window,
                sel_registerName("contentView")
            );

            if (!contentView) {
                why = "OpenGL unavailable: macOS content view could not be retrieved";
                return nullptr;
            }

            if (!GlContext::Create(
                    ctx,
                    reinterpret_cast<void*>(contentView),
                    why,
                    reinterpret_cast<void* (*)(const char*)>(objc_getClass),
                    reinterpret_cast<void* (*)(const char*)>(sel_registerName),
                    reinterpret_cast<void* (*)(void*, void*, ...)>(objc_msgSend))) {
                return nullptr;
            }
        }

#else

        // Validate Linux OpenGL visual/context.
        if (!win->platform.gpuActive) {
            why = "OpenGL unavailable: no OpenGL-capable visual was initialized";

            if (!win->glInitFailure.empty()) {
                why += ": " + win->glInitFailure;
            }

            return nullptr;
        }

        if (!win->platform.display ||
            !win->platform.window ||
            !win->platform.glxContext) {
            why = "OpenGL unavailable: invalid GLX display, window or context";
            return nullptr;
        }

        if (!GlContext::Create(
                ctx,
                win->platform.display,
                (unsigned long)win->platform.window,
                win->platform.glxContext,
                why)) {
            return nullptr;
        }

#endif

        // Create the actual OpenGL drawing backend.
        return DrawBackendNS::GlDrawBackend::Create(
            std::move(ctx),
            win->width,
            win->height,
            why
        );
    }

    why = "unknown renderer '" + name + "'";
    return nullptr;
}

// static std::unique_ptr<DrawBackendNS::DrawBackend> MakeAutoBackend(NativeWindow* win, std::string& why) {
//     const char* renderers[] = {
//         "opengl",
//         "vulkan",
//         "software"
//     };

//     std::string failures;

//     for (const char* name : renderers) {
//         std::string attemptWhy;

//         auto backend = MakeBackend(win, name, attemptWhy);

//         if (backend) {
//             std::fprintf(
//                 stdout,
//                 "[MEC DEBUG] Selected renderer: '%s'\n",
//                 name
//             );

//             why.clear();
//             return backend;
//         }

//         failures += std::string(name) + ": " + attemptWhy + "\n";
//     }

//     why = "all available renderers failed:\n" + failures;
//     return nullptr;
// }

// Decides which backend a window uses. `requested` is a normalized name. "auto" tries opengl, vulkan, software in
// that order; a specific name is tried first and, if it cannot start, the rest follow so the window still draws.
// The result is recorded in win->renderer (what is really in use) and win->rendererNote (why a fallback happened).

// Selects the rendering backend for a window.
//
// "auto" tries backends in priority order:
// OpenGL -> Vulkan -> Software -> CPU.
//
// Explicit renderer requests attempt ONLY that renderer.
// If initialization fails, the CPU rasterizer is used as a safe fallback.
// The failure reason is recorded in win->rendererNote.
static void SelectRenderer(NativeWindow* win, const std::string& requested) {
    win->backend.reset();
    win->rendererNote.clear();

    // Original single-threaded CPU rasterizer.
    if (requested == "cpu") {
        win->renderer = "cpu";
        return;
    }

    // Automatic selection: OpenGL -> Vulkan -> Software.
    if (requested == "auto") {
        std::string failures;

        const char* order[] = {
            "opengl",
            "vulkan",
            "software",
        };

        for (const char* name : order) {
            std::string why;
            // Vulkan is not just "tried": AUTO first asks whether it is worth using here. No driver, no device, or only a
            // CPU rasteriser means it is skipped with a precise reason, instead of paying for a failed start and a vague message.
            if (std::string(name) == "vulkan") {
                const VulkanVerdict& verdict = GetVulkanVerdict();
                if (!verdict.use) {
                    if (!failures.empty()) failures += "; ";
                    failures += "vulkan: skipped, " + verdict.why;
                    continue;
                }
            }
            auto backend = MakeBackend(win, name, why);

            if (backend) {
                win->backend = std::move(backend);
                win->renderer = name;

                if (!failures.empty()) {
                    win->rendererNote =
                    "Renderer '" + std::string(name) +
                    "' selected after previous backends failed: " +
                    failures;
                }

                return;
            }

            if (!failures.empty()) failures += "; ";
            failures += std::string(name) + ": " +
            (why.empty() ? "initialization failed" : why);
        }

        // All DrawBackend implementations failed.
        // Fall back to the original CPU rasterizer.
        win->renderer = "cpu";
        win->rendererNote =
            "no GPU renderer could start (" + failures +
            "); using the CPU rasteriser";

        return;
    }

    // Explicit selection: attempt only the requested backend.
    std::string why;
    auto backend = MakeBackend(win, requested, why);

    if (backend) {
        win->backend = std::move(backend);
        win->renderer = requested;
        return;
    }

    // Requested backend failed: fall back to the original CPU rasterizer.
    win->renderer = "cpu";
    win->rendererNote =
        "requested renderer '" + requested +
        "' could not start (" +
        (why.empty() ? "initialization failed" : why) +
        "); using the CPU rasteriser";
}

// pushes nil when two
// sucess on one : return, etc
static int window_create(lua_State* L) {
    const char* title = luaL_optstring(L, 1, "Native Window");
    int width = static_cast<int>(luaL_optinteger(L, 2, 800));
    int height = static_cast<int>(luaL_optinteger(L, 3, 600));
    // Optional 4th argument: the renderer ("auto", "opengl", "vulkan", "software", "cpu"). Left out, the
    // MAXCORE_RENDERER default applies. An unknown name is an error rather than a silent fallback.
    std::string requested = DefaultRendererName();
    if (lua_isstring(L, 4)) {
        requested = NormalizeRendererName(lua_tostring(L, 4));
        if (requested.empty()) {
            lua_pushnil(L);
            lua_pushstring(L, "create: unknown renderer (use 'auto', 'opengl', 'vulkan', 'software' or 'cpu')");
            return 2;
        }
    }

    NativeWindow* win = new NativeWindow();
    win->width = width;
    win->height = height;
    win->canvasBuffer.resize(width * height, 0xFF181818);
    win->depthBuffer.resize(width * height, kDepthFar);

#if defined(_WIN32) || defined(_WIN64)
    WNDCLASSEXA wc = { sizeof(WNDCLASSEXA) };
    wc.lpfnWndProc = Win32Proc;
    wc.hInstance = GetModuleHandle(NULL);
    wc.lpszClassName = "LuaNativeWindowClass";
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    RegisterClassExA(&wc);

    EnsureDpiAware();
    win->platform.styleFlags = WS_OVERLAPPEDWINDOW | WS_VISIBLE;
    int outerW = width, outerH = height;
    ClientToOuterSize(win->platform.styleFlags, 0, width, height, outerW, outerH);
    win->platform.hwnd = CreateWindowExA(
        0, "LuaNativeWindowClass", title,
        win->platform.styleFlags,
        CW_USEDEFAULT, CW_USEDEFAULT, outerW, outerH,
        NULL, NULL, GetModuleHandle(NULL), NULL
    );

    SetWindowLongPtr(win->platform.hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(win));
    win->platform.hdc = GetDC(win->platform.hwnd);

    win->platform.bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    win->platform.bmi.bmiHeader.biWidth = width;
    win->platform.bmi.bmiHeader.biHeight = -height;
    win->platform.bmi.bmiHeader.biPlanes = 1;
    win->platform.bmi.bmiHeader.biBitCount = 32;
    win->platform.bmi.bmiHeader.biCompression = BI_RGB;

    // The renderer is chosen below, once the window exists (see SelectRenderer after this block).
    // Note: OpenGL sets a pixel format on the window, which can be done only once, so a Windows window that
    // ever used "opengl" cannot go back to the plain DIB present (ShowPixels); set_renderer reports that.

#elif defined(__APPLE__)
    id appClass = reinterpret_cast<id>(objc_getClass("NSApplication"));
    id app = msgSend<id>(appClass, sel_registerName("sharedApplication"));
    // A plain executable (no .app bundle, started from a terminal) is, to macOS, a background tool: no Dock tile, no menu bar,
    // and it cannot take focus. Three things make it an ordinary foreground app, in this order:
    //   1. a REGULAR activation policy (0 = NSApplicationActivationPolicyRegular), set before anything is shown,
    //   2. finishLaunching, which a hand-written event loop must call itself (NSApplication.run does it, and this loop never
    //      calls run); it is what registers the Apple-event handlers that carry the Dock's "reopen" click,
    //   3. activation, once the first window exists (below).
    // All three run once per process, before the first window.
    if (!g_macAppReady) {
        g_macAppReady = true;
        msgSend<bool>(app, sel_registerName("setActivationPolicy:"), static_cast<long>(0));
        if (id del = MacEnsureDelegate()) msgSend<void>(app, sel_registerName("setDelegate:"), del);
        msgSend<void>(app, sel_registerName("finishLaunching"));
        if (!g_macIconSetByScript) MacApplyDefaultIcon(app);
    }

    // Own the process identity. Launched from a terminal inside VS Code the process has no bundle of its own, so macOS treats the
    // app that started it (VS Code, Terminal) as its "responsible process" and shows THAT app's name and icon, even though this
    // is not a child process. The process name below is what Activity Monitor shows. The Dock and Cmd-Tab ICON is handled
    // separately (MacSetIcon). Editing the main bundle's info dictionary does nothing for this: LaunchServices reads it before
    // the program starts and the dictionary is read-only afterwards, so that is not attempted.
    {
        static bool identitySet = false;
        if (!identitySet) {
            identitySet = true;
            id nsName = msgSend<id>(reinterpret_cast<id>(objc_getClass("NSString")),
                sel_registerName("stringWithUTF8String:"), title);
            id procInfo = msgSend<id>(reinterpret_cast<id>(objc_getClass("NSProcessInfo")),
                sel_registerName("processInfo"));
            msgSend<void>(procInfo, sel_registerName("setProcessName:"), nsName);

        }
    }

    CGRect cgRect = CGRectMake(0, 0, width, height);
    id windowClass = reinterpret_cast<id>(objc_getClass("NSWindow"));
    win->platform.window = msgSend<id>(msgSend<id>(windowClass, sel_registerName("alloc")),
        sel_registerName("initWithContentRect:styleMask:backing:defer:"),
        cgRect, 15, 2, false);

    id nsTitle = msgSend<id>(reinterpret_cast<id>(objc_getClass("NSString")), sel_registerName("stringWithUTF8String:"), title);
    msgSend<void>(win->platform.window, sel_registerName("setTitle:"), nsTitle);
    // The window must not be freed behind our back when the user closes it: the script owns its lifetime (destroy releases it).
    msgSend<void>(win->platform.window, sel_registerName("setReleasedWhenClosed:"), false);
    // Listen for the close button and key-window changes, and remember which NativeWindow this NSWindow belongs to.
    if (id del = MacEnsureDelegate()) msgSend<void>(win->platform.window, sel_registerName("setDelegate:"), del);
    g_macWindowByHandle[reinterpret_cast<uintptr_t>(win->platform.window)] = win;
    msgSend<void>(win->platform.window, sel_registerName("makeKeyAndOrderFront:"), static_cast<id>(nullptr));
    msgSend<void>(app, sel_registerName("activateIgnoringOtherApps:"), true);          // step 3: now that there is a window to show
    if (g_macIconImage) g_macIconReassertLeft = 90;        // activation is the moment macOS may put the launcher's icon back

#else
    // An X server that is busy, or still closing the previous connection, can refuse one attempt and accept the next, so try
    // a few times (at most about 50 ms) before giving up.
    for (int attempt = 0; attempt < 5 && !win->platform.display; ++attempt) {
        win->platform.display = XOpenDisplay(NULL);
        if (!win->platform.display && attempt < 4) usleep(10000);
    }
    if (!win->platform.display) {
        const char* disp = std::getenv("DISPLAY");
        delete win;
        lua_pushnil(L);
        lua_pushstring(L, (std::string("Failed to connect to the X server (DISPLAY is ") +
                           ((disp && *disp) ? std::string("'") + disp + "'" : std::string("not set")) + ")").c_str());
        return 2;
    }
    int screen = DefaultScreen(win->platform.display);
    Window root = RootWindow(win->platform.display, screen);

    // Try GPU (GLX) first -- see TryInitX11Gpu's own comment block for the
    // full "why" (runtime dlopen, zero build-time dependency on libGL, so
    // this never breaks a system that doesn't have it). ANY failure --
    // no libGL.so present, no GLX-capable visual, context creation
    // failing -- falls straight through to the exact original
    // XCreateSimpleWindow CPU path below, completely unchanged.
    // A GLX-capable window is needed only if OpenGL may be used (the visual has to be chosen when the window is
    // created). "vulkan", "software" and "cpu" use a plain window and present through XPutImage.
    const bool wantsGl = requested == "auto" || requested == "opengl";
    bool gpuReady = wantsGl && TryInitX11Gpu(win, win->platform.display, screen, root, title, width, height);
    if (!gpuReady) {
        win->platform.window = XCreateSimpleWindow(
            win->platform.display, root,
            10, 10, width, height, 1,
            BlackPixel(win->platform.display, screen),
            WhitePixel(win->platform.display, screen)
        );
        XSelectInput(win->platform.display, win->platform.window, ExposureMask | KeyPressMask | StructureNotifyMask);
        XMapWindow(win->platform.display, win->platform.window);
        win->platform.gc = XCreateGC(win->platform.display, win->platform.window, 0, NULL);
        XStoreName(win->platform.display, win->platform.window, title);
    }
#endif

    std::fprintf(stdout, "%s Requested renderer: '%s'\n", FixedDebugName.c_str(), requested.c_str());
    try { SelectRenderer(win, requested); } catch (const std::exception& e) { std::printf("%s Rendering error occured: %s\n", FixedDebugName.c_str(), e.what()); }
    if (!win->rendererNote.empty()) std::fprintf(stderr, "%s %s\n", FixedDebugName.c_str(), win->rendererNote.c_str());
    int winId = g_next_window_id++; g_windows[winId] = win; lua_pushinteger(L, winId); return 1;
}

// Asks the OS for the window's CURRENT drawable (client) size and brings the
// canvas into line with it. The cached width/height only change when a resize
// event is processed, so a script that reads the size before the next
// poll_events (or after a missed event) used to get the size the window had
// when it was created. The OS is the source of truth, so every read asks it.
static void SyncSizeFromOS(NativeWindow* win) {
#if defined(_WIN32) || defined(_WIN64)
    RECT r = {};
    if (win->platform.hwnd && GetClientRect(win->platform.hwnd, &r)) ApplyClientSize(win, r.right - r.left, r.bottom - r.top);
#elif defined(__APPLE__)
    id contentView = msgSend<id>(win->platform.window, sel_registerName("contentView"));
    if (contentView) {
        const CGRect b = msgSend<CGRect>(contentView, sel_registerName("bounds"));
        ApplyClientSize(win, (int)b.size.width, (int)b.size.height);
    }
#else
    XWindowAttributes attrs;
    if (win->platform.display && XGetWindowAttributes(win->platform.display, win->platform.window, &attrs))
        ApplyClientSize(win, attrs.width, attrs.height);
#endif
}

// set_renderer(window, name) -> true | nil, reason
// Switches the 3D renderer of an open window. "vulkan", "software" and "cpu" can be switched freely. "opengl"
// needs an OpenGL-capable window: on Linux that must be chosen when the window is created, and on Windows a window
// that has used OpenGL cannot go back to the plain pixel present. The call says so instead of pretending.
static int window_set_renderer(lua_State* L) {
    const int winId = static_cast<int>(luaL_checkinteger(L, 1));
    const std::string requested =
        NormalizeRendererName(luaL_checkstring(L, 2));

    auto it = g_windows.find(winId);

    if (it == g_windows.end()) {
        lua_pushnil(L);
        lua_pushstring(L, "set_renderer: unknown window");
        return 2;
    }

    if (requested.empty()) {
        lua_pushnil(L);
        lua_pushstring(
            L,
            "set_renderer: unknown renderer "
            "(use 'auto', 'opengl', 'vulkan', 'software' or 'cpu')"
        );
        return 2;
    }

    NativeWindow* win = it->second;

    std::string blocked;

#if defined(_WIN32) || defined(_WIN64)

    if (win->renderer == "opengl" &&
        requested != "opengl" &&
        requested != "auto") {

        blocked =
            "this window already uses OpenGL, whose pixel format "
            "cannot be undone; create a new window for '" +
            requested + "'";
    }

#elif !defined(__APPLE__)

    if (requested == "opengl" && !win->platform.gpuActive) {
        blocked =
            "this window was created without an OpenGL-capable visual; "
            "create it with renderer 'opengl' or 'auto'";
    }
    else if (win->platform.gpuActive &&
             requested != "opengl" &&
             requested != "auto") {

        blocked =
            "this window was created for OpenGL and presents through GLX; "
            "create a new window for '" + requested + "'";
    }

#endif

    if (!blocked.empty()) {
        lua_pushnil(L);
        lua_pushstring(
            L,
            ("set_renderer: " + blocked).c_str()
        );
        return 2;
    }

    // Preserve the requested renderer.
    // SelectRenderer handles automatic fallback for "auto".
    SelectRenderer(win, requested);

    // Reset rendering buffers after renderer selection.
    std::fill(
        win->canvasBuffer.begin(),
        win->canvasBuffer.end(),
        win->backend ? 0x00000000u : 0xFF181818u
    );

    std::fill(
        win->depthBuffer.begin(),
        win->depthBuffer.end(),
        kDepthFar
    );

    // Initialize the first frame when a backend exists.
    if (win->backend) {
        win->backend->BeginFrame(
            win->clearR,
            win->clearG,
            win->clearB
        );
    }

    // Report the operation and any fallback information.
    lua_pushboolean(L, 1);

    if (!win->rendererNote.empty()) {
        lua_pushstring(L, win->rendererNote.c_str());
        return 2;
    }

    return 1;
}

// get_renderer(window) -> name actually in use ("opengl" | "vulkan" | "software" | "cpu"), then a description
static int window_get_renderer(lua_State* L) {
    int winId = static_cast<int>(luaL_checkinteger(L, 1));
    auto it = g_windows.find(winId);
    if (it == g_windows.end()) { lua_pushnil(L); lua_pushnil(L); return 2; }
    NativeWindow* win = it->second;
    lua_pushstring(L, win->renderer.c_str());
    lua_pushstring(L, win->backend ? win->backend->Description().c_str() : "cpu (original single-threaded rasteriser)");
    return 2;
}

// get_available_renderers() -> { "software", "cpu", plus "opengl" / "vulkan" if they can be loaded on this machine }
static int window_get_available_renderers(lua_State* L) {
    lua_newtable(L);
    int n = 0;
    auto add = [&](const char* name) { lua_pushstring(L, name); lua_rawseti(L, -2, ++n); };
#if defined(_WIN32) || defined(_WIN64)
    if (GetModuleHandleA("opengl32.dll") || LoadLibraryA("opengl32.dll")) add("opengl");
#elif defined(__APPLE__)
    add("opengl");
#else
    if (void* h = dlopen("libGL.so.1", RTLD_LAZY | RTLD_LOCAL)) { add("opengl"); dlclose(h); }
#endif
    // Vulkan is listed only when a device can really be used (an explicit request can still ask for a CPU-type one).
    if (GetVulkanVerdict().probe.usable) add("vulkan");
    add("software"); add("cpu");
    return 1;
}

static int window_get_dimensions(lua_State* L) {
    int winId = static_cast<int>(luaL_checkinteger(L, 1));
    auto it = g_windows.find(winId);
    if (it != g_windows.end()) {
        SyncSizeFromOS(it->second);
        lua_pushinteger(L, it->second->width);
        lua_pushinteger(L, it->second->height);
        return 2;
    }
    lua_pushnil(L);
    lua_pushnil(L);
    return 2;
}

static int window_set_dimensions(lua_State* L) {
    int winId = static_cast<int>(luaL_checkinteger(L, 1));
    int w = static_cast<int>(luaL_checkinteger(L, 2));
    int h = static_cast<int>(luaL_checkinteger(L, 3));

    auto it = g_windows.find(winId);
    if (it != g_windows.end()) {
        NativeWindow* win = it->second;
        ApplyClientSize(win, w, h);   // canvas, depth buffer and GPU viewport follow the new size

#if defined(_WIN32) || defined(_WIN64)
        int outerW = w, outerH = h;
        if (!win->isFullscreen) ClientToOuterSize(win->platform.styleFlags, 0, w, h, outerW, outerH);
        SetWindowPos(win->platform.hwnd, NULL, 0, 0, outerW, outerH, SWP_NOMOVE | SWP_NOZORDER);
        win->platform.bmi.bmiHeader.biWidth = w;
        win->platform.bmi.bmiHeader.biHeight = -h;
#elif defined(__APPLE__)
        // Resize the window's CONTENT area (setContentSize: takes the drawable
        // size, so the title bar is not counted), keeping the top-left fixed.
        struct { double w, h; } size = { (double)w, (double)h };
        msgSend<void>(win->platform.window, sel_registerName("setContentSize:"), CGSizeMake(size.w, size.h));
#else
        // X11 sizes the client area directly. Without this the canvas changed
        // but the real window stayed the old size, so the two disagreed.
        XResizeWindow(win->platform.display, win->platform.window, (unsigned)w, (unsigned)h);
        XFlush(win->platform.display);
#endif
    }
    return 0;
}

static int window_set_fullscreen(lua_State* L) {
    int winId = static_cast<int>(luaL_checkinteger(L, 1));
    bool enable = lua_toboolean(L, 2);

    auto it = g_windows.find(winId);
    if (it != g_windows.end()) {
        NativeWindow* win = it->second;
        if (win->isFullscreen == enable) return 0;

        win->isFullscreen = enable;
#if defined(_WIN32) || defined(_WIN64)
        if (enable) {
            GetWindowRect(win->platform.hwnd, &win->platform.savedRect);
            SetWindowLong(win->platform.hwnd, GWL_STYLE, WS_POPUP | WS_VISIBLE);
            int screenW = GetSystemMetrics(SM_CXSCREEN);
            int screenH = GetSystemMetrics(SM_CYSCREEN);
            SetWindowPos(win->platform.hwnd, HWND_TOP, 0, 0, screenW, screenH, SWP_FRAMECHANGED);
            
            win->width = screenW;
            win->height = screenH;
            win->canvasBuffer.resize(screenW * screenH, 0xFF181818);
            win->depthBuffer.resize(screenW * screenH, kDepthFar);
            win->platform.bmi.bmiHeader.biWidth = screenW;
            win->platform.bmi.bmiHeader.biHeight = -screenH;
        } else {
            SetWindowLong(win->platform.hwnd, GWL_STYLE, win->platform.styleFlags);
            // savedRect is the OUTER rect; put the window back exactly where it was,
            // then take the canvas size from what Windows says the client area is.
            int outerW = win->platform.savedRect.right - win->platform.savedRect.left;
            int outerH = win->platform.savedRect.bottom - win->platform.savedRect.top;
            SetWindowPos(win->platform.hwnd, NULL, win->platform.savedRect.left, win->platform.savedRect.top, outerW, outerH, SWP_NOZORDER | SWP_FRAMECHANGED);
            RECT client = {};
            GetClientRect(win->platform.hwnd, &client);
            int w = client.right - client.left;
            int h = client.bottom - client.top;
            
            win->width = w;
            win->height = h;
            win->canvasBuffer.resize(w * h, 0xFF181818);
            win->depthBuffer.resize(w * h, kDepthFar);
            win->platform.bmi.bmiHeader.biWidth = w;
            win->platform.bmi.bmiHeader.biHeight = -h;
        }
#endif
    }
    return 0;
}

// =========================================================================
// WINDOW-RELATIVE MOUSE POSITION
// Returns coordinates relative to the window's client/content area.
// Origin: top-left.
// =========================================================================

static int window_get_mouse_position(lua_State* L) {
    const int winId = static_cast<int>(luaL_checkinteger(L, 1));

    auto it = g_windows.find(winId);

    if (it == g_windows.end()) {
        lua_pushnil(L);
        lua_pushnil(L);
        return 2;
    }

    NativeWindow* win = it->second;

#if defined(_WIN32) || defined(_WIN64)

    POINT point{};

    if (!GetCursorPos(&point) ||
        !ScreenToClient(win->platform.hwnd, &point)) {
        lua_pushnil(L);
        lua_pushnil(L);
        return 2;
    }

    const double x = static_cast<double>(point.x);
    const double y = static_cast<double>(point.y);

    lua_pushnumber(L, x);
    lua_pushnumber(L, y);
    return 2;

#elif defined(__APPLE__)

    // Retrieve the mouse position in Cocoa window coordinates.
    const CGPoint windowPoint = msgSend<CGPoint>(
        win->platform.window,
        sel_registerName("mouseLocationOutsideOfEventStream")
    );

    // Retrieve the window's content view.
    id contentView = msgSend<id>(
        win->platform.window,
        sel_registerName("contentView")
    );

    if (!contentView) {
        lua_pushnil(L);
        lua_pushnil(L);
        return 2;
    }

    // Convert from window coordinates into content-view coordinates.
    const CGPoint localPoint = msgSend<CGPoint>(
        contentView,
        sel_registerName("convertPoint:fromView:"),
        windowPoint,
        static_cast<id>(nullptr)
    );

    const CGRect bounds = msgSend<CGRect>(
        contentView,
        sel_registerName("bounds")
    );

    const bool flipped = msgSend<bool>(
        contentView,
        sel_registerName("isFlipped")
    );

    // Convert to top-left-origin coordinates.
    const double x =
        static_cast<double>(localPoint.x - bounds.origin.x);

    const double y = flipped
        ? static_cast<double>(localPoint.y - bounds.origin.y)
        : static_cast<double>(
            bounds.origin.y + bounds.size.height - localPoint.y
        );

    lua_pushnumber(L, x);
    lua_pushnumber(L, y);
    return 2;

#else

    Window rootReturn;
    Window childReturn;

    int rootX = 0;
    int rootY = 0;
    int windowX = 0;
    int windowY = 0;

    unsigned int mask = 0;

    if (!XQueryPointer(
        win->platform.display,
        win->platform.window,
        &rootReturn,
        &childReturn,
        &rootX,
        &rootY,
        &windowX,
        &windowY,
        &mask
    )) {
        lua_pushnil(L);
        lua_pushnil(L);
        return 2;
    }

    const double x = static_cast<double>(windowX);
    const double y = static_cast<double>(windowY);

    lua_pushnumber(L, x);
    lua_pushnumber(L, y);
    return 2;

#endif
}

// =========================================================================
// WINDOW POSITION
// =========================================================================
// NOTE (macOS only): NSWindow's coordinate space has its origin at the
// bottom-left of the primary screen, unlike Win32/X11 which use top-left.
// get/set here pass the raw Cocoa frame origin straight through -- adjust
// on the Lua side if you need top-left semantics on macOS specifically.
static int window_get_position(lua_State* L) {
    int winId = static_cast<int>(luaL_checkinteger(L, 1));
    auto it = g_windows.find(winId);
    if (it == g_windows.end()) {
        lua_pushnil(L);
        lua_pushnil(L);
        return 2;
    }
    NativeWindow* win = it->second;

    #if defined(_WIN32) || defined(_WIN64)
        RECT rect{};
        GetWindowRect(win->platform.hwnd, &rect);
        lua_pushinteger(L, rect.left);
        lua_pushinteger(L, rect.top);
        return 2;
    #elif defined(__APPLE__)
        CGRect frame = msgSend<CGRect>(win->platform.window, sel_registerName("frame"));
        lua_pushinteger(L, (int)frame.origin.x);
        lua_pushinteger(L, (int)frame.origin.y);
        return 2;
    #else
        XWindowAttributes attrs{};
        XGetWindowAttributes(win->platform.display, win->platform.window, &attrs);
        int screen = DefaultScreen(win->platform.display);
        int x = 0, y = 0;
        Window child;
        XTranslateCoordinates(win->platform.display, win->platform.window, RootWindow(win->platform.display, screen), 0, 0, &x, &y, &child);
        lua_pushinteger(L, x);
        lua_pushinteger(L, y);
        return 2;
    #endif
}

static int window_set_position(lua_State* L) {
    int winId = static_cast<int>(luaL_checkinteger(L, 1));
    int x = static_cast<int>(luaL_checkinteger(L, 2));
    int y = static_cast<int>(luaL_checkinteger(L, 3));

    auto it = g_windows.find(winId);
    if (it == g_windows.end()) return 0;
    NativeWindow* win = it->second;

#if defined(_WIN32) || defined(_WIN64)
    SetWindowPos(win->platform.hwnd, NULL, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER);
#elif defined(__APPLE__)
    CGPoint point = CGPointMake((CGFloat)x, (CGFloat)y);
    msgSend<void>(win->platform.window, sel_registerName("setFrameOrigin:"), point);
#else
    XMoveWindow(win->platform.display, win->platform.window, x, y);
#endif
    return 0;
}

// =========================================================================
// DISPLAY RESOLUTION (primary monitor, not window-scoped)
// =========================================================================
static int get_display_resolution(lua_State* L) {
#if defined(_WIN32) || defined(_WIN64)
    int w = GetSystemMetrics(SM_CXSCREEN);
    int h = GetSystemMetrics(SM_CYSCREEN);
    lua_pushinteger(L, w);
    lua_pushinteger(L, h);
    return 2;
#elif defined(__APPLE__)
    CGDirectDisplayID mainDisplay = CGMainDisplayID();
    CGRect bounds = CGDisplayBounds(mainDisplay);
    lua_pushinteger(L, (int)bounds.size.width);
    lua_pushinteger(L, (int)bounds.size.height);
    return 2;
#else
    Display* tempDisplay = XOpenDisplay(NULL);
    if (!tempDisplay) {
        lua_pushnil(L);
        lua_pushnil(L);
        return 2;
    }
    int screen = DefaultScreen(tempDisplay);
    int w = DisplayWidth(tempDisplay, screen);
    int h = DisplayHeight(tempDisplay, screen);
    XCloseDisplay(tempDisplay);
    lua_pushinteger(L, w);
    lua_pushinteger(L, h);
    return 2;
#endif
}

static int window_poll_events(lua_State* L) {
#if defined(_WIN32) || defined(_WIN64)
    MSG msg;
    while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }
#elif defined(__APPLE__)
    id app = msgSend<id>(reinterpret_cast<id>(objc_getClass("NSApplication")), sel_registerName("sharedApplication"));
    // Drain the WHOLE event queue, not one event per call. This is a hand-written loop, so it is the only thing that hands
    // events to AppKit. One event per poll let a burst of mouse moves starve everything behind it: the window server's
    // minimize, restore and activate events (and the Dock's reopen request) waited their turn at one per frame, or never
    // came, which is how a minimized window could not be brought back. A pool wraps each pass so autoreleased event objects
    // are freed every poll instead of piling up, and the pass is capped so a flood cannot stall a frame.
    // "kCFRunLoopDefaultMode" is the CFString constant NSDefaultRunLoopMode; an NSString with that text is its value.
    {
        id pool = msgSend<id>(msgSend<id>(reinterpret_cast<id>(objc_getClass("NSAutoreleasePool")), sel_registerName("alloc")), sel_registerName("init"));
        id mode = msgSend<id>(reinterpret_cast<id>(objc_getClass("NSString")), sel_registerName("stringWithUTF8String:"), "kCFRunLoopDefaultMode");
        id distantPast = msgSend<id>(reinterpret_cast<id>(objc_getClass("NSDate")), sel_registerName("distantPast"));
        for (int handled = 0; handled < 256; ++handled) {
            id event = msgSend<id>(app, sel_registerName("nextEventMatchingMask:untilDate:inMode:dequeue:"),
                static_cast<unsigned long>(ULONG_MAX), distantPast, mode, true);
            if (!event) break;
            msgSend<void>(app, sel_registerName("sendEvent:"), event);
        }
        msgSend<void>(app, sel_registerName("updateWindows"));
        if (g_macIconReassertLeft > 0) { --g_macIconReassertLeft; MacShowIcon(app); }
        msgSend<void>(pool, sel_registerName("drain"));
    }
    // macOS has no resize callback in this polling loop, so read each
    // window's content size (in points; the same unit the content rect was
    // created with) and let the shared function react only if it changed.
    for (auto& pair : g_windows) {
        NativeWindow* w = pair.second;
        id contentView = msgSend<id>(w->platform.window, sel_registerName("contentView"));
        if (!contentView) continue;
        const CGRect bounds = msgSend<CGRect>(contentView, sel_registerName("bounds"));
        ApplyClientSize(w, (int)bounds.size.width, (int)bounds.size.height);
    }
#else
    for (auto& pair : g_windows) {
        NativeWindow* win = pair.second;
        while (XPending(win->platform.display)) {
            XEvent ev;
            XNextEvent(win->platform.display, &ev);
            if (ev.type == DestroyNotify) win->shouldClose = true;
            else if (ev.type == ConfigureNotify && ev.xconfigure.window == win->platform.window) ApplyClientSize(win, ev.xconfigure.width, ev.xconfigure.height);
            else if (ev.type == FocusIn  && ev.xfocus.window == win->platform.window) win->hasFocus = true;
            else if (ev.type == FocusOut && ev.xfocus.window == win->platform.window) win->hasFocus = false;
        }
    }
#endif
    return 0;
}

static int window_should_close(lua_State* L) {
    int winId = static_cast<int>(luaL_checkinteger(L, 1));
    auto it = g_windows.find(winId);
    lua_pushboolean(L, (it == g_windows.end() || it->second->shouldClose) ? 1 : 0);
    return 1;
}

static int window_clear_canvas(lua_State* L) {
    int winId = static_cast<int>(luaL_checkinteger(L, 1));
    uint8_t r = static_cast<uint8_t>(luaL_optinteger(L, 2, 0));
    uint8_t g = static_cast<uint8_t>(luaL_optinteger(L, 3, 0));
    uint8_t b = static_cast<uint8_t>(luaL_optinteger(L, 4, 0));

    auto it = g_windows.find(winId);
    if (it != g_windows.end()) {
        uint32_t color = (0xFF << 24) | (r << 16) | (g << 8) | b;
        if (it->second->backend) {
            // Backend frame: the colour clears the 3D picture, and the 2D canvas starts fully
            // transparent so it can be laid over that picture when the frame is presented.
            NativeWindow* w3 = it->second;
            w3->clearR = r / 255.0f; w3->clearG = g / 255.0f; w3->clearB = b / 255.0f;
            w3->backend->BeginFrame(w3->clearR, w3->clearG, w3->clearB);
            std::fill(w3->canvasBuffer.begin(), w3->canvasBuffer.end(), 0x00000000u);
            return 0;
        }
        std::fill(it->second->canvasBuffer.begin(), it->second->canvasBuffer.end(), color);

        // Reset the 3D depth buffer alongside the canvas -- this is what
        // makes separately-drawn cube/mesh objects occlude each other
        // correctly by distance instead of whichever was drawn last (see
        // NativeWindow::depthBuffer). Call this once per frame, before
        // your 3D draw calls, same as you already do for the canvas.
        std::fill(it->second->depthBuffer.begin(), it->second->depthBuffer.end(), kDepthFar);
    }
    return 0;
}

static int window_draw_rect(lua_State* L) {
    int winId = static_cast<int>(luaL_checkinteger(L, 1));
    int rx = static_cast<int>(luaL_checkinteger(L, 2));
    int ry = static_cast<int>(luaL_checkinteger(L, 3));
    int rw = static_cast<int>(luaL_checkinteger(L, 4));
    int rh = static_cast<int>(luaL_checkinteger(L, 5));
    uint32_t col = (0xFF << 24) | (static_cast<uint8_t>(luaL_optinteger(L, 6, 255)) << 16) 
                                | (static_cast<uint8_t>(luaL_optinteger(L, 7, 255)) << 8) 
                                | static_cast<uint8_t>(luaL_optinteger(L, 8, 255));

    auto it = g_windows.find(winId);
    if (it == g_windows.end()) return 0;
    NativeWindow* win = it->second;

    int startX = (std::max)(0, rx), endX = (std::min)(win->width, rx + rw);
    int startY = (std::max)(0, ry), endY = (std::min)(win->height, ry + rh);

    for (int y = startY; y < endY; ++y)
        for (int x = startX; x < endX; ++x)
            win->canvasBuffer[y * win->width + x] = col;
    return 0;
}

static int window_draw_line(lua_State* L) {
    int winId = static_cast<int>(luaL_checkinteger(L, 1));
    int x0 = static_cast<int>(luaL_checkinteger(L, 2));
    int y0 = static_cast<int>(luaL_checkinteger(L, 3));
    int x1 = static_cast<int>(luaL_checkinteger(L, 4));
    int y1 = static_cast<int>(luaL_checkinteger(L, 5));
    uint32_t col = (0xFF << 24) | (static_cast<uint8_t>(luaL_optinteger(L, 6, 255)) << 16) 
                                | (static_cast<uint8_t>(luaL_optinteger(L, 7, 255)) << 8) 
                                | static_cast<uint8_t>(luaL_optinteger(L, 8, 255));

    auto it = g_windows.find(winId);
    if (it != g_windows.end()) {
        Graphics::DrawLine(it->second->canvasBuffer.data(), it->second->width, it->second->height, x0, y0, x1, y1, col, it->second->aliasQuality2D);
    }
    return 0;
}

static int window_draw_circle(lua_State* L) {
    int winId = static_cast<int>(luaL_checkinteger(L, 1));
    int cx = static_cast<int>(luaL_checkinteger(L, 2));
    int cy = static_cast<int>(luaL_checkinteger(L, 3));
    int r  = static_cast<int>(luaL_checkinteger(L, 4));
    bool fill = lua_toboolean(L, 5);
    uint32_t col = (0xFF << 24) | (static_cast<uint8_t>(luaL_optinteger(L, 6, 255)) << 16) 
                                | (static_cast<uint8_t>(luaL_optinteger(L, 7, 255)) << 8) 
                                | static_cast<uint8_t>(luaL_optinteger(L, 8, 255));

    auto it = g_windows.find(winId);
    if (it != g_windows.end()) {
        Graphics::DrawCircle(it->second->canvasBuffer.data(), it->second->width, it->second->height, cx, cy, r, col, fill, it->second->aliasQuality2D);
    }
    return 0;
}

// =========================================================================
// TEXT RENDERING QUALITY / SAMPLING
// =========================================================================
// The embedded font is a fixed 8x8 bitmap -- there's no extra detail to
// reveal past that. What DOES visibly improve with more "resolution" is
// smoothing the jagged edges you get from blowing up a 1-bit-per-pixel
// bitmap: bilinear-sample the glyph as a continuous field instead of
// nearest-neighbor, then supersample multiple sub-positions per output
// pixel and average them into a soft alpha. `quality` is that supersample
// factor (quality x quality samples per pixel); past kMaxTextQuality the
// extra samples buy nothing perceptible given the fixed source detail, so
// requests are clamped down to it.
static const int kMaxTextQuality = 8;

// Bilinearly samples the glyph's binary bitmap at a continuous (u, v)
// position, returning fractional "on-ness" in [0,1] instead of a hard 0/1.
// (u, v) are in the glyph's own 8x8 coordinate space -- bit centers sit at
// (col + 0.5, row + 0.5); positions outside the 0..8 range sample as "off".
static float SampleGlyphBilinear(const uint8_t* glyph, float u, float v) {
    float fx = u - 0.5f;
    float fy = v - 0.5f;

    int x0 = (int)std::floor(fx);
    int y0 = (int)std::floor(fy);
    float tx = fx - (float)x0;
    float ty = fy - (float)y0;

    auto bitAt = [&](int gx, int gy) -> float {
        if (gx < 0 || gx > 7 || gy < 0 || gy > 7) return 0.0f;
        return (glyph[gy] & (1 << (7 - gx))) ? 1.0f : 0.0f;
    };

    float v00 = bitAt(x0, y0);
    float v10 = bitAt(x0 + 1, y0);
    float v01 = bitAt(x0, y0 + 1);
    float v11 = bitAt(x0 + 1, y0 + 1);

    float top = v00 + (v10 - v00) * tx;
    float bottom = v01 + (v11 - v01) * tx;
    return top + (bottom - top) * ty;
}

static int get_max_text_quality(lua_State* L) {
    lua_pushinteger(L, kMaxTextQuality);
    return 1;
}

// =========================================================================
// TEXT -> CACHED IMAGE (persistent handle, stroke, and render-resolution)
// =========================================================================
// window_draw_text above re-rasterizes glyph-by-glyph directly onto the
// canvas EVERY call -- fine for text that's genuinely redrawn fresh each
// frame with different content, but wasteful busywork for a TextObject
// whose string/style rarely changes: it was paying full glyph
// rasterization cost every single frame with nothing cached in between.
// These two functions let a caller render text into an offscreen
// Graphics::ImageBuffer ONCE (registered in g_images under a real,
// reusable image id), then just blit that id every frame via the
// existing draw_image/draw_image_scaled -- and critically, a caller
// that already has an id can pass it back in to be updated IN PLACE
// (same slot in g_images, same id) instead of leaking a fresh id on
// every text change.

// Computes the exact pixel footprint window_draw_text's own curX/curY
// walk would need, so the destination image buffer is sized correctly
// with no wasted or clipped rows/columns. Mirrors that function's
// newline/tab handling exactly.
// =========================================================================
// FONTS
// =========================================================================
// A registry of loaded TrueType fonts, owned here and handed to Lua as integer ids (the same model as images).
// Id 0 is the built-in default ("MaxCore Sans", an Arial-compatible Latin font) and always exists; it cannot be
// destroyed. Fonts load from a file or from a string of bytes, and every file is treated as untrusted input.
class FontRegistry {
public:
    FontRegistry() {
        auto def = std::make_unique<Ttf::Font>();
        std::string err;
        if (def->Load(DefaultFont::kData, DefaultFont::kSize, err)) fonts_[0] = std::move(def);
        else std::fprintf(stderr, "[window_management] the built-in font failed to load (%s); text will use the blocky font\n", err.c_str());
    }
    // Returns the new id, or 0 with `err` set. (0 is the default font's id, so a return of 0 means failure here.)
    int Add(const uint8_t* data, size_t size, std::string& err) {
        auto f = std::make_unique<Ttf::Font>();
        if (!f->Load(data, size, err)) return 0;
        if (fonts_.size() > 256) { err = "too many fonts are loaded; destroy some with destroy_font"; return 0; }
        const int id = nextId_++;
        fonts_[id] = std::move(f);
        return id;
    }
    Ttf::Font* Get(int id) { auto it = fonts_.find(id); return it == fonts_.end() ? nullptr : it->second.get(); }
    bool Destroy(int id) { return id != 0 && fonts_.erase(id) > 0; }
    // Frees every font the program loaded. The built-in font (id 0) stays, so text still works afterwards.
    size_t ClearLoaded() { size_t n = 0; for (auto it = fonts_.begin(); it != fonts_.end();) { if (it->first != 0) { it = fonts_.erase(it); ++n; } else ++it; } nextId_ = 1; return n; }
    size_t Count() const { return fonts_.size(); }
    bool HasDefault() const { return fonts_.count(0) > 0; }
private:
    std::unordered_map<int, std::unique_ptr<Ttf::Font>> fonts_;
    int nextId_ = 1;
};
static FontRegistry g_fonts;

// Reads a whole file, capped, without trusting its size. Returns false with `err` set on any problem.
static bool ReadWholeFile(const char* path, std::vector<uint8_t>& out, size_t maxBytes, std::string& err) {
    FILE* f = std::fopen(path, "rb");
    if (!f) { err = std::string("could not open '") + path + "'"; return false; }
    out.clear();
    uint8_t buf[65536]; size_t n;
    while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) {
        if (out.size() + n > maxBytes) { std::fclose(f); err = "file is too large"; return false; }
        out.insert(out.end(), buf, buf + n);
    }
    const bool bad = std::ferror(f) != 0;
    std::fclose(f);
    if (bad) { err = "error while reading the file"; return false; }
    if (out.empty()) { err = "file is empty"; return false; }
    return true;
}

// load_font(path) -> fontId | nil, reason
static int font_load(lua_State* L) {
    const char* path = luaL_checkstring(L, 1);
    std::vector<uint8_t> bytes; std::string err;
    if (!ReadWholeFile(path, bytes, Ttf::kMaxFileBytes, err)) { lua_pushnil(L); lua_pushstring(L, ("load_font: " + err).c_str()); return 2; }
    const int id = g_fonts.Add(bytes.data(), bytes.size(), err);
    if (!id) { lua_pushnil(L); lua_pushstring(L, ("load_font: " + err).c_str()); return 2; }
    lua_pushinteger(L, id);
    return 1;
}
// load_font_data(bytes) -> fontId | nil, reason      (for fonts embedded in a script or fetched some other way)
static int font_load_data(lua_State* L) {
    size_t len = 0; const char* data = luaL_checklstring(L, 1, &len);
    std::string err;
    const int id = g_fonts.Add(reinterpret_cast<const uint8_t*>(data), len, err);
    if (!id) { lua_pushnil(L); lua_pushstring(L, ("load_font_data: " + err).c_str()); return 2; }
    lua_pushinteger(L, id);
    return 1;
}
static int font_destroy(lua_State* L) {
    const int id = static_cast<int>(luaL_checkinteger(L, 1));
    lua_pushboolean(L, g_fonts.Destroy(id) ? 1 : 0);
    return 1;
}
// ---- reading a colour from a Lua value: { r, g, b [, a] } with 0..255, or one AARRGGBB integer ----
static bool ReadColorArg(lua_State* L, int idx, uint32_t& out, std::string& err, const char* what) {
    idx = lua_absindex(L, idx);
    if (lua_isnumber(L, idx)) { out = static_cast<uint32_t>(lua_tointeger(L, idx)); if ((out >> 24) == 0) out |= 0xFF000000u; return true; }
    if (!lua_istable(L, idx)) { err = std::string(what) + " must be a table {r, g, b[, a]} or a colour number"; return false; }
    int c[4] = {255, 255, 255, 255};
    for (int i = 1; i <= 4; ++i) {
        lua_rawgeti(L, idx, i);
        if (lua_isnil(L, -1)) { lua_pop(L, 1); if (i <= 3) { err = std::string(what) + " needs r, g and b"; return false; } break; }
        if (!lua_isnumber(L, -1)) { lua_pop(L, 1); err = std::string(what) + ": entry " + std::to_string(i) + " is not a number"; return false; }
        c[i - 1] = static_cast<int>(lua_tonumber(L, -1)); lua_pop(L, 1);
        if (c[i - 1] < 0 || c[i - 1] > 255) { err = std::string(what) + ": entry " + std::to_string(i) + " is outside 0..255"; return false; }
    }
    out = ((uint32_t)c[3] << 24) | ((uint32_t)c[0] << 16) | ((uint32_t)c[1] << 8) | (uint32_t)c[2];
    return true;
}

// draw_text_ttf-style rendering into the image registry:
//   render_text(text, options) -> imageId, width, height | nil, reason
//   options (all optional): font = fontId (default 0, the built-in font), size = pixels (default 16),
//     color = {r,g,b[,a]}, stroke = {color = {...}, width = px}, align = "left"|"center"|"right",
//     width = wrap to this many pixels, spacing = line height multiplier, image = an existing image id to REUSE
//     (the same "catch the pointer" idea as render_text_to_image: no new slot, the old pixels are replaced)
static int text_render_ttf(lua_State* L) {
    const char* text = luaL_checkstring(L, 1);
    TextLayout::Options opt;
    int fontId = 0, reuseId = 0;
    std::string err;
    if (lua_istable(L, 2)) {
        lua_getfield(L, 2, "font"); if (!lua_isnil(L, -1)) { if (!lua_isnumber(L, -1)) { lua_pop(L, 1); lua_pushnil(L); lua_pushstring(L, "render_text: font must be a font id (from load_font)"); return 2; } fontId = static_cast<int>(lua_tointeger(L, -1)); } lua_pop(L, 1);
        lua_getfield(L, 2, "size"); if (!lua_isnil(L, -1)) { if (!lua_isnumber(L, -1)) { lua_pop(L, 1); lua_pushnil(L); lua_pushstring(L, "render_text: size must be a number of pixels"); return 2; } opt.size = static_cast<float>(lua_tonumber(L, -1)); } lua_pop(L, 1);
        lua_getfield(L, 2, "color"); if (!lua_isnil(L, -1) && !ReadColorArg(L, -1, opt.color, err, "render_text: color")) { lua_pop(L, 1); lua_pushnil(L); lua_pushstring(L, err.c_str()); return 2; } lua_pop(L, 1);
        lua_getfield(L, 2, "stroke");
        if (lua_istable(L, -1)) {
            opt.stroke = true;
            lua_getfield(L, -1, "color"); if (!lua_isnil(L, -1) && !ReadColorArg(L, -1, opt.strokeColor, err, "render_text: stroke.color")) { lua_pop(L, 2); lua_pushnil(L); lua_pushstring(L, err.c_str()); return 2; } lua_pop(L, 1);
            lua_getfield(L, -1, "width"); if (lua_isnumber(L, -1)) opt.strokeWidth = static_cast<float>(lua_tonumber(L, -1)); lua_pop(L, 1);
            if (!(opt.strokeWidth > 0.0f) || opt.strokeWidth > 32.0f) { lua_pop(L, 1); lua_pushnil(L); lua_pushstring(L, "render_text: stroke.width must be between 0 and 32 pixels"); return 2; }
        } else if (!lua_isnil(L, -1)) { lua_pop(L, 1); lua_pushnil(L); lua_pushstring(L, "render_text: stroke must be a table {color = {...}, width = n}"); return 2; }
        lua_pop(L, 1);
        lua_getfield(L, 2, "align");
        if (lua_isstring(L, -1)) {
            const char* a = lua_tostring(L, -1);
            if (EqualsIgnoreCase(a, "left")) opt.align = TextLayout::Align::Left;
            else if (EqualsIgnoreCase(a, "center") || EqualsIgnoreCase(a, "centre")) opt.align = TextLayout::Align::Center;
            else if (EqualsIgnoreCase(a, "right")) opt.align = TextLayout::Align::Right;
            else { lua_pop(L, 1); lua_pushnil(L); lua_pushstring(L, "render_text: align must be 'left', 'center' or 'right'"); return 2; }
        } else if (!lua_isnil(L, -1)) { lua_pop(L, 1); lua_pushnil(L); lua_pushstring(L, "render_text: align must be a string"); return 2; }
        lua_pop(L, 1);
        lua_getfield(L, 2, "width"); if (lua_isnumber(L, -1)) opt.maxWidth = static_cast<float>(lua_tonumber(L, -1)); lua_pop(L, 1);
        lua_getfield(L, 2, "spacing"); if (lua_isnumber(L, -1)) opt.lineSpacing = static_cast<float>(lua_tonumber(L, -1)); lua_pop(L, 1);
        lua_getfield(L, 2, "image"); if (lua_isnumber(L, -1)) reuseId = static_cast<int>(lua_tointeger(L, -1)); lua_pop(L, 1);
    } else if (!lua_isnoneornil(L, 2)) { lua_pushnil(L); lua_pushstring(L, "render_text: the second argument must be an options table"); return 2; }

    if (!(opt.size >= 1.0f) || opt.size > 1024.0f) { lua_pushnil(L); lua_pushstring(L, "render_text: size must be between 1 and 1024 pixels"); return 2; }
    if (opt.maxWidth < 0.0f || !std::isfinite(opt.maxWidth)) { lua_pushnil(L); lua_pushstring(L, "render_text: width must be a positive number"); return 2; }
    if (!(opt.lineSpacing > 0.0f) || opt.lineSpacing > 10.0f) { lua_pushnil(L); lua_pushstring(L, "render_text: spacing must be between 0 and 10"); return 2; }
    Ttf::Font* font = g_fonts.Get(fontId);
    if (!font) {
        lua_pushnil(L);
        lua_pushstring(L, fontId == 0 ? "render_text: the built-in font is unavailable" : ("render_text: font " + std::to_string(fontId) + " does not exist (destroyed or never loaded)").c_str());
        return 2;
    }

    std::vector<uint32_t> pixels; int w = 0, h = 0;
    if (!TextLayout::Render(*font, text, opt, pixels, w, h)) {
        // Nothing to draw (empty text) or too large. Release a reused image so it is not pinned forever.
        if (reuseId > 0) g_images.Destroy(reuseId);
        if (text[0] == '\0') { lua_pushnil(L); lua_pushstring(L, "render_text: the text is empty"); return 2; }
        lua_pushnil(L); lua_pushstring(L, "render_text: the text is too large to render at this size"); return 2;
    }
    Graphics::ImageBuffer img; img.width = w; img.height = h; img.pixels = std::move(pixels);
    int imgId;
    if (reuseId > 0 && g_images.Contains(reuseId)) { imgId = reuseId; g_images.Replace(imgId, std::move(img)); }
    else imgId = g_images.Add(std::move(img));
    lua_pushinteger(L, imgId); lua_pushinteger(L, w); lua_pushinteger(L, h);
    return 3;
}

// measure_text(text, options) -> width, height, lineCount | nil, reason     (same options as render_text; draws nothing)
static int text_measure_ttf(lua_State* L) {
    const char* text = luaL_checkstring(L, 1);
    TextLayout::Options opt; int fontId = 0;
    if (lua_istable(L, 2)) {
        lua_getfield(L, 2, "font"); if (lua_isnumber(L, -1)) fontId = static_cast<int>(lua_tointeger(L, -1)); lua_pop(L, 1);
        lua_getfield(L, 2, "size"); if (lua_isnumber(L, -1)) opt.size = static_cast<float>(lua_tonumber(L, -1)); lua_pop(L, 1);
        lua_getfield(L, 2, "width"); if (lua_isnumber(L, -1)) opt.maxWidth = static_cast<float>(lua_tonumber(L, -1)); lua_pop(L, 1);
        lua_getfield(L, 2, "spacing"); if (lua_isnumber(L, -1)) opt.lineSpacing = static_cast<float>(lua_tonumber(L, -1)); lua_pop(L, 1);
    }
    if (!(opt.size >= 1.0f) || opt.size > 1024.0f) { lua_pushnil(L); lua_pushstring(L, "measure_text: size must be between 1 and 1024 pixels"); return 2; }
    Ttf::Font* font = g_fonts.Get(fontId);
    if (!font) { lua_pushnil(L); lua_pushstring(L, "measure_text: no such font"); return 2; }
    const TextLayout::Layout lay = TextLayout::Measure(*font, text, opt);
    lua_pushnumber(L, lay.width); lua_pushnumber(L, lay.height); lua_pushinteger(L, (lua_Integer)lay.lines.size());
    return 3;
}

// font_info(fontId) -> { name, glyphs, ascent, descent, lineHeight } at size 1 em = 100 px | nil, reason
static int font_info(lua_State* L) {
    const int id = static_cast<int>(luaL_optinteger(L, 1, 0));
    Ttf::Font* f = g_fonts.Get(id);
    if (!f) { lua_pushnil(L); lua_pushstring(L, "font_info: no such font"); return 2; }
    const Ttf::Metrics m = f->GetMetrics(100.0f);
    lua_newtable(L);
    lua_pushstring(L, f->Name().c_str()); lua_setfield(L, -2, "name");
    lua_pushinteger(L, f->GlyphCount()); lua_setfield(L, -2, "glyphs");
    lua_pushnumber(L, m.ascent / 100.0); lua_setfield(L, -2, "ascent");
    lua_pushnumber(L, m.descent / 100.0); lua_setfield(L, -2, "descent");
    lua_pushnumber(L, m.lineHeight / 100.0); lua_setfield(L, -2, "lineHeight");
    return 1;
}

static void MeasureText(const char* text, int scale, int& outWidth, int& outHeight) {
    int fontDim = 8 * scale;
    int tabSpaces = 4;
    int curX = 0, maxX = 0;
    int lines = 1;
    size_t len = std::strlen(text);
    for (size_t i = 0; i < len; ++i) {
        char ch = text[i];
        if (ch == '\n') { maxX = (std::max)(maxX, curX); curX = 0; lines++; continue; }
        if (ch == '\t') { curX += fontDim * tabSpaces; continue; }
        if (ch < 32 || ch > 126) continue;
        curX += fontDim;
    }
    maxX = (std::max)(maxX, curX);
    outWidth = maxX;
    outHeight = fontDim + (lines - 1) * (fontDim + 2 * scale);
}

// Rasterizes `text` into `img` (resized/cleared to fit), with the SAME
// dual hard/antialiased path window_draw_text uses, plus an optional
// stroke: for each pixel, a small ring of SampleGlyphBilinear probes at
// `strokeWidth` pixels out (8 directions) finds how close solid glyph
// material is; where the ring says "close" but this pixel's own fill
// coverage is low, that's the outline band. Composited with standard
// premultiplied-alpha "over" math (stroke layer, then fill layer on top)
// so the edge fades smoothly instead of a hard ring. Note: a stroke
// wider than the gap between glyphs can get clipped at a glyph cell's
// own 8x8 boundary (each glyph only samples its own bitmap) -- a
// cosmetic limit at small-to-moderate strokeWidth, not a functional bug.
static void RasterizeTextToImage(
    const char* text, int scale, int quality,
    uint8_t fr, uint8_t fg, uint8_t fb,
    bool hasStroke, uint8_t sr, uint8_t sg, uint8_t sb, int strokeWidth,
    Graphics::ImageBuffer& img
) {
    int width = 0, height = 0;
    MeasureText(text, scale, width, height);
    img.width = (std::max)(width, 1);
    img.height = (std::max)(height, 1);
    img.pixels.assign((size_t)img.width * (size_t)img.height, 0x00000000u);
    if (width <= 0 || height <= 0) return;

    static const float kRingDirs[8][2] = {
        {1.0f, 0.0f}, {-1.0f, 0.0f}, {0.0f, 1.0f}, {0.0f, -1.0f},
        {0.7071f, 0.7071f}, {-0.7071f, 0.7071f}, {0.7071f, -0.7071f}, {-0.7071f, -0.7071f}
    };

    int fontDim = 8 * scale;
    int tabSpaces = 4;
    int curX = 0, curY = 0;
    size_t len = std::strlen(text);

    for (size_t i = 0; i < len; ++i) {
        char ch = text[i];
        if (ch == '\n') { curX = 0; curY += fontDim + (2 * scale); continue; }
        if (ch == '\t') { curX += fontDim * tabSpaces; continue; }
        if (ch < 32 || ch > 126) continue;

        const uint8_t* glyph = g_font8x8[ch - 32];

        for (int oy = 0; oy < fontDim; ++oy) {
            for (int ox = 0; ox < fontDim; ++ox) {
                float fillCoverage;
                if (quality <= 0 && !hasStroke) {
                    // Exact original blocky look when no AA/stroke requested.
                    int px8 = ox / scale, py8 = oy / scale;
                    fillCoverage = (glyph[py8] & (1 << (7 - px8))) ? 1.0f : 0.0f;
                } else {
                    int effQuality = (std::max)(quality, 1);
                    if (effQuality > kMaxTextQuality) effQuality = kMaxTextQuality;
                    float coverage = 0.0f;
                    for (int sy = 0; sy < effQuality; ++sy) {
                        for (int sx = 0; sx < effQuality; ++sx) {
                            float u = (ox + (sx + 0.5f) / effQuality) / (float)scale;
                            float v = (oy + (sy + 0.5f) / effQuality) / (float)scale;
                            coverage += SampleGlyphBilinear(glyph, u, v);
                        }
                    }
                    fillCoverage = coverage / (float)(effQuality * effQuality);
                }

                float ringCoverage = 0.0f;
                if (hasStroke && strokeWidth > 0) {
                    for (int d = 0; d < 8; ++d) {
                        float u = (ox + 0.5f + kRingDirs[d][0] * strokeWidth) / (float)scale;
                        float v = (oy + 0.5f + kRingDirs[d][1] * strokeWidth) / (float)scale;
                        ringCoverage = (std::max)(ringCoverage, SampleGlyphBilinear(glyph, u, v));
                    }
                }

                float outA = fillCoverage + ringCoverage * (1.0f - fillCoverage);
                if (outA <= 0.003f) continue;

                float outR = (fr * fillCoverage + sr * ringCoverage * (1.0f - fillCoverage)) / outA;
                float outG = (fg * fillCoverage + sg * ringCoverage * (1.0f - fillCoverage)) / outA;
                float outB = (fb * fillCoverage + sb * ringCoverage * (1.0f - fillCoverage)) / outA;

                int drawX = curX + ox;
                int drawY = curY + oy;
                if (drawX < 0 || drawX >= img.width || drawY < 0 || drawY >= img.height) continue;

                uint8_t A8 = (uint8_t)(outA * 255.0f + 0.5f);
                uint8_t R8 = (uint8_t)outR, G8 = (uint8_t)outG, B8 = (uint8_t)outB;
                img.pixels[drawY * img.width + drawX] = ((uint32_t)A8 << 24) | ((uint32_t)R8 << 16) | ((uint32_t)G8 << 8) | (uint32_t)B8;
            }
        }
        curX += fontDim;
    }
}

// existingImgId: pass a previous return value to update THAT SAME image
// (same id, same g_images slot -- no new allocation, no leaked handle)
// instead of minting a new one. Pass 0/nil for a fresh image. Returns
// (imgId, width, height), or nil if the text measures to an empty image
// (e.g. an empty string).
static int text_render_to_image(lua_State* L) {
    int existingImgId = static_cast<int>(luaL_optinteger(L, 1, 0));
    const char* text = luaL_checkstring(L, 2);
    int scale = static_cast<int>(luaL_optinteger(L, 3, 1));
    if (scale < 1) scale = 1;
    uint8_t fr = static_cast<uint8_t>(luaL_optinteger(L, 4, 255));
    uint8_t fg = static_cast<uint8_t>(luaL_optinteger(L, 5, 255));
    uint8_t fb = static_cast<uint8_t>(luaL_optinteger(L, 6, 255));
    int quality = static_cast<int>(luaL_optinteger(L, 7, 0));
    if (quality < 0) quality = 0;

    uint8_t sr = static_cast<uint8_t>(luaL_optinteger(L, 8, 0));
    uint8_t sg = static_cast<uint8_t>(luaL_optinteger(L, 9, 0));
    uint8_t sb = static_cast<uint8_t>(luaL_optinteger(L, 10, 0));
    int strokeWidth = static_cast<int>(luaL_optinteger(L, 11, 0));
    bool hasStroke = !lua_isnoneornil(L, 8) && strokeWidth > 0; // stroke only if a color was actually given AND width > 0

    int width = 0, height = 0;
    MeasureText(text, scale, width, height);
    if (width <= 0 || height <= 0) {
        // Empty text: release the caller's previous bitmap now instead of
        // leaving it pinned in the registry until the process exits.
        if (existingImgId > 0) g_images.Destroy(existingImgId);
        lua_pushnil(L);
        return 1;
    }

    Graphics::ImageBuffer img;
    RasterizeTextToImage(text, scale, quality, fr, fg, fb, hasStroke, sr, sg, sb, strokeWidth, img);

    int imgId;
    if (existingImgId > 0 && g_images.Contains(existingImgId)) {
        imgId = existingImgId; // reuse the SAME id/slot -- this is the "catch the pointer" path
        g_images.Replace(imgId, std::move(img));
    } else {
        imgId = g_images.Add(std::move(img));
    }

    lua_pushinteger(L, imgId);
    lua_pushinteger(L, width);
    lua_pushinteger(L, height);
    return 3;
}

// Blits an image scaled to an arbitrary destination width/height via
// bilinear filtering, alpha-composited exactly like draw_image. This is
// what makes "render text bigger than displayed, then downscale" work --
// e.g. render_text_to_image with a large scale/quality for crisp source
// detail (matching roughly a system font's pixel density), then draw it
// back down at the actual on-screen size for smoother edges than 1:1
// rendering at the small size could produce directly.
static int image_draw_scaled(lua_State* L) {
    int winId = static_cast<int>(luaL_checkinteger(L, 1));
    int imgId = static_cast<int>(luaL_checkinteger(L, 2));
    int dx = static_cast<int>(luaL_checkinteger(L, 3));
    int dy = static_cast<int>(luaL_checkinteger(L, 4));
    int destW = static_cast<int>(luaL_checkinteger(L, 5));
    int destH = static_cast<int>(luaL_checkinteger(L, 6));

    auto itWin = g_windows.find(winId);
    auto imgSnap = g_images.Acquire(imgId);
    if (itWin == g_windows.end() || !imgSnap) return 0;
    if (destW <= 0 || destH <= 0) return 0;
    NativeWindow* win = itWin->second;
    const Graphics::ImageBuffer& img = *imgSnap;
    if (img.width <= 0 || img.height <= 0) return 0;

    for (int oy = 0; oy < destH; ++oy) {
        int py = dy + oy;
        if (py < 0 || py >= win->height) continue;
        float v = (oy + 0.5f) * (float)img.height / (float)destH;

        for (int ox = 0; ox < destW; ++ox) {
            int px = dx + ox;
            if (px < 0 || px >= win->width) continue;
            float u = (ox + 0.5f) * (float)img.width / (float)destW;

            // Bilinear sample of the source image (with per-channel
            // premultiplied-by-alpha interpolation so semi-transparent
            // edges downscale/upscale without dark fringing).
            float fx = u - 0.5f, fy = v - 0.5f;
            int x0 = (int)std::floor(fx), y0 = (int)std::floor(fy);
            float tx = fx - (float)x0, ty = fy - (float)y0;

            auto sampleAt = [&](int gx, int gy, float& a, float& r, float& g, float& b) {
                if (gx < 0) gx = 0; if (gx >= img.width) gx = img.width - 1;
                if (gy < 0) gy = 0; if (gy >= img.height) gy = img.height - 1;
                uint32_t c = img.pixels[gy * img.width + gx];
                a = ((c >> 24) & 0xFF) / 255.0f;
                r = ((c >> 16) & 0xFF) * a;
                g = ((c >> 8) & 0xFF) * a;
                b = (c & 0xFF) * a;
            };

            float a00, r00, g00, b00, a10, r10, g10, b10, a01, r01, g01, b01, a11, r11, g11, b11;
            sampleAt(x0, y0, a00, r00, g00, b00);
            sampleAt(x0 + 1, y0, a10, r10, g10, b10);
            sampleAt(x0, y0 + 1, a01, r01, g01, b01);
            sampleAt(x0 + 1, y0 + 1, a11, r11, g11, b11);

            float aTop = a00 + (a10 - a00) * tx, aBot = a01 + (a11 - a01) * tx;
            float alpha = aTop + (aBot - aTop) * ty;
            if (alpha <= 0.003f) continue;

            float rTop = r00 + (r10 - r00) * tx, rBot = r01 + (r11 - r01) * tx;
            float gTop = g00 + (g10 - g00) * tx, gBot = g01 + (g11 - g01) * tx;
            float bTop = b00 + (b10 - b00) * tx, bBot = b01 + (b11 - b01) * tx;
            float rPremul = rTop + (rBot - rTop) * ty;
            float gPremul = gTop + (gBot - gTop) * ty;
            float bPremul = bTop + (bBot - bTop) * ty;
            uint32_t srcColor = ((uint32_t)(rPremul / alpha) << 16) | ((uint32_t)(gPremul / alpha) << 8) | (uint32_t)(bPremul / alpha);

            Graphics::BlendPixel(win->canvasBuffer.data(), win->width, win->height, px, py, srcColor, alpha);
        }
    }
    return 0;
}

// =========================================================================
// TEXT RENDERER WITH \n AND \t CONTROL
// =========================================================================
// `quality` (last, optional arg) selects the sampling mode: 0 (default)
// keeps the exact original behavior -- hard nearest-neighbor blocky
// pixels, zero extra cost, byte-for-byte identical to before this
// feature existed. 1..kMaxTextQuality switches to the bilinear
// supersampled path described above; anything higher is clamped down to
// kMaxTextQuality. Returns the quality level actually used, so callers
// asking for more than the renderer can do can tell they got capped.
static int window_draw_text(lua_State* L) {
    int winId = static_cast<int>(luaL_checkinteger(L, 1));
    const char* text = luaL_checkstring(L, 2);
    int startX = static_cast<int>(luaL_checkinteger(L, 3));
    int startY = static_cast<int>(luaL_checkinteger(L, 4));
    int scale = static_cast<int>(luaL_optinteger(L, 5, 1));
    uint8_t r = static_cast<uint8_t>(luaL_optinteger(L, 6, 255));
    uint8_t g = static_cast<uint8_t>(luaL_optinteger(L, 7, 255));
    uint8_t b = static_cast<uint8_t>(luaL_optinteger(L, 8, 255));

    int quality = static_cast<int>(luaL_optinteger(L, 9, 0));
    if (quality < 0) quality = 0;
    if (quality > kMaxTextQuality) quality = kMaxTextQuality;

    auto it = g_windows.find(winId);
    if (it == g_windows.end()) {
        lua_pushinteger(L, quality);
        return 1;
    }
    NativeWindow* win = it->second;

    uint32_t col = (0xFF << 24) | (r << 16) | (g << 8) | b;
    int curX = startX;
    int curY = startY;
    int fontDim = 8 * scale;
    int tabSpaces = 4;

    size_t len = std::strlen(text);
    for (size_t i = 0; i < len; ++i) {
        char ch = text[i];

        if (ch == '\n') {
            curX = startX;
            curY += fontDim + (2 * scale);
            continue;
        }
        if (ch == '\t') {
            curX += fontDim * tabSpaces;
            continue;
        }
        if (ch < 32 || ch > 126) continue;

        int glyphIdx = ch - 32;
        const uint8_t* glyph = g_font8x8[glyphIdx];

        if (quality <= 0) {
            // Original path: hard nearest-neighbor blocky pixels, kept
            // exactly as-is so omitting `quality` is a complete no-op.
            for (int py = 0; py < 8; ++py) {
                for (int px = 0; px < 8; ++px) {
                    if (glyph[py] & (1 << (7 - px))) {
                        for (int sy = 0; sy < scale; ++sy) {
                            for (int sx = 0; sx < scale; ++sx) {
                                int drawX = curX + (px * scale) + sx;
                                int drawY = curY + (py * scale) + sy;
                                if (drawX >= 0 && drawX < win->width && drawY >= 0 && drawY < win->height) {
                                    win->canvasBuffer[drawY * win->width + drawX] = col;
                                }
                            }
                        }
                    }
                }
            }
        } else {
            // Anti-aliased path: bilinear-sample the glyph with
            // quality x quality sub-samples per output pixel, averaged
            // into a smooth alpha and blended over the existing canvas.
            for (int oy = 0; oy < fontDim; ++oy) {
                for (int ox = 0; ox < fontDim; ++ox) {
                    float coverage = 0.0f;
                    for (int sy = 0; sy < quality; ++sy) {
                        for (int sx = 0; sx < quality; ++sx) {
                            float u = (ox + (sx + 0.5f) / quality) / (float)scale;
                            float v = (oy + (sy + 0.5f) / quality) / (float)scale;
                            coverage += SampleGlyphBilinear(glyph, u, v);
                        }
                    }
                    coverage /= (float)(quality * quality);
                    if (coverage <= 0.003f) continue; // effectively zero -- skip the blend

                    int drawX = curX + ox;
                    int drawY = curY + oy;
                    Graphics::BlendPixel(win->canvasBuffer.data(), win->width, win->height, drawX, drawY, col, coverage);
                }
            }
        }
        curX += fontDim;
    }

    lua_pushinteger(L, quality);
    return 1;
}

// // =========================================================================
// // TEXT RENDERER WITH \n AND \t CONTROL
// // =========================================================================
// // `quality` (last, optional arg) selects the sampling mode: 0 (default)
// // keeps the exact original behavior -- hard nearest-neighbor blocky
// // pixels, zero extra cost, byte-for-byte identical to before this
// // feature existed. 1..kMaxTextQuality switches to the bilinear
// // supersampled path described above; anything higher is clamped down to
// // kMaxTextQuality. Returns the quality level actually used, so callers
// // asking for more than the renderer can do can tell they got capped.
// static int window_draw_text(lua_State* L) {
//     int winId = static_cast<int>(luaL_checkinteger(L, 1));
//     const char* text = luaL_checkstring(L, 2);
//     int startX = static_cast<int>(luaL_checkinteger(L, 3));
//     int startY = static_cast<int>(luaL_checkinteger(L, 4));
//     int scale = static_cast<int>(luaL_optinteger(L, 5, 1));
//     uint8_t r = static_cast<uint8_t>(luaL_optinteger(L, 6, 255));
//     uint8_t g = static_cast<uint8_t>(luaL_optinteger(L, 7, 255));
//     uint8_t b = static_cast<uint8_t>(luaL_optinteger(L, 8, 255));

//     int quality = static_cast<int>(luaL_optinteger(L, 9, 0));
//     if (quality < 0) quality = 0;
//     if (quality > kMaxTextQuality) quality = kMaxTextQuality;

//     auto it = g_windows.find(winId);
//     if (it == g_windows.end()) {
//         lua_pushinteger(L, quality);
//         return 1;
//     }
//     NativeWindow* win = it->second;

//     uint32_t col = (0xFF << 24) | (r << 16) | (g << 8) | b;
//     int curX = startX;
//     int curY = startY;
//     int fontDim = 8 * scale;
//     int tabSpaces = 4;

//     size_t len = std::strlen(text);
//     for (size_t i = 0; i < len; ++i) {
//         char ch = text[i];

//         if (ch == '\n') {
//             curX = startX;
//             curY += fontDim + (2 * scale);
//             continue;
//         }
//         if (ch == '\t') {
//             curX += fontDim * tabSpaces;
//             continue;
//         }
//         if (ch < 32 || ch > 126) continue;

//         int glyphIdx = ch - 32;
//         const uint8_t* glyph = g_font8x8[glyphIdx];

//         if (quality <= 0) {
//             // Original path: hard nearest-neighbor blocky pixels, kept
//             // exactly as-is so omitting `quality` is a complete no-op.
//             for (int py = 0; py < 8; ++py) {
//                 for (int px = 0; px < 8; ++px) {
//                     if (glyph[py] & (1 << (7 - px))) {
//                         for (int sy = 0; sy < scale; ++sy) {
//                             for (int sx = 0; sx < scale; ++sx) {
//                                 int drawX = curX + (px * scale) + sx;
//                                 int drawY = curY + (py * scale) + sy;
//                                 if (drawX >= 0 && drawX < win->width && drawY >= 0 && drawY < win->height) {
//                                     win->canvasBuffer[drawY * win->width + drawX] = col;
//                                 }
//                             }
//                         }
//                     }
//                 }
//             }
//         } else {
//             // Anti-aliased path: bilinear-sample the glyph with
//             // quality x quality sub-samples per output pixel, averaged
//             // into a smooth alpha and blended over the existing canvas.
//             for (int oy = 0; oy < fontDim; ++oy) {
//                 for (int ox = 0; ox < fontDim; ++ox) {
//                     float coverage = 0.0f;
//                     for (int sy = 0; sy < quality; ++sy) {
//                         for (int sx = 0; sx < quality; ++sx) {
//                             float u = (ox + (sx + 0.5f) / quality) / (float)scale;
//                             float v = (oy + (sy + 0.5f) / quality) / (float)scale;
//                             coverage += SampleGlyphBilinear(glyph, u, v);
//                         }
//                     }
//                     coverage /= (float)(quality * quality);
//                     if (coverage <= 0.003f) continue; // effectively zero -- skip the blend

//                     int drawX = curX + ox;
//                     int drawY = curY + oy;
//                     Graphics::BlendPixel(win->canvasBuffer.data(), win->width, win->height, drawX, drawY, col, coverage);
//                 }
//             }
//         }
//         curX += fontDim;
//     }

//     lua_pushinteger(L, quality);
//     return 1;
// }

// =========================================================================
// POLYGON CREATOR (SUPPORTS DIRECT TABLE OR UNPACKED TUPLES)
// =========================================================================
static int window_draw_polygon(lua_State* L) {
    int winId = static_cast<int>(luaL_checkinteger(L, 1));
    auto it = g_windows.find(winId);
    if (it == g_windows.end()) return 0;
    NativeWindow* win = it->second;

    std::vector<Graphics::Vec2> points;
    uint8_t r = 255, g = 255, b = 255;
    bool fill = false;

    if (lua_istable(L, 2)) {
        // Mode 1: Table input -> draw_polygon(winId, {{x,y}, {x,y}}, r, g, b, fill)
        // OR Flat Table -> draw_polygon(winId, {x1, y1, x2, y2, ...}, r, g, b, fill)
        size_t len = lua_rawlen(L, 2);
        for (size_t i = 1; i <= len; ++i) {
            lua_rawgeti(L, 2, i);
            if (lua_istable(L, -1)) {
                lua_rawgeti(L, -1, 1);
                lua_rawgeti(L, -2, 2);
                float px = static_cast<float>(lua_tonumber(L, -2));
                float py = static_cast<float>(lua_tonumber(L, -1));
                points.push_back({px, py});
                lua_pop(L, 2);
            } else if (lua_isnumber(L, -1)) {
                float px = static_cast<float>(lua_tonumber(L, -1));
                if (i + 1 <= len) {
                    lua_pop(L, 1);
                    lua_rawgeti(L, 2, ++i);
                    float py = static_cast<float>(lua_tonumber(L, -1));
                    points.push_back({px, py});
                }
            }
            lua_pop(L, 1);
        }
        r = static_cast<uint8_t>(luaL_optinteger(L, 3, 255));
        g = static_cast<uint8_t>(luaL_optinteger(L, 4, 255));
        b = static_cast<uint8_t>(luaL_optinteger(L, 5, 255));
        fill = lua_toboolean(L, 6);
    } else {
        // Mode 2: Direct unpacked tuple -> draw_polygon(winId, fill, r, g, b, x1, y1, x2, y2, x3, y3...)
        fill = lua_toboolean(L, 2);
        r = static_cast<uint8_t>(luaL_optinteger(L, 3, 255));
        g = static_cast<uint8_t>(luaL_optinteger(L, 4, 255));
        b = static_cast<uint8_t>(luaL_optinteger(L, 5, 255));

        int top = lua_gettop(L);
        for (int i = 6; i <= top; i += 2) {
            if (i + 1 <= top) {
                float px = static_cast<float>(luaL_checknumber(L, i));
                float py = static_cast<float>(luaL_checknumber(L, i + 1));
                points.push_back({px, py});
            }
        }
    }

    if (points.size() < 3) return 0;
    uint32_t col = (0xFF << 24) | (r << 16) | (g << 8) | b;

    if (fill) {
        // Triangle Fan Triangulation
        for (size_t i = 1; i < points.size() - 1; ++i) {
            FillTriangle(win->canvasBuffer.data(), win->width, win->height, points[0], points[i], points[i + 1], col, win->aliasQuality2D);
        }
    } else {
        // Outline wireframe loop
        for (size_t i = 0; i < points.size(); ++i) {
            Graphics::Vec2 p1 = points[i];
            Graphics::Vec2 p2 = points[(i + 1) % points.size()];
            Graphics::DrawLine(win->canvasBuffer.data(), win->width, win->height, (int)p1.x, (int)p1.y, (int)p2.x, (int)p2.y, col, win->aliasQuality2D);
        }
    }
    return 0;
}

// Reads one pixel entry from the table on top of the stack into an
// AARRGGBB value, for the "bit" pixel format:
//   0 or false          -> off (fully transparent)
//   1 or true           -> on, in `defaultOn`
//   {1}                 -> on, in `defaultOn`
//   {1, {r,g,b}}        -> on, in that color (alpha 255)
//   {1, {r,g,b,a}}      -> on, in that color with that alpha
//   {0, ...}            -> off, whatever color follows
// Anything unrecognised is treated as off, so a malformed entry can never
// crash or write outside the image.
static uint32_t ReadBitPixel(lua_State* L, int idx, uint32_t defaultOn) {
    int t = lua_type(L, idx);
    if (t == LUA_TBOOLEAN) return lua_toboolean(L, idx) ? defaultOn : 0x00000000u;
    if (t == LUA_TNUMBER)  return lua_tonumber(L, idx) != 0.0 ? defaultOn : 0x00000000u; // any non-zero number is "on" (1.5 and 0.5 included, not truncated to 1/0)
    if (t != LUA_TTABLE)   return 0x00000000u;

    lua_rawgeti(L, idx, 1);
    bool on = false;
    if (lua_type(L, -1) == LUA_TBOOLEAN) on = lua_toboolean(L, -1) != 0;
    else if (lua_type(L, -1) == LUA_TNUMBER) on = lua_tonumber(L, -1) != 0.0;
    lua_pop(L, 1);
    if (!on) return 0x00000000u;

    lua_rawgeti(L, idx, 2);
    uint32_t color = defaultOn;
    if (lua_type(L, -1) == LUA_TTABLE) {
        int ci = lua_gettop(L);
        auto chan = [&](int k, int fallback) {
            lua_rawgeti(L, ci, k);
            int v = lua_isnumber(L, -1) ? (int)lua_tointeger(L, -1) : fallback;
            lua_pop(L, 1);
            return (uint32_t)(v < 0 ? 0 : (v > 255 ? 255 : v));
        };
        uint32_t r = chan(1, 255), g = chan(2, 255), b = chan(3, 255), a = chan(4, 255);
        color = (a << 24) | (r << 16) | (g << 8) | b;
    }
    lua_pop(L, 1);
    return color;
}

// create_image(width, height, pixels?, format?, onColor?) -> imageId
//   format "argb" (default): pixels are raw 0xAARRGGBB integers, exactly as before.
//   format "bit": each entry is 0/1 (or false/true) to switch a pixel off/on,
//                 or {1, {r,g,b[,a]}} to switch it on in a specific color.
//                 `onColor` (optional AARRGGBB, default opaque white) is what a
//                 bare 1 turns into.
static int image_create(lua_State* L) {
    int width = static_cast<int>(luaL_checkinteger(L, 1));
    int height = static_cast<int>(luaL_checkinteger(L, 2));
    // Reject sizes that would overflow or exhaust memory instead of
    // letting a bad call take the process down.
    const long long kMaxPixels = 1LL << 28; // 268M px (1 GiB of AARRGGBB)
    if (width <= 0 || height <= 0 || (long long)width * (long long)height > kMaxPixels) {
        lua_pushnil(L);
        lua_pushstring(L, "create_image: invalid or too-large size");
        return 2;
    }
    const size_t total = (size_t)width * (size_t)height;

    bool bitFormat = false;
    if (lua_isstring(L, 4) && !lua_isnumber(L, 4)) {
        const char* f = lua_tostring(L, 4);
        if (EqualsIgnoreCase(f, "bit") || EqualsIgnoreCase(f, "bits")) bitFormat = true;
    }
    uint32_t onColor = lua_isnumber(L, 5) ? static_cast<uint32_t>(lua_tointeger(L, 5)) : 0xFFFFFFFFu;

    Graphics::ImageBuffer img;
    img.width = width;
    img.height = height;
    img.pixels.assign(total, 0x00000000u);

    if (lua_istable(L, 3)) {
        size_t len = lua_rawlen(L, 3);
        size_t count = (std::min)(total, len);
        for (size_t i = 1; i <= count; ++i) {
            lua_rawgeti(L, 3, (lua_Integer)i);
            if (!bitFormat) {
                // A pixel must be a number. A string ("#FF0000"), a nil hole or a boolean used to become 0 =
                // fully transparent with no warning, which is how textures ended up silently invisible.
                if (!lua_isnumber(L, -1)) {
                    const std::string why = "create_image: pixel " + std::to_string(i) + " is a " + luaL_typename(L, -1) +
                        ", not a number (pixels are AARRGGBB integers such as 0xFFFF0000)";
                    lua_pop(L, 1);
                    lua_pushnil(L); lua_pushstring(L, why.c_str());
                    return 2;
                }
                img.pixels[i - 1] = static_cast<uint32_t>(lua_tointeger(L, -1));
            } else img.pixels[i - 1] = ReadBitPixel(L, lua_gettop(L), onColor);
            lua_pop(L, 1);
        }
        if (!bitFormat) Graphics::PromoteAlphaLessPixels(img.pixels);
    } else if (!lua_isnoneornil(L, 3)) {
        lua_pushnil(L); lua_pushstring(L, (std::string("create_image: the pixels argument must be a table, got ") + luaL_typename(L, 3)).c_str());
        return 2;
    }

    int imgId = g_images.Add(std::move(img));
    lua_pushinteger(L, imgId);
    return 1;
}

// set_pixel(imageId, x, y, value, onColor?) -> boolean
// Same value forms as the "bit" format: 0/1, true/false, {1,{r,g,b[,a]}}.
// 0-based x,y. Returns false for an unknown image or out-of-range pixel.
static int image_set_pixel(lua_State* L) {
    int imgId = static_cast<int>(luaL_checkinteger(L, 1));
    int x = static_cast<int>(luaL_checkinteger(L, 2));
    int y = static_cast<int>(luaL_checkinteger(L, 3));
    uint32_t onColor = lua_isnumber(L, 5) ? static_cast<uint32_t>(lua_tointeger(L, 5)) : 0xFFFFFFFFu;
    uint32_t px = ReadBitPixel(L, 4, onColor);

    const Graphics::ImageBuffer* cur = g_images.Peek(imgId);
    if (!cur || x < 0 || y < 0 || x >= cur->width || y >= cur->height) {
        lua_pushboolean(L, 0);
        return 1;
    }
    // Edits the live buffer when nothing else is looking at it (one write, not a copy of the whole image); copies first
    // only if a draw in flight holds a snapshot, so that draw keeps a consistent picture.
    Graphics::ImageBuffer* img = g_images.BeginEdit(imgId);
    img->pixels[(size_t)y * (size_t)img->width + (size_t)x] = px;
    lua_pushboolean(L, 1);
    return 1;
}

// fill_pixels(imageId, x, y, w, h, pixels, format?, onColor?) -> boolean
// Writes a w*h block of pixel entries (row-major) at (x,y) in ONE copy,
// so changing many pixels costs one buffer copy instead of one per pixel.
static int image_fill_pixels(lua_State* L) {
    int imgId = static_cast<int>(luaL_checkinteger(L, 1));
    int x0 = static_cast<int>(luaL_checkinteger(L, 2));
    int y0 = static_cast<int>(luaL_checkinteger(L, 3));
    int w  = static_cast<int>(luaL_checkinteger(L, 4));
    int h  = static_cast<int>(luaL_checkinteger(L, 5));
    luaL_checktype(L, 6, LUA_TTABLE);
    bool bitFormat = true;
    if (lua_isstring(L, 7) && !lua_isnumber(L, 7)) {
        bitFormat = !EqualsIgnoreCase(lua_tostring(L, 7), "argb");
    }
    uint32_t onColor = lua_isnumber(L, 8) ? static_cast<uint32_t>(lua_tointeger(L, 8)) : 0xFFFFFFFFu;

    const Graphics::ImageBuffer* cur = g_images.Peek(imgId);
    if (!cur || w <= 0 || h <= 0) { lua_pushboolean(L, 0); return 1; }

    size_t len = lua_rawlen(L, 6);
    // Only the values being written are considered for alpha promotion (see
    // PromoteAlphaLessPixels): pixels outside this rectangle are not touched.
    std::vector<uint32_t> written;
    std::vector<size_t> writtenAt;
    for (int j = 0; j < h; ++j) {
        int py = y0 + j;
        if (py < 0 || py >= cur->height) continue;
        for (int i = 0; i < w; ++i) {
            int px = x0 + i;
            if (px < 0 || px >= cur->width) continue;
            size_t srcIdx = (size_t)j * (size_t)w + (size_t)i + 1;
            if (srcIdx > len) continue;
            lua_rawgeti(L, 6, (lua_Integer)srcIdx);
            uint32_t v = bitFormat ? ReadBitPixel(L, lua_gettop(L), onColor)
                                   : static_cast<uint32_t>(lua_tointeger(L, -1));
            lua_pop(L, 1);
            written.push_back(v);
            writtenAt.push_back((size_t)py * (size_t)cur->width + (size_t)px);
        }
    }
    if (!bitFormat) Graphics::PromoteAlphaLessPixels(written);
    Graphics::ImageBuffer* img = g_images.BeginEdit(imgId);
    for (size_t k = 0; k < written.size(); ++k) img->pixels[writtenAt[k]] = written[k];
    lua_pushboolean(L, 1);
    return 1;
}

// Frees an image's pixels now. Safe on unknown/already-destroyed ids.
// Any texture binding that still names this id resolves to "no texture"
// (flat face color) on the next draw -- it never dangles.
// load_image(path [, options]) -> imageId, width, height | nil, reason
// Decodes a PNG file (any colour type and bit depth, interlaced or not, with transparency) into a texture-ready
// image. The file is untrusted: sizes are capped (16384 px an edge) and a damaged file returns a reason instead of
// crashing. options: { flip = true } flips it vertically, for sources whose rows run bottom to top.
static int image_load(lua_State* L) {
    const char* path = luaL_checkstring(L, 1);
    bool flip = false;
    if (lua_istable(L, 2)) { lua_getfield(L, 2, "flip"); flip = lua_toboolean(L, -1) != 0; lua_pop(L, 1); }
    std::vector<uint8_t> bytes; std::string err;
    if (!ReadWholeFile(path, bytes, 256u * 1024u * 1024u, err)) { lua_pushnil(L); lua_pushstring(L, ("load_image: " + err).c_str()); return 2; }
    if (!IconDecode::IsPng(bytes.data(), bytes.size())) {
        lua_pushnil(L); lua_pushstring(L, "load_image: only PNG files are supported (this file is not a PNG)");
        return 2;
    }
    IconDecode::Rgba rgba;
    // Called with four arguments so this compiles against any version of icon_decode.hpp. The size limit is
    // whatever that header's DecodePng allows (2048 px per side in older copies, larger in the delivered one).
    if (!IconDecode::DecodePng(bytes.data(), bytes.size(), rgba, err)) {
        lua_pushnil(L);
        lua_pushstring(L, ("load_image: " + err + " (if the image is larger than 2048 px, update inline_headers/graphics/icon_decode.hpp)").c_str());
        return 2;
    }
    if ((long long)rgba.width * rgba.height > (1LL << 28)) { lua_pushnil(L); lua_pushstring(L, "load_image: the image is too large"); return 2; }
    Graphics::ImageBuffer img; img.width = rgba.width; img.height = rgba.height;
    img.pixels.resize((size_t)rgba.width * (size_t)rgba.height);
    for (int y = 0; y < rgba.height; ++y) {
        const int srcY = flip ? rgba.height - 1 - y : y;
        for (int x = 0; x < rgba.width; ++x) {
            const uint8_t* p = &rgba.pixels[((size_t)srcY * rgba.width + x) * 4];
            img.pixels[(size_t)y * rgba.width + x] = ((uint32_t)p[3] << 24) | ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | (uint32_t)p[2];
        }
    }
    const int w = img.width, h = img.height;
    const int id = g_images.Add(std::move(img));
    lua_pushinteger(L, id); lua_pushinteger(L, w); lua_pushinteger(L, h);
    return 3;
}

// =========================================================================
// IMAGE EDITING: copy / resize / rotate / crop / flip / read back
// =========================================================================
// Each of these makes a NEW image and leaves the source alone, unless `into = id` is given, in which case that image is
// REPLACED in place (same id, no new slot), which is what you want when an image is rebuilt every frame. All of them blend
// in premultiplied alpha, so a colour hidden under transparent pixels never leaks into an edge (see image_ops.hpp).

static ImageOps::Image ToOps(const Graphics::ImageBuffer& b) { ImageOps::Image o; o.width = b.width; o.height = b.height; o.pixels = b.pixels; return o; }

// Stores a result as a new image, or over `into`. Pushes id, width, height; or nil, reason.
static int PushImageResult(lua_State* L, ImageOps::Image&& result, int into, const char* fn) {
    Graphics::ImageBuffer buf; buf.width = result.width; buf.height = result.height; buf.pixels = std::move(result.pixels);
    const int w = buf.width, h = buf.height;
    int id;
    if (into > 0) {
        if (!g_images.Replace(into, std::move(buf))) { lua_pushnil(L); lua_pushstring(L, (std::string(fn) + ": image " + std::to_string(into) + " (the 'into' target) does not exist").c_str()); return 2; }
        id = into;
    } else id = g_images.Add(std::move(buf));
    lua_pushinteger(L, id); lua_pushinteger(L, w); lua_pushinteger(L, h);
    return 3;
}
static int ImgFail(lua_State* L, const std::string& why) { lua_pushnil(L); lua_pushstring(L, why.c_str()); return 2; }

// Reads the options table at `idx` (optional). Recognised: filter, into, expand.
struct ImgOpts { ImageOps::Filter filter = ImageOps::Filter::Area; bool filterGiven = false; int into = 0; bool expand = true; };
static bool ReadImgOpts(lua_State* L, int idx, ImgOpts& o, std::string& err, const char* fn) {
    if (lua_isnoneornil(L, idx)) return true;
    if (!lua_istable(L, idx)) { err = std::string(fn) + ": the options argument must be a table, got " + luaL_typename(L, idx); return false; }
    lua_getfield(L, idx, "filter");
    if (!lua_isnil(L, -1)) {
        if (!lua_isstring(L, -1) || lua_isnumber(L, -1)) { lua_pop(L, 1); err = std::string(fn) + ": filter must be 'nearest', 'bilinear' or 'area'"; return false; }
        const char* f = lua_tostring(L, -1);
        if (EqualsIgnoreCase(f, "nearest") || EqualsIgnoreCase(f, "point")) o.filter = ImageOps::Filter::Nearest;
        else if (EqualsIgnoreCase(f, "bilinear") || EqualsIgnoreCase(f, "linear")) o.filter = ImageOps::Filter::Bilinear;
        else if (EqualsIgnoreCase(f, "area") || EqualsIgnoreCase(f, "box") || EqualsIgnoreCase(f, "smooth")) o.filter = ImageOps::Filter::Area;
        else { std::string bad = f; lua_pop(L, 1); err = std::string(fn) + ": unknown filter '" + bad + "' (use 'nearest', 'bilinear' or 'area')"; return false; }
        o.filterGiven = true;
    }
    lua_pop(L, 1);
    lua_getfield(L, idx, "into"); if (!lua_isnil(L, -1)) { if (!lua_isnumber(L, -1)) { lua_pop(L, 1); err = std::string(fn) + ": into must be an image id"; return false; } o.into = static_cast<int>(lua_tointeger(L, -1)); } lua_pop(L, 1);
    lua_getfield(L, idx, "expand"); if (!lua_isnil(L, -1)) o.expand = lua_toboolean(L, -1) != 0; lua_pop(L, 1);
    return true;
}
static std::shared_ptr<const Graphics::ImageBuffer> NeedImage(lua_State* L, int idx, const char* fn, std::string& err) {
    if (!lua_isnumber(L, idx)) { err = std::string(fn) + ": argument " + std::to_string(idx) + " must be an image id, got " + luaL_typename(L, idx) + " (did the image fail to load?)"; return nullptr; }
    const int id = static_cast<int>(lua_tointeger(L, idx));
    auto img = g_images.Acquire(id);
    if (!img) err = std::string(fn) + ": image " + std::to_string(id) + " does not exist (destroyed or never created)";
    return img;
}

// copy_image(id [, {into}]) -> newId, w, h
static int image_copy(lua_State* L) {
    std::string err; auto src = NeedImage(L, 1, "copy_image", err); if (!src) return ImgFail(L, err);
    ImgOpts o; if (!ReadImgOpts(L, 2, o, err, "copy_image")) return ImgFail(L, err);
    return PushImageResult(L, ToOps(*src), o.into, "copy_image");
}
// resize_image(id, newWidth, newHeight [, {filter = 'area'|'bilinear'|'nearest', into = id}]) -> id, w, h
// Default filter: 'area' when shrinking (no aliasing) and 'bilinear' when enlarging.
static int image_resize(lua_State* L) {
    std::string err; auto src = NeedImage(L, 1, "resize_image", err); if (!src) return ImgFail(L, err);
    if (!lua_isnumber(L, 2) || !lua_isnumber(L, 3)) return ImgFail(L, "resize_image: width and height must be numbers");
    const lua_Number fw = lua_tonumber(L, 2), fh = lua_tonumber(L, 3);
    if (!(fw >= 1) || !(fh >= 1) || fw > 65536 || fh > 65536 || (long long)fw * (long long)fh > (1LL << 28))
        return ImgFail(L, "resize_image: invalid or too-large size " + std::to_string((long long)fw) + " x " + std::to_string((long long)fh));
    ImgOpts o; if (!ReadImgOpts(L, 4, o, err, "resize_image")) return ImgFail(L, err);
    const int dw = (int)std::lround(fw), dh = (int)std::lround(fh);
    ImageOps::Filter f = o.filter;
    if (!o.filterGiven) f = (dw > src->width || dh > src->height) ? ImageOps::Filter::Bilinear : ImageOps::Filter::Area;
    ImageOps::Image out;
    if (!ImageOps::Resize(ToOps(*src), dw, dh, f, out)) return ImgFail(L, "resize_image: could not resize");
    return PushImageResult(L, std::move(out), o.into, "resize_image");
}
// rotate_image(id, radians [, {expand = true, filter = 'bilinear'|'nearest', into = id}]) -> id, w, h
// Positive angles turn clockwise on screen. expand = true (default) makes the result large enough to hold the whole
// rotated picture; false keeps the size and clips the corners. Quarter turns are exact (no softening).
static int image_rotate(lua_State* L) {
    std::string err; auto src = NeedImage(L, 1, "rotate_image", err); if (!src) return ImgFail(L, err);
    if (!lua_isnumber(L, 2)) return ImgFail(L, "rotate_image: the angle must be a number of radians");
    const float angle = static_cast<float>(lua_tonumber(L, 2));
    if (!std::isfinite(angle)) return ImgFail(L, "rotate_image: the angle must be a finite number");
    ImgOpts o; o.filter = ImageOps::Filter::Bilinear; if (!ReadImgOpts(L, 3, o, err, "rotate_image")) return ImgFail(L, err);
    if (o.filter == ImageOps::Filter::Area) o.filter = ImageOps::Filter::Bilinear;     // area only means something when shrinking
    ImageOps::Image out;
    if (!ImageOps::Rotate(ToOps(*src), angle, o.expand, o.filter, out)) return ImgFail(L, "rotate_image: could not rotate (result too large)");
    return PushImageResult(L, std::move(out), o.into, "rotate_image");
}
// crop_image(id, x, y, w, h [, {into}]) -> id, w, h   (area outside the source becomes transparent)
static int image_crop(lua_State* L) {
    std::string err; auto src = NeedImage(L, 1, "crop_image", err); if (!src) return ImgFail(L, err);
    for (int i = 2; i <= 5; ++i) if (!lua_isnumber(L, i)) return ImgFail(L, "crop_image: x, y, width and height must be numbers");
    const int x = (int)lua_tointeger(L, 2), y = (int)lua_tointeger(L, 3), w = (int)lua_tointeger(L, 4), h = (int)lua_tointeger(L, 5);
    ImgOpts o; if (!ReadImgOpts(L, 6, o, err, "crop_image")) return ImgFail(L, err);
    ImageOps::Image out;
    if (!ImageOps::Crop(ToOps(*src), x, y, w, h, out)) return ImgFail(L, "crop_image: invalid crop size " + std::to_string(w) + " x " + std::to_string(h));
    return PushImageResult(L, std::move(out), o.into, "crop_image");
}
// flip_image(id, horizontal, vertical [, {into}]) -> id, w, h
static int image_flip(lua_State* L) {
    std::string err; auto src = NeedImage(L, 1, "flip_image", err); if (!src) return ImgFail(L, err);
    ImgOpts o; if (!ReadImgOpts(L, 4, o, err, "flip_image")) return ImgFail(L, err);
    ImageOps::Image out; ImageOps::Flip(ToOps(*src), lua_toboolean(L, 2) != 0, lua_toboolean(L, 3) != 0, out);
    return PushImageResult(L, std::move(out), o.into, "flip_image");
}
// get_pixels(id [, x, y, w, h]) -> { [1] = 0xAARRGGBB, ... }, w, h | nil, reason     (row-major, top row first)
// The whole image if no rectangle is given. This is what lets a script read an image back, change it and write it with fill_pixels.
static int image_get_pixels(lua_State* L) {
    std::string err; auto src = NeedImage(L, 1, "get_pixels", err); if (!src) return ImgFail(L, err);
    int x0 = 0, y0 = 0, w = src->width, h = src->height;
    if (!lua_isnoneornil(L, 2)) {
        for (int i = 2; i <= 5; ++i) if (!lua_isnumber(L, i)) return ImgFail(L, "get_pixels: x, y, width and height must all be numbers");
        x0 = (int)lua_tointeger(L, 2); y0 = (int)lua_tointeger(L, 3); w = (int)lua_tointeger(L, 4); h = (int)lua_tointeger(L, 5);
    }
    if (w <= 0 || h <= 0 || (long long)w * h > (1LL << 24)) return ImgFail(L, "get_pixels: invalid or too-large rectangle (at most 16,777,216 pixels per call)");
    lua_createtable(L, w * h, 0);
    for (int j = 0; j < h; ++j) for (int i = 0; i < w; ++i) {
        const int sx = x0 + i, sy = y0 + j;
        const uint32_t v = (sx >= 0 && sy >= 0 && sx < src->width && sy < src->height) ? src->pixels[(size_t)sy * src->width + sx] : 0u;
        lua_pushinteger(L, (lua_Integer)v); lua_rawseti(L, -2, (lua_Integer)j * w + i + 1);
    }
    lua_pushinteger(L, w); lua_pushinteger(L, h);
    return 3;
}

// image_info(imageId) -> width, height, version | nil, reason     (lets a script check an id is still alive)
// `version` changes every time the image's pixels change (set_pixel, fill_pixels, resize into it, ...) and is never reused,
// so a script that keeps something built from the image (a rotated copy, a thumbnail) can tell exactly when it is stale.
static int image_info(lua_State* L) {
    const int id = static_cast<int>(luaL_checkinteger(L, 1));
    auto img = g_images.Acquire(id);
    if (!img) { lua_pushnil(L); lua_pushstring(L, ("image_info: image " + std::to_string(id) + " does not exist (destroyed or never created)").c_str()); return 2; }
    lua_pushinteger(L, img->width); lua_pushinteger(L, img->height); lua_pushinteger(L, (lua_Integer)g_images.Version(id));
    return 3;
}

static int image_destroy(lua_State* L) {
    int imgId = static_cast<int>(luaL_checkinteger(L, 1));
    BackendForgetImage(imgId); // give back video memory now, not at window close
    lua_pushboolean(L, g_images.Destroy(imgId) ? 1 : 0);
    return 1;
}

// Debug/leak-audit helper: how many images exist and how many bytes of
// pixel storage they hold. Lets a script (or test) prove destroy works.
static int image_stats(lua_State* L) {
    lua_pushinteger(L, static_cast<lua_Integer>(g_images.Count()));
    lua_pushinteger(L, static_cast<lua_Integer>(g_images.BytesHeld()));
    return 2;
}

static int window_draw_image(lua_State* L) {
    int winId = static_cast<int>(luaL_checkinteger(L, 1));
    int imgId = static_cast<int>(luaL_checkinteger(L, 2));
    int dx = static_cast<int>(luaL_checkinteger(L, 3));
    int dy = static_cast<int>(luaL_checkinteger(L, 4));

    auto itWin = g_windows.find(winId);
    auto imgSnap = g_images.Acquire(imgId);
    if (itWin != g_windows.end() && imgSnap) {
        Graphics::DrawImage(itWin->second->canvasBuffer.data(), itWin->second->width, itWin->second->height, *imgSnap, dx, dy);
    }
    return 0;
}

// =========================================================================
// 3D OBJECT MESH RENDERER: CUBE (fixed geometry, kept for convenience/perf)
// =========================================================================
static int window_draw_cube(lua_State* L) {
    int winId = static_cast<int>(luaL_checkinteger(L, 1));
    float posX = static_cast<float>(luaL_optnumber(L, 2, 0.0));
    float posY = static_cast<float>(luaL_optnumber(L, 3, 0.0));
    float posZ = static_cast<float>(luaL_optnumber(L, 4, 3.0));

    float rotX = static_cast<float>(luaL_optnumber(L, 5, 0.0));
    float rotY = static_cast<float>(luaL_optnumber(L, 6, 0.0));
    float rotZ = static_cast<float>(luaL_optnumber(L, 7, 0.0));

    float scaleX = static_cast<float>(luaL_optnumber(L, 8, 1.0));
    float scaleY = static_cast<float>(luaL_optnumber(L, 9, 1.0));
    float scaleZ = static_cast<float>(luaL_optnumber(L, 10, 1.0));

    uint8_t r = static_cast<uint8_t>(luaL_optinteger(L, 11, 0));
    uint8_t g = static_cast<uint8_t>(luaL_optinteger(L, 12, 255));
    uint8_t b = static_cast<uint8_t>(luaL_optinteger(L, 13, 0));

    // Arg 14: fill mode. Backward compatible with the old boolean
    // "wireframe" flag -- true now maps to CubeFillMode::Wireframe.
    CubeFillMode fillMode = ParseFillMode(L, 14);

    // Arg 15 (optional): texture set id. nil/absent/unknown/empty = the
    // original flat-color path, unchanged. Face slots follow the cube's own
    // face order below: 1=Front 2=Back 3=Top 4=Bottom 5=Right 6=Left.
    const Graphics::TextureSet* texSet = ReadTextureSetArg(L, 15);

    uint32_t col = (0xFF << 24) | (r << 16) | (g << 8) | b;

    auto it = g_windows.find(winId);
    if (it == g_windows.end()) return 0;
    NativeWindow* win = it->second;

    // Resolve the active camera for this window, falling back to a
    // default camera at the origin (matches the old hardcoded behavior:
    // no view transform, 90 degree FOV, 0.1/100 clip planes).
    Graphics::Camera defaultCam{};
    Graphics::Camera* cam = &defaultCam;
    if (win->activeCameraId != -1) {
        auto camIt = g_cameras.find(win->activeCameraId);
        if (camIt != g_cameras.end()) cam = &camIt->second;
    }

    // Resolve the active light, if any. Unbound = no shading, faces stay
    // at their flat input color (identical to pre-lighting behavior).
    Graphics::Light* light = nullptr;
    if (win->activeLightId != -1) {
        auto lightIt = g_lights.find(win->activeLightId);
        if (lightIt != g_lights.end()) light = &lightIt->second;
    }

    Graphics::Vec3 rawVertices[8] = {
        {-0.5f, -0.5f, -0.5f}, { 0.5f, -0.5f, -0.5f}, { 0.5f,  0.5f, -0.5f}, {-0.5f,  0.5f, -0.5f},
        {-0.5f, -0.5f,  0.5f}, { 0.5f, -0.5f,  0.5f}, { 0.5f,  0.5f,  0.5f}, {-0.5f,  0.5f,  0.5f}
    };

    int faces[6][4] = {
        {4, 5, 6, 7}, // Front
        {1, 0, 3, 2}, // Back
        {7, 6, 2, 3}, // Top
        {0, 1, 5, 4}, // Bottom
        {5, 1, 2, 6}, // Right
        {0, 4, 7, 3}  // Left
    };

    // rotZ was being read from the Lua call and then silently dropped --
    // no matRotZ existed and it was never applied below, so a cube's roll
    // (Z rotation) was invisible no matter what drove it (SetRotation,
    // physics, anything). Added here, applied FIRST in the chain (Z, then
    // Y, then X) to match draw_mesh's existing order exactly -- this same
    // Z-Y-X order is also what Physics::RotateLocalToWorld now assumes,
    // so a physics body's simulated orientation always agrees with what
    // actually gets rendered.
    Graphics::Matrix4x4 matRotX = Graphics::Matrix4x4::RotationX(rotX);
    Graphics::Matrix4x4 matRotY = Graphics::Matrix4x4::RotationY(rotY);
    Graphics::Matrix4x4 matRotZ = Graphics::Matrix4x4::RotationZ(rotZ);
    Graphics::Matrix4x4 matTrans = Graphics::Matrix4x4::Translation(posX, posY, posZ);
    Graphics::Matrix4x4 matProj = Graphics::Matrix4x4::Perspective(cam->fov, (float)win->width / (float)win->height, cam->nearPlane, cam->farPlane);
    if (win->backend) win->backend->SetDepthRange(cam->nearPlane, cam->farPlane);

    Graphics::Vec3 viewPos[8];

    for (int i = 0; i < 8; ++i) {
        Graphics::Vec3 scaled = { rawVertices[i].x * scaleX, rawVertices[i].y * scaleY, rawVertices[i].z * scaleZ };
        Graphics::Vec4 rZ = matRotZ.MultiplyVector(scaled);
        Graphics::Vec3 rZ3 = {rZ.x, rZ.y, rZ.z};
        Graphics::Vec4 rY = matRotY.MultiplyVector(rZ3);
        Graphics::Vec3 rY3 = {rY.x, rY.y, rY.z};
        Graphics::Vec4 rX = matRotX.MultiplyVector(rY3);
        Graphics::Vec3 rX3 = {rX.x, rX.y, rX.z};
        Graphics::Vec4 world = matTrans.MultiplyVector(rX3);
        Graphics::Vec3 worldPos = {world.x, world.y, world.z};

        // Run the model-space vertex through the active camera's view
        // transform before projecting, so CreateCamera/SetPosition/
        // SetRotation actually move the viewport.
        viewPos[i] = Graphics::WorldToView(worldPos, *cam);
        // Projection happens AFTER near-plane clipping (see DrawFaceClipped),
        // never here: projecting a vertex behind the camera is what mirrored
        // geometry across the screen.
    }

    switch (fillMode) {
        case CubeFillMode::Wireframe: {
            int edges[12][2] = {
                {0,1},{1,2},{2,3},{3,0},
                {4,5},{5,6},{6,7},{7,4},
                {0,4},{1,5},{2,6},{3,7}
            };
            for (int i = 0; i < 12; ++i) {
                DrawLineClipped(win, *cam, matProj, viewPos[edges[i][0]], viewPos[edges[i][1]], col);
            }
            break;
        }
        case CubeFillMode::Point: {
            for (int i = 0; i < 8; ++i) {
                DrawPointClipped(win, *cam, matProj, viewPos[i], col);
            }
            break;
        }
        case CubeFillMode::Solid:
        default: {
            struct QuadFace {
                int indices[4];
                float avgZ;
                Graphics::Vec3 normal;
                bool visible;
                int slot; // 1-based position in the cube's face list; survives the depth sort below
            };

            QuadFace facesInfo[6];
            for (int i = 0; i < 6; ++i) {
                facesInfo[i].indices[0] = faces[i][0];
                facesInfo[i].indices[1] = faces[i][1];
                facesInfo[i].indices[2] = faces[i][2];
                facesInfo[i].indices[3] = faces[i][3];
                facesInfo[i].slot = i + 1;

                int i0 = facesInfo[i].indices[0];
                int i1 = facesInfo[i].indices[1];
                int i2 = facesInfo[i].indices[2];

                Graphics::Vec3 e1 = Graphics::Subtract(viewPos[i1], viewPos[i0]);
                Graphics::Vec3 e2 = Graphics::Subtract(viewPos[i2], viewPos[i0]);
                facesInfo[i].normal = Graphics::Cross(e1, e2);

                // Backface cull: for a convex solid like this cube, a face
                // whose outward normal points away from the camera (positive
                // dot with the camera-to-face vector; camera sits at the
                // view-space origin) is always fully hidden behind the near
                // faces. Skipping it isn't just a perf win here -- it's the
                // fix for the "notched"/discolored patches you'd otherwise
                // get with a light bound: centroid-based painter's sorting
                // can occasionally still place a hidden backface on top of a
                // visible one, and once backfaces and front faces can have
                // very different shades (instead of all being one flat
                // color), that latent mis-sort became visible as a mismatched
                // patch. Culling removes the hidden geometry outright instead
                // of relying on sort order to hide it.
                facesInfo[i].visible = Graphics::Dot(facesInfo[i].normal, viewPos[i0]) < 0.0f;

                float sumZ = 0;
                for (int k = 0; k < 4; ++k) {
                    sumZ += viewPos[faces[i][k]].z;
                }
                facesInfo[i].avgZ = sumZ / 4.0f;
            }

            std::sort(std::begin(facesInfo), std::end(facesInfo), [](const QuadFace& a, const QuadFace& b) {
                return a.avgZ > b.avgZ;
            });

            for (int i = 0; i < 6; ++i) {
                if (!facesInfo[i].visible) continue;

                int i0 = facesInfo[i].indices[0];
                int i1 = facesInfo[i].indices[1];
                int i2 = facesInfo[i].indices[2];
                int i3 = facesInfo[i].indices[3];

                uint32_t faceCol = col;
                float shadeF = 1.0f;
                if (light) {
                    shadeF = Graphics::ComputeFaceShade(facesInfo[i].normal, *light);
                    faceCol = Graphics::ShadeColor(col, shadeF);
                }

                // One routine for flat and textured faces: clips the quad
                // against the near plane, then projects and fills what is
                // left. Corner order is the face's own winding, so UVs map
                // consistently.
                FaceTexture ft = ResolveFaceTexture(texSet, facesInfo[i].slot);
                const std::vector<Graphics::Vec3> quad = { viewPos[i0], viewPos[i1], viewPos[i2], viewPos[i3] };
                DrawFaceClipped(win, *cam, matProj, quad, nullptr, faceCol, shadeF, ft);
            }
            break;
        }
    }
    return 0;
}

// =========================================================================
// 3D OBJECT MESH RENDERER: GENERIC MESH (custom vertices + faces)
// =========================================================================
// The 3D equivalent of draw_polygon: instead of a fixed cube shape, you
// supply your own vertex list and face list (each face a list of vertex
// indices), and it runs through the exact same camera/projection/lighting
// pipeline as draw_cube. Good for pyramids, custom props, procedural
// shapes, etc.
static int window_draw_mesh(lua_State* L) {
    int winId = static_cast<int>(luaL_checkinteger(L, 1));

    std::vector<Graphics::Vec3> localVerts;
    std::vector<std::vector<int>> faceList;
    if (!ReadVec3Array(L, 2, localVerts) || !ReadFaceArray(L, 3, faceList)) return 0;
    if (localVerts.empty() || faceList.empty()) return 0;

    float posX = static_cast<float>(luaL_optnumber(L, 4, 0.0));
    float posY = static_cast<float>(luaL_optnumber(L, 5, 0.0));
    float posZ = static_cast<float>(luaL_optnumber(L, 6, 3.0));

    float rotX = static_cast<float>(luaL_optnumber(L, 7, 0.0));
    float rotY = static_cast<float>(luaL_optnumber(L, 8, 0.0));
    float rotZ = static_cast<float>(luaL_optnumber(L, 9, 0.0));

    float scaleX = static_cast<float>(luaL_optnumber(L, 10, 1.0));
    float scaleY = static_cast<float>(luaL_optnumber(L, 11, 1.0));
    float scaleZ = static_cast<float>(luaL_optnumber(L, 12, 1.0));

    uint8_t r = static_cast<uint8_t>(luaL_optinteger(L, 13, 255));
    uint8_t g = static_cast<uint8_t>(luaL_optinteger(L, 14, 255));
    uint8_t b = static_cast<uint8_t>(luaL_optinteger(L, 15, 255));

    CubeFillMode fillMode = ParseFillMode(L, 16);

    // Arg 17 (optional): texture set id. Face slot N = the Nth face in the
    // face list as passed in (1-based), regardless of how many faces get
    // culled or sorted away. Slot 0 in the set covers any face with no
    // explicit binding of its own.
    const Graphics::TextureSet* texSet = ReadTextureSetArg(L, 17);

    // Arg 18 (optional): per-face UVs, a table parallel to the face list:
    // uvs[faceIndex] = { {u,v}, {u,v}, ... } one pair per corner. Faces
    // without an entry get UVs generated from their own geometry.
    std::vector<std::vector<Graphics::UV>> meshUVs;
    if (lua_istable(L, 18)) {
        size_t nFaces = lua_rawlen(L, 18);
        meshUVs.resize(nFaces);
        for (size_t fi = 1; fi <= nFaces; ++fi) {
            lua_rawgeti(L, 18, (lua_Integer)fi);
            if (lua_istable(L, -1)) {
                size_t nc = lua_rawlen(L, -1);
                meshUVs[fi - 1].reserve(nc);
                for (size_t ci = 1; ci <= nc; ++ci) {
                    lua_rawgeti(L, -1, (lua_Integer)ci);
                    float uu = 0.0f, vv = 0.0f;
                    if (lua_istable(L, -1)) {
                        lua_rawgeti(L, -1, 1); uu = (float)lua_tonumber(L, -1); lua_pop(L, 1);
                        lua_rawgeti(L, -1, 2); vv = (float)lua_tonumber(L, -1); lua_pop(L, 1);
                    }
                    meshUVs[fi - 1].push_back({uu, vv});
                    lua_pop(L, 1);
                }
            }
            lua_pop(L, 1);
        }
    }

    uint32_t baseCol = (0xFF << 24) | (r << 16) | (g << 8) | b;

    auto it = g_windows.find(winId);
    if (it == g_windows.end()) return 0;
    NativeWindow* win = it->second;

    Graphics::Camera defaultCam{};
    Graphics::Camera* cam = &defaultCam;
    if (win->activeCameraId != -1) {
        auto camIt = g_cameras.find(win->activeCameraId);
        if (camIt != g_cameras.end()) cam = &camIt->second;
    }

    Graphics::Light* light = nullptr;
    if (win->activeLightId != -1) {
        auto lightIt = g_lights.find(win->activeLightId);
        if (lightIt != g_lights.end()) light = &lightIt->second;
    }

    Graphics::Matrix4x4 matRotX = Graphics::Matrix4x4::RotationX(rotX);
    Graphics::Matrix4x4 matRotY = Graphics::Matrix4x4::RotationY(rotY);
    Graphics::Matrix4x4 matRotZ = Graphics::Matrix4x4::RotationZ(rotZ);
    Graphics::Matrix4x4 matTrans = Graphics::Matrix4x4::Translation(posX, posY, posZ);
    Graphics::Matrix4x4 matProj = Graphics::Matrix4x4::Perspective(cam->fov, (float)win->width / (float)win->height, cam->nearPlane, cam->farPlane);
    if (win->backend) win->backend->SetDepthRange(cam->nearPlane, cam->farPlane);

    size_t vertCount = localVerts.size();
    std::vector<Graphics::Vec3> viewPos(vertCount);

    for (size_t i = 0; i < vertCount; ++i) {
        Graphics::Vec3 scaled = { localVerts[i].x * scaleX, localVerts[i].y * scaleY, localVerts[i].z * scaleZ };
        Graphics::Vec4 rZ = matRotZ.MultiplyVector(scaled);
        Graphics::Vec3 rZ3 = {rZ.x, rZ.y, rZ.z};
        Graphics::Vec4 rY = matRotY.MultiplyVector(rZ3);
        Graphics::Vec3 rY3 = {rY.x, rY.y, rY.z};
        Graphics::Vec4 rX = matRotX.MultiplyVector(rY3);
        Graphics::Vec3 rX3 = {rX.x, rX.y, rX.z};
        Graphics::Vec4 world = matTrans.MultiplyVector(rX3);
        Graphics::Vec3 worldPos = {world.x, world.y, world.z};

        viewPos[i] = Graphics::WorldToView(worldPos, *cam);
        // Projection happens AFTER near-plane clipping (see DrawFaceClipped),
        // never here: projecting a vertex behind the camera is what mirrored
        // geometry across the screen.
    }

    switch (fillMode) {
        case CubeFillMode::Wireframe: {
            for (auto& face : faceList) {
                size_t n = face.size();
                if (n < 2) continue;
                for (size_t i = 0; i < n; ++i) {
                    int a = face[i];
                    int bIdx = face[(i + 1) % n];
                    if (a < 0 || a >= (int)vertCount || bIdx < 0 || bIdx >= (int)vertCount) continue;
                    DrawLineClipped(win, *cam, matProj, viewPos[a], viewPos[bIdx], baseCol);
                }
            }
            break;
        }
        case CubeFillMode::Point: {
            for (size_t i = 0; i < vertCount; ++i) {
                DrawPointClipped(win, *cam, matProj, viewPos[i], baseCol);
            }
            break;
        }
        case CubeFillMode::Solid:
        default: {
            struct RenderFace {
                std::vector<int> indices;
                float avgZ;
                uint32_t color;
                float shade;  // raw 0..1 lighting factor, for the textured path
                int slot;     // 1-based index in the ORIGINAL face list
            };
            std::vector<RenderFace> renderFaces;
            renderFaces.reserve(faceList.size());

            for (size_t faceIdx = 0; faceIdx < faceList.size(); ++faceIdx) {
                auto& face = faceList[faceIdx];
                if (face.size() < 3) continue;

                bool validIdx = true;
                for (int idx : face) {
                    if (idx < 0 || idx >= (int)vertCount) { validIdx = false; break; }
                }
                if (!validIdx) continue;

                // One normal per face, from its first three vertices --
                // used for both backface culling and shading. Faces must be
                // wound consistently (CCW viewed from outside) for it to
                // point outward.
                Graphics::Vec3 e1 = Graphics::Subtract(viewPos[face[1]], viewPos[face[0]]);
                Graphics::Vec3 e2 = Graphics::Subtract(viewPos[face[2]], viewPos[face[0]]);
                Graphics::Vec3 normal = Graphics::Cross(e1, e2);

                // Same backface cull as draw_cube: skip faces pointing away
                // from the camera (camera sits at the view-space origin) so
                // hidden geometry never has a chance to get painter's-sorted
                // on top of visible faces. For a one-sided open surface
                // (e.g. a single flat quad), this means it's invisible from
                // behind -- that's expected, standard "solid faces have a
                // front" behavior, not a bug.
                bool faceVisible = Graphics::Dot(normal, viewPos[face[0]]) < 0.0f;
                if (!faceVisible) continue;

                float sumZ = 0.0f;
                for (int idx : face) sumZ += viewPos[idx].z;
                float avgZ = sumZ / (float)face.size();

                uint32_t faceCol = baseCol;
                float shadeF = 1.0f;
                if (light) {
                    shadeF = Graphics::ComputeFaceShade(normal, *light);
                    faceCol = Graphics::ShadeColor(baseCol, shadeF);
                }

                renderFaces.push_back({face, avgZ, faceCol, shadeF, (int)faceIdx + 1});
            }

            std::sort(renderFaces.begin(), renderFaces.end(), [](const RenderFace& a, const RenderFace& b) {
                return a.avgZ > b.avgZ;
            });

            for (auto& rf : renderFaces) {
                FaceTexture ft = ResolveFaceTexture(texSet, rf.slot);
                if (ft) {
                    const std::vector<Graphics::UV>* uvPtr = nullptr;
                    if ((size_t)rf.slot - 1 < meshUVs.size() && meshUVs[(size_t)rf.slot - 1].size() == rf.indices.size()) {
                        uvPtr = &meshUVs[(size_t)rf.slot - 1];
                    }
                    std::vector<Graphics::Vec3> fv; fv.reserve(rf.indices.size());
                    for (int ix : rf.indices) fv.push_back(viewPos[(size_t)ix]);
                    DrawFaceClipped(win, *cam, matProj, fv, uvPtr, rf.color, rf.shade, ft);
                    continue;
                }
                // Flat colour: clip against the near plane, then fan-fill.
                std::vector<Graphics::Vec3> fv; fv.reserve(rf.indices.size());
                for (int ix : rf.indices) fv.push_back(viewPos[(size_t)ix]);
                DrawFaceClipped(win, *cam, matProj, fv, nullptr, rf.color, rf.shade, FaceTexture{});
            }
            break;
        }
    }
    return 0;
}

static int window_swap_buffers(lua_State* L) {
    int winId = static_cast<int>(luaL_checkinteger(L, 1));
    auto it = g_windows.find(winId);
    if (it == g_windows.end()) return 0;
    NativeWindow* win = it->second;


    if (win->backend) {
        // 3D backend: it composites the 2D canvas over the scene and shows the frame (OpenGL swaps its own
        // buffers; software and Vulkan hand a finished frame to ShowPixels).
        const bool has2D = DrawBackendNS::CanvasHasContent(win->canvasBuffer.data(), win->canvasBuffer.size());
        win->backend->Present(win->canvasBuffer.data(), win->width, win->height, has2D);
        return 0;
    }
    ShowPixels(win, win->canvasBuffer.data(), win->width, win->height);
    return 0;
}

// =========================================================================
// WINDOW STATE QUERIES (focus / minimized / visible) + FOCUS REQUEST
// =========================================================================
// is_focused: true while this window is the one receiving keyboard input.
//   Win32: tracked from WM_SETFOCUS/WM_KILLFOCUS (seeded from GetFocus).
//   X11:   tracked from FocusIn/FocusOut -- only updates while
//          poll_events is being called, same as every other event.
//   macOS: asked live via -[NSWindow isKeyWindow].
static int window_is_focused(lua_State* L) {
    int winId = static_cast<int>(luaL_checkinteger(L, 1));
    auto it = g_windows.find(winId);
    if (it == g_windows.end()) { lua_pushboolean(L, 0); return 1; }
    NativeWindow* win = it->second;
    bool focused = win->hasFocus;
#if defined(_WIN32) || defined(_WIN64)
    focused = (GetForegroundWindow() == win->platform.hwnd) || (GetFocus() == win->platform.hwnd);
#elif defined(__APPLE__)
    focused = msgSend<bool>(win->platform.window, sel_registerName("isKeyWindow"));
#endif
    lua_pushboolean(L, focused ? 1 : 0);
    return 1;
}

static int window_is_minimized(lua_State* L) {
    int winId = static_cast<int>(luaL_checkinteger(L, 1));
    auto it = g_windows.find(winId);
    if (it == g_windows.end()) { lua_pushboolean(L, 0); return 1; }
    NativeWindow* win = it->second;
    bool minimized = false;
#if defined(_WIN32) || defined(_WIN64)
    minimized = IsIconic(win->platform.hwnd) != 0;
#elif defined(__APPLE__)
    minimized = msgSend<bool>(win->platform.window, sel_registerName("isMiniaturized"));
#else
    // ICCCM: a window is iconic when WM_STATE == IconicState (3).
    Atom wmState = XInternAtom(win->platform.display, "WM_STATE", True);
    if (wmState != None) {
        Atom type; int format; unsigned long n = 0, after = 0; unsigned char* data = nullptr;
        if (XGetWindowProperty(win->platform.display, win->platform.window, wmState, 0, 2, False, wmState,
                               &type, &format, &n, &after, &data) == Success && data) {
            if (n >= 1 && *reinterpret_cast<unsigned long*>(data) == 3) minimized = true;
            XFree(data);
        }
    }
#endif
    lua_pushboolean(L, minimized ? 1 : 0);
    return 1;
}

static int window_is_visible(lua_State* L) {
    int winId = static_cast<int>(luaL_checkinteger(L, 1));
    auto it = g_windows.find(winId);
    if (it == g_windows.end()) { lua_pushboolean(L, 0); return 1; }
    NativeWindow* win = it->second;
    bool visible = true;
#if defined(_WIN32) || defined(_WIN64)
    visible = IsWindowVisible(win->platform.hwnd) != 0 && !IsIconic(win->platform.hwnd);
#elif defined(__APPLE__)
    visible = msgSend<bool>(win->platform.window, sel_registerName("isVisible"));
#else
    XWindowAttributes attrs;
    visible = XGetWindowAttributes(win->platform.display, win->platform.window, &attrs) && attrs.map_state == IsViewable;
#endif
    lua_pushboolean(L, visible ? 1 : 0);
    return 1;
}

// Asks the OS to bring this window forward and give it keyboard focus.
// Window managers are allowed to refuse (focus-stealing prevention), so
// this is a request, not a guarantee -- poll is_focused to see the result.
static int window_focus(lua_State* L) {
    int winId = static_cast<int>(luaL_checkinteger(L, 1));
    auto it = g_windows.find(winId);
    if (it == g_windows.end()) return 0;
    NativeWindow* win = it->second;
#if defined(_WIN32) || defined(_WIN64)
    if (IsIconic(win->platform.hwnd)) ShowWindow(win->platform.hwnd, SW_RESTORE);
    SetForegroundWindow(win->platform.hwnd);
    SetFocus(win->platform.hwnd);
#elif defined(__APPLE__)
    id app = msgSend<id>(reinterpret_cast<id>(objc_getClass("NSApplication")), sel_registerName("sharedApplication"));
    // A minimized window is not brought back by makeKeyAndOrderFront: alone; it has to be deminiaturized first (the Windows
    // branch does the same with SW_RESTORE).
    if (msgSend<bool>(win->platform.window, sel_registerName("isMiniaturized")))
        msgSend<void>(win->platform.window, sel_registerName("deminiaturize:"), static_cast<id>(nullptr));
    msgSend<void>(app, sel_registerName("activateIgnoringOtherApps:"), true);
    msgSend<void>(win->platform.window, sel_registerName("makeKeyAndOrderFront:"), static_cast<id>(nullptr));
#else
    XRaiseWindow(win->platform.display, win->platform.window);
    XSetInputFocus(win->platform.display, win->platform.window, RevertToParent, CurrentTime);
    XFlush(win->platform.display);
#endif
    return 0;
}

// =========================================================================
// ALERT / MESSAGE BOX -- modal, blocks until dismissed
// =========================================================================
// show_alert(title, message [, style [, buttons [, parentWinId]]])
//   style:   "info" (default) | "warning" | "error" | "question"
//   buttons: "ok" (default) | "okcancel" | "yesno"
//   returns: "ok" | "cancel" | "yes" | "no"
//
//   Windows: native MessageBox.
//   macOS:   NSAlert (runModal).
//   Linux/X11: tries zenity, then kdialog, then xmessage (whichever is
//   installed), and if NONE exist (bare X11 / non-official OS) falls
//   back to a small built-in Xlib dialog -- so an alert always works
//   as long as an X server is reachable.
#if !defined(_WIN32) && !defined(_WIN64) && !defined(__APPLE__)
#include <cstdlib>
#include <sys/wait.h>
#include <unistd.h>

// Runs argv (no shell, so message text can't be interpreted as commands).
// Returns the process exit code, or -1 if it couldn't be launched.
static int RunExternalDialog(const std::vector<std::string>& args) {
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        // silence stderr noise from GTK/Qt; keep stdout unused
        freopen("/dev/null", "w", stderr);
        freopen("/dev/null", "w", stdout);
        std::vector<char*> argv;
        for (auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
        argv.push_back(nullptr);
        execvp(argv[0], argv.data());
        _exit(127); // exec failed -> tool not installed
    }
    int status = 0;
    if (waitpid(pid, &status, 0) < 0) return -1;
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

// Built-in last-resort dialog: plain Xlib, core font, no toolkit.
// Returns the index of the clicked button.
static int XlibFallbackDialog(const std::string& title, const std::string& message,
                              const std::vector<std::string>& buttons) {
    Display* dpy = XOpenDisplay(NULL);
    if (!dpy) return -1;
    int scr = DefaultScreen(dpy);

    // split message into lines
    std::vector<std::string> lines;
    { std::string cur; for (char c : message) { if (c == '\n') { lines.push_back(cur); cur.clear(); } else cur += c; } lines.push_back(cur); }

    XFontStruct* font = XLoadQueryFont(dpy, "fixed");
    int lineH = font ? (font->ascent + font->descent + 4) : 16;
    int charW = font ? font->max_bounds.width : 7;
    size_t longest = title.size();
    for (auto& l : lines) longest = (std::max)(longest, l.size());
    int w = (std::max)((int)longest * charW + 40, (int)buttons.size() * 90 + 20);
    int btnH = 26, btnW = 80;
    int h = 20 + (int)lines.size() * lineH + 20 + btnH + 15;

    XSetWindowAttributes wa; wa.background_pixel = WhitePixel(dpy, scr);
    Window win = XCreateWindow(dpy, RootWindow(dpy, scr),
        (DisplayWidth(dpy, scr) - w) / 2, (DisplayHeight(dpy, scr) - h) / 2, w, h, 1,
        CopyFromParent, InputOutput, CopyFromParent, CWBackPixel, &wa);
    XStoreName(dpy, win, title.c_str());
    XSelectInput(dpy, win, ExposureMask | ButtonPressMask | KeyPressMask);
    Atom wmDelete = XInternAtom(dpy, "WM_DELETE_WINDOW", False);
    XSetWMProtocols(dpy, win, &wmDelete, 1);

    // fixed-size + keep on top of siblings where the WM supports it
    XSizeHints* hints = XAllocSizeHints();
    hints->flags = PMinSize | PMaxSize; hints->min_width = hints->max_width = w; hints->min_height = hints->max_height = h;
    XSetWMNormalHints(dpy, win, hints); XFree(hints);
    Atom wmState = XInternAtom(dpy, "_NET_WM_STATE", False), above = XInternAtom(dpy, "_NET_WM_STATE_ABOVE", False);
    XChangeProperty(dpy, win, wmState, (Atom)4 /* XA_ATOM */, 32, PropModeReplace, (unsigned char*)&above, 1);

    GC gc = XCreateGC(dpy, win, 0, NULL);
    if (font) XSetFont(dpy, gc, font->fid);
    XMapRaised(dpy, win);

    int totalBtnW = (int)buttons.size() * btnW + ((int)buttons.size() - 1) * 10;
    int bx0 = (w - totalBtnW) / 2, by = h - btnH - 15;
    int result = -1;
    bool done = false;
    while (!done) {
        XEvent ev; XNextEvent(dpy, &ev);
        if (ev.type == Expose) {
            XClearWindow(dpy, win);
            XSetForeground(dpy, gc, BlackPixel(dpy, scr));
            for (size_t i = 0; i < lines.size(); ++i)
                XDrawString(dpy, win, gc, 20, 20 + (int)(i + 1) * lineH - 4, lines[i].c_str(), (int)lines[i].size());
            for (size_t i = 0; i < buttons.size(); ++i) {
                int bx = bx0 + (int)i * (btnW + 10);
                XDrawRectangle(dpy, win, gc, bx, by, btnW, btnH);
                int tw = (int)buttons[i].size() * charW;
                XDrawString(dpy, win, gc, bx + (btnW - tw) / 2, by + btnH / 2 + 5, buttons[i].c_str(), (int)buttons[i].size());
            }
        } else if (ev.type == ButtonPress) {
            for (size_t i = 0; i < buttons.size(); ++i) {
                int bx = bx0 + (int)i * (btnW + 10);
                if (ev.xbutton.x >= bx && ev.xbutton.x <= bx + btnW && ev.xbutton.y >= by && ev.xbutton.y <= by + btnH) { result = (int)i; done = true; }
            }
        } else if (ev.type == KeyPress) {
            KeySym ks = XLookupKeysym(&ev.xkey, 0);
            if (ks == 0xff0d /* XK_Return */) { result = 0; done = true; }
            else if (ks == 0xff1b /*Escape*/) { result = (int)buttons.size() - 1; done = true; }
        } else if (ev.type == ClientMessage && (Atom)ev.xclient.data.l[0] == wmDelete) {
            result = (int)buttons.size() - 1; done = true; // closing == last (cancel/no/ok) button
        }
    }
    XFreeGC(dpy, gc);
    if (font) XFreeFont(dpy, font);
    XDestroyWindow(dpy, win);
    XCloseDisplay(dpy);
    return result;
}
#endif

static int window_show_alert(lua_State* L) {
    std::string title   = luaL_optstring(L, 1, "Alert");
    std::string message = luaL_optstring(L, 2, "");
    std::string style   = luaL_optstring(L, 3, "info");
    std::string buttons = luaL_optstring(L, 4, "ok");
    int parentId        = static_cast<int>(luaL_optinteger(L, 5, -1));
    (void)parentId;

    bool okcancel = (buttons == "okcancel");
    bool yesno    = (buttons == "yesno");
    const char* answer = "ok";

#if defined(_WIN32) || defined(_WIN64)
    UINT flags = okcancel ? MB_OKCANCEL : (yesno ? MB_YESNO : MB_OK);
    flags |= (style == "error") ? MB_ICONERROR : (style == "warning") ? MB_ICONWARNING
           : (style == "question") ? MB_ICONQUESTION : MB_ICONINFORMATION;
    HWND owner = NULL;
    auto pit = g_windows.find(parentId);
    if (pit != g_windows.end()) owner = pit->second->platform.hwnd;
    int r = MessageBoxA(owner, message.c_str(), title.c_str(), flags | MB_SETFOREGROUND);
    answer = (r == IDYES) ? "yes" : (r == IDNO) ? "no" : (r == IDCANCEL) ? "cancel" : "ok";

#elif defined(__APPLE__)
    id alertClass = reinterpret_cast<id>(objc_getClass("NSAlert"));
    id alert = msgSend<id>(msgSend<id>(alertClass, sel_registerName("alloc")), sel_registerName("init"));
    id nsStr = reinterpret_cast<id>(objc_getClass("NSString"));
    SEL utf8 = sel_registerName("stringWithUTF8String:");
    msgSend<void>(alert, sel_registerName("setMessageText:"), msgSend<id>(nsStr, utf8, title.c_str()));
    msgSend<void>(alert, sel_registerName("setInformativeText:"), msgSend<id>(nsStr, utf8, message.c_str()));
    // NSAlertStyle: Warning=0 (also used for info/question), Informational=1, Critical=2
    long nsStyle = (style == "error") ? 2 : (style == "warning") ? 0 : 1;
    msgSend<void>(alert, sel_registerName("setAlertStyle:"), nsStyle);
    SEL addBtn = sel_registerName("addButtonWithTitle:");
    if (yesno)         { msgSend<id>(alert, addBtn, msgSend<id>(nsStr, utf8, "Yes")); msgSend<id>(alert, addBtn, msgSend<id>(nsStr, utf8, "No")); }
    else if (okcancel) { msgSend<id>(alert, addBtn, msgSend<id>(nsStr, utf8, "OK"));  msgSend<id>(alert, addBtn, msgSend<id>(nsStr, utf8, "Cancel")); }
    else               { msgSend<id>(alert, addBtn, msgSend<id>(nsStr, utf8, "OK")); }
    id app = msgSend<id>(reinterpret_cast<id>(objc_getClass("NSApplication")), sel_registerName("sharedApplication"));
    msgSend<void>(app, sel_registerName("activateIgnoringOtherApps:"), true);
    long resp = msgSend<long>(alert, sel_registerName("runModal")); // 1000 = first button, 1001 = second
    msgSend<void>(alert, sel_registerName("release"));                // alloc/init gave us the only reference; without this every alert leaked
    if (yesno)         answer = (resp == 1000) ? "yes" : "no";
    else if (okcancel) answer = (resp == 1000) ? "ok" : "cancel";
    else               answer = "ok";

#else
    // ---- Linux / X11 / other X11-based systems ----
    std::vector<std::string> btnLabels = yesno ? std::vector<std::string>{"Yes", "No"}
                                       : okcancel ? std::vector<std::string>{"OK", "Cancel"}
                                       : std::vector<std::string>{"OK"};
    int chosen = -2; // -2 = nothing worked yet, -1 = dismissed, >=0 button index

    // 1) zenity (GNOME/GTK): exit 0 = accepted/first, 1 = second/closed
    {
        std::vector<std::string> a = {"zenity"};
        if (yesno || okcancel) {
            a.push_back("--question");
            a.push_back(std::string("--ok-label=") + btnLabels[0]);
            a.push_back(std::string("--cancel-label=") + btnLabels[1]);
        } else {
            a.push_back(style == "error" ? "--error" : style == "warning" ? "--warning" : "--info");
        }
        a.push_back("--title=" + title);
        a.push_back("--no-markup");
        a.push_back("--text=" + message);
        int rc = RunExternalDialog(a);
        if (rc == 0) chosen = 0; else if (rc == 1) chosen = (btnLabels.size() > 1) ? 1 : 0; else if (rc >= 0 && rc != 127) chosen = (int)btnLabels.size() - 1;
    }
    // 2) kdialog (KDE)
    if (chosen == -2) {
        std::vector<std::string> a = {"kdialog", "--title", title};
        if (yesno)          { a.push_back("--yesno"); }
        else if (okcancel)  { a.push_back("--warningcontinuecancel"); }
        else                { a.push_back(style == "error" ? "--error" : style == "warning" ? "--sorry" : "--msgbox"); }
        a.push_back(message);
        int rc = RunExternalDialog(a);
        if (rc == 0) chosen = 0; else if (rc == 1 || rc == 2) chosen = (btnLabels.size() > 1) ? 1 : 0;
    }
    // 3) xmessage (ships with base X11 on most systems)
    if (chosen == -2) {
        std::string btnSpec;
        for (size_t i = 0; i < btnLabels.size(); ++i) btnSpec += (i ? "," : "") + btnLabels[i] + ":" + std::to_string(101 + (int)i);
        std::vector<std::string> a = {"xmessage", "-center", "-buttons", btnSpec, "-default", btnLabels[0], message};
        int rc = RunExternalDialog(a);
        if (rc >= 101 && rc < 101 + (int)btnLabels.size()) chosen = rc - 101;
        else if (rc >= 0 && rc != 127) chosen = (int)btnLabels.size() - 1;
    }
    // 4) built-in Xlib dialog -- always available if an X server is
    if (chosen == -2) {
        std::string full = message;
        chosen = XlibFallbackDialog(title, full, btnLabels);
        if (chosen == -1) chosen = (int)btnLabels.size() - 1; // couldn't even open display -> report as dismissed
        if (chosen < 0) chosen = 0;
    }
    if (chosen < 0) chosen = 0;
    if (yesno)         answer = (chosen == 0) ? "yes" : "no";
    else if (okcancel) answer = (chosen == 0) ? "ok" : "cancel";
    else               answer = "ok";
#endif

    lua_pushstring(L, answer);
    return 1;
}
// =========================================================================
// WINDOW ICON
// =========================================================================
// set_window_icon(winId, path [, ...more paths]) -> true | nil, "reason"
//
// Accepts .ico and .png on every platform (macOS also takes .icns and the
// other formats NSImage reads). Pass several files, for example a 16 and a
// 256 pixel icon, and each platform uses the sizes it can show. A failure
// returns nil and a message instead of doing nothing, so a wrong path or a
// bad file is visible from Lua.
//
//   Windows  the title bar / Alt-Tab (small) and taskbar (big) icon
//   macOS    the Dock and Cmd-Tab icon. A Mac window has no icon of its own,
//            so this sets the application's icon.
//   X11      the _NET_WM_ICON property, which every EWMH window manager
//            (GNOME, KDE, XFCE, i3 and so on) reads for the title bar,
//            taskbar and Alt-Tab. Needs no libraries.

// Reads a whole file. Returns false (with a reason) if it can't be opened or
// is too large to be an icon.
static bool ReadIconFile(const char* path, std::vector<uint8_t>& bytes, std::string& err) {
    FILE* f = nullptr;
#if defined(_WIN32) || defined(_WIN64)
    // Paths from Lua are UTF-8; fopen would read them as the ANSI code page.
    int wlen = MultiByteToWideChar(CP_UTF8, 0, path, -1, nullptr, 0);
    if (wlen > 0) {
        std::vector<wchar_t> wpath((size_t)wlen);
        MultiByteToWideChar(CP_UTF8, 0, path, -1, wpath.data(), wlen);
        f = _wfopen(wpath.data(), L"rb");
    }
#else
    f = fopen(path, "rb");
#endif
    if (!f) { err = std::string("cannot open icon file: ") + path; return false; }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size <= 0 || size > 32L * 1024 * 1024) { fclose(f); err = "icon file is empty or too large"; return false; }
    bytes.resize((size_t)size);
    size_t got = fread(bytes.data(), 1, bytes.size(), f);
    fclose(f);
    if (got != bytes.size()) { err = "could not read the whole icon file"; return false; }
    return true;
}

// Loads one icon file as RGBA at (or near) `edge` pixels.
static bool LoadIconPixels(const char* path, int edge, IconDecode::Rgba& out, std::string& err) {
    std::vector<uint8_t> bytes;
    if (!ReadIconFile(path, bytes, err)) return false;
    return IconDecode::DecodeIcon(bytes.data(), bytes.size(), edge, out, err);
}

#if defined(_WIN32) || defined(_WIN64)

// Builds an HICON from straight RGBA. Uses a 32-bit top-down DIB so the icon
// keeps its real alpha channel (soft edges), plus the all-opaque mask that
// CreateIconIndirect insists on.
static HICON MakeHiconFromRgba(const IconDecode::Rgba& img) {
    BITMAPV5HEADER bi = {};
    bi.bV5Size = sizeof(bi);
    bi.bV5Width = img.width;
    bi.bV5Height = -img.height; // negative = top-down
    bi.bV5Planes = 1;
    bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask = 0x00FF0000; bi.bV5GreenMask = 0x0000FF00; bi.bV5BlueMask = 0x000000FF; bi.bV5AlphaMask = 0xFF000000;

    void* bits = nullptr;
    HDC screen = GetDC(nullptr);
    HBITMAP color = CreateDIBSection(screen, reinterpret_cast<BITMAPINFO*>(&bi), DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, screen);
    if (!color || !bits) { if (color) DeleteObject(color); return nullptr; }

    uint32_t* dst = static_cast<uint32_t*>(bits);
    for (size_t i = 0, n = (size_t)img.width * img.height; i < n; ++i) {
        const uint8_t* p = &img.pixels[i * 4];
        // Windows expects premultiplied-looking BGRA in a 32-bit icon bitmap.
        uint32_t a = p[3];
        uint32_t r = (p[0] * a + 127) / 255, g = (p[1] * a + 127) / 255, b = (p[2] * a + 127) / 255;
        dst[i] = (a << 24) | (r << 16) | (g << 8) | b;
    }
    HBITMAP mask = CreateBitmap(img.width, img.height, 1, 1, nullptr); // 1-bit, zeroed = every pixel opaque
    if (!mask) { DeleteObject(color); return nullptr; }

    ICONINFO ii = {};
    ii.fIcon = TRUE;
    ii.hbmMask = mask;
    ii.hbmColor = color;
    HICON icon = CreateIconIndirect(&ii);
    DeleteObject(color);
    DeleteObject(mask);
    return icon;
}

// Windows groups every window of a process under ONE taskbar button when they
// share an App User Model ID, and that button shows a single icon. To give a
// window an icon of its own on the taskbar, it needs an ID of its own. This
// sets one through the window's property store. shell32 is loaded at run
// time (the same approach as libGL on Linux), so there is no link-time
// dependency, and if anything is missing it quietly does nothing: the title
// bar and Alt-Tab icon still work, which is all WM_SETICON promises.
static void SetWindowTaskbarIdentity(HWND hwnd, int winId) {
    HMODULE shell32 = LoadLibraryA("shell32.dll");
    if (!shell32) return;
    typedef HRESULT (WINAPI *GetStoreFn)(HWND, REFIID, void**);
    GetStoreFn getStore = reinterpret_cast<GetStoreFn>(GetProcAddress(shell32, "SHGetPropertyStoreForWindow"));
    if (!getStore) { FreeLibrary(shell32); return; }

    // IPropertyStore::SetValue / Commit / Release by vtable index, so the
    // shell headers are not needed. Order: QueryInterface, AddRef, Release,
    // GetCount, GetAt, GetValue, SetValue, Commit.
    struct PropKey { GUID fmtid; DWORD pid; };
    struct PropVar { USHORT vt; USHORT r1, r2, r3; void* ptr; void* pad; }; // VT_LPWSTR = 31
    static const GUID iidPropertyStore = { 0x886d8eeb, 0x8cf2, 0x4446, { 0x8d, 0x02, 0xcd, 0xba, 0x1d, 0xbd, 0xcf, 0x99 } };
    static const PropKey appUserModelId = { { 0x9F4C2855, 0x9F79, 0x4B39, { 0xA8, 0xD0, 0xE1, 0xD4, 0x2D, 0xE1, 0xD5, 0xF3 } }, 5 };

    void* store = nullptr;
    if (FAILED(getStore(hwnd, iidPropertyStore, &store)) || !store) { FreeLibrary(shell32); return; }
    void** vtbl = *reinterpret_cast<void***>(store);

    // A stable, unique-per-window name. A process-wide prefix keeps it from
    // colliding with another program's windows.
    wchar_t id[64];
    swprintf(id, 64, L"LuaNativeWindow.%lu.%d", (unsigned long)GetCurrentProcessId(), winId);
    PropVar pv = {};
    pv.vt = 31; // VT_LPWSTR
    pv.ptr = id;

    typedef HRESULT (WINAPI *SetValueFn)(void*, const PropKey*, const PropVar*);
    typedef HRESULT (WINAPI *CommitFn)(void*);
    typedef ULONG   (WINAPI *ReleaseFn)(void*);
    reinterpret_cast<SetValueFn>(vtbl[6])(store, &appUserModelId, &pv);
    reinterpret_cast<CommitFn>(vtbl[7])(store);
    reinterpret_cast<ReleaseFn>(vtbl[2])(store);
    // shell32 stays loaded for the life of the process (it already is, for any GUI program).
}

static void FreeWindowIcons(NativeWindow* win) {
    // Detach first so the window never points at a destroyed icon.
    if (win->platform.hwnd) {
        SendMessageA(win->platform.hwnd, WM_SETICON, ICON_SMALL, 0);
        SendMessageA(win->platform.hwnd, WM_SETICON, ICON_BIG, 0);
    }
    if (win->platform.iconSmall) { DestroyIcon(win->platform.iconSmall); win->platform.iconSmall = nullptr; }
    if (win->platform.iconBig)   { DestroyIcon(win->platform.iconBig);   win->platform.iconBig = nullptr; }
}

static bool ApplyWindowIcon(NativeWindow* win, const std::vector<std::string>& paths, std::string& err, int winId = 0, bool ownTaskbarButton = false) {
    // The sizes Windows asks for. Use the system's own metrics so a high-DPI
    // desktop gets sharp icons instead of a blown-up 16 pixel one.
    const int smallEdge = (std::max)(16, GetSystemMetrics(SM_CXSMICON));
    const int bigEdge   = (std::max)(32, GetSystemMetrics(SM_CXICON));

    HICON newSmall = nullptr, newBig = nullptr;
    // Pick the best source for each size across every file given.
    for (int pass = 0; pass < 2; ++pass) {
        const int edge = pass == 0 ? smallEdge : bigEdge;
        IconDecode::Rgba best;
        int bestEdge = 0;
        std::string lastErr;
        for (const auto& path : paths) {
            IconDecode::Rgba img;
            if (!LoadIconPixels(path.c_str(), edge, img, lastErr)) continue;
            int e = (std::max)(img.width, img.height);
            // The smallest image that is at least `edge`, else the largest we have.
            bool better = bestEdge == 0 ||
                          (e >= edge && (bestEdge < edge || e < bestEdge)) ||
                          (e < edge && bestEdge < edge && e > bestEdge);
            if (better) { best = std::move(img); bestEdge = e; }
        }
        if (bestEdge == 0) { err = lastErr.empty() ? "no icon file could be read" : lastErr; if (newSmall) DestroyIcon(newSmall); return false; }
        IconDecode::Rgba fitted = (best.width == edge && best.height == edge) ? std::move(best) : IconDecode::ResizeSquare(best, edge);
        HICON h = MakeHiconFromRgba(fitted);
        if (!h) { err = "Windows could not create the icon"; if (newSmall) DestroyIcon(newSmall); return false; }
        (pass == 0 ? newSmall : newBig) = h;
    }

    HICON oldSmall = win->platform.iconSmall, oldBig = win->platform.iconBig;
    win->platform.iconSmall = newSmall;
    win->platform.iconBig = newBig;
    SendMessageA(win->platform.hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(newSmall));
    SendMessageA(win->platform.hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(newBig));
    // Deliberately NOT SetClassLongPtr(GCLP_HICON): every window here shares
    // one window class, so a class icon would change all of them. WM_SETICON
    // is per window and covers the title bar, Alt-Tab and the taskbar.
    // Only now, with the window pointing at the new icons, free the old ones.
    if (oldSmall) DestroyIcon(oldSmall);
    if (oldBig) DestroyIcon(oldBig);
    // A window with its own icon gets its own taskbar button, so the taskbar
    // shows this icon and not whichever window the group started with.
    if (ownTaskbarButton && winId > 0) SetWindowTaskbarIdentity(win->platform.hwnd, winId);
    return true;
}

#elif defined(__APPLE__)

static bool ApplyWindowIcon(NativeWindow*, const std::vector<std::string>& paths, std::string& err, int = 0, bool = false) {
    // NSImage reads png, icns, ico, jpeg, tiff and more, so there is no need
    // for the built-in decoder here. The first file that loads wins; give the
    // largest one first, since the Dock scales it down well but not up.
    for (const auto& path : paths) {
        id nsPath = msgSend<id>(reinterpret_cast<id>(objc_getClass("NSString")),
            sel_registerName("stringWithUTF8String:"), path.c_str());
        id image = msgSend<id>(msgSend<id>(reinterpret_cast<id>(objc_getClass("NSImage")), sel_registerName("alloc")),
            sel_registerName("initWithContentsOfFile:"), nsPath);
        if (!image) continue;
        id app = msgSend<id>(reinterpret_cast<id>(objc_getClass("NSApplication")), sel_registerName("sharedApplication"));
        // NSApplication retains the image it is given; release our reference.
        g_macIconSetByScript = true;       // from now on the default icon must not replace this one
        MacSetIcon(app, image);            // remembered and re-applied; takes over the reference from initWithContentsOfFile
        return true;
    }
    err = "macOS could not read any of the icon files";
    return false;
}

#else

static bool ApplyWindowIcon(NativeWindow* win, const std::vector<std::string>& paths, std::string& err, int = 0, bool = false) {
    if (!win->platform.display || !win->platform.window) { err = "window has no X11 connection"; return false; }

    // _NET_WM_ICON is a list of 32-bit values stored as C longs: for each
    // size, width, height, then width*height pixels as 0xAARRGGBB (straight
    // alpha). Give the window manager several sizes and it picks the best one
    // for the title bar, taskbar, and Alt-Tab.
    std::vector<long> data;
    std::vector<int> seenEdges;
    std::string lastErr;
    auto addImage = [&](const IconDecode::Rgba& img) {
        // Real window managers cap icon size; large ones just waste property space.
        if ((size_t)img.width * img.height > 256u * 256u) return;
        data.push_back(img.width);
        data.push_back(img.height);
        for (size_t i = 0, n = (size_t)img.width * img.height; i < n; ++i) {
            const uint8_t* p = &img.pixels[i * 4];
            data.push_back((long)(((unsigned long)p[3] << 24) | ((unsigned long)p[0] << 16) | ((unsigned long)p[1] << 8) | (unsigned long)p[2]));
        }
    };
    auto haveEdge = [&](int e) { return std::find(seenEdges.begin(), seenEdges.end(), e) != seenEdges.end(); };

    for (const auto& path : paths) {
        std::vector<uint8_t> bytes;
        if (!ReadIconFile(path.c_str(), bytes, lastErr)) continue;
        std::vector<IconDecode::IcoEntry> entries;
        std::string e;
        if (bytes.size() >= 6 && IconDecode::LE16(bytes.data()) == 0 && IconDecode::ListIco(bytes.data(), bytes.size(), entries, e)) {
            // An .ico already holds several sizes: hand them all over (up to 256 pixels).
            for (const auto& en : entries) {
                int edge = (std::max)(en.width, en.height);
                if (edge > 256 || haveEdge(edge)) continue;
                IconDecode::Rgba img;
                if (IconDecode::DecodeIcoEntry(bytes.data(), bytes.size(), en, img, e)) { addImage(img); seenEdges.push_back(edge); }
            }
        } else {
            IconDecode::Rgba img;
            if (!IconDecode::DecodeIcon(bytes.data(), bytes.size(), 64, img, e)) { lastErr = e; continue; }
            int edge = (std::max)(img.width, img.height);
            if (edge > 256) img = IconDecode::ResizeSquare(img, 256), edge = 256;
            if (!haveEdge(edge)) { addImage(img); seenEdges.push_back(edge); }
        }
    }
    if (data.empty()) { err = lastErr.empty() ? "no icon file could be read" : lastErr; return false; }

    Display* dpy = win->platform.display;
    Atom netWmIcon = XInternAtom(dpy, "_NET_WM_ICON", False);
    XChangeProperty(dpy, win->platform.window, netWmIcon, (Atom)6 /* XA_CARDINAL */, 32, PropModeReplace,
                    reinterpret_cast<unsigned char*>(data.data()), (int)data.size());
    XFlush(dpy);
    return true;
}

#endif

static int window_apply_icon(lua_State* L) {
    int winId = static_cast<int>(luaL_checkinteger(L, 1));
    auto it = g_windows.find(winId);
    if (it == g_windows.end()) {
        lua_pushnil(L);
        lua_pushstring(L, "set_window_icon: unknown window id");
        return 2;
    }

    // One or more paths, or a table of paths.
    std::vector<std::string> paths;
    int argc = lua_gettop(L);
    if (argc >= 2 && lua_istable(L, 2)) {
        for (int i = 1; ; ++i) {
            lua_rawgeti(L, 2, i);
            if (lua_isnil(L, -1)) { lua_pop(L, 1); break; }
            if (lua_isstring(L, -1)) paths.emplace_back(lua_tostring(L, -1));
            lua_pop(L, 1);
        }
    } else {
        for (int i = 2; i <= argc; ++i) paths.emplace_back(luaL_checkstring(L, i));
    }
    if (paths.empty()) {
        lua_pushnil(L);
        lua_pushstring(L, "set_window_icon: give at least one icon file path");
        return 2;
    }

    // set_window_icon(id, {paths}, true): this call is for this window alone,
    // so on Windows it also gets its own taskbar button (see ApplyWindowIcon).
    bool thisWindowOnly = argc >= 3 && lua_istable(L, 2) && lua_isboolean(L, 3) && lua_toboolean(L, 3);

    std::string err;
    if (!ApplyWindowIcon(it->second, paths, err, winId, thisWindowOnly)) {
        lua_pushnil(L);
        lua_pushstring(L, ("set_window_icon: " + err).c_str());
        return 2;
    }
    lua_pushboolean(L, 1);
    return 1;
}

// Closes one window and frees everything it owns (GPU objects first, while the context still exists). Safe on an unknown id.
static bool DestroyWindowById(int winId) {
    auto it = g_windows.find(winId);
    if (it != g_windows.end()) {
        NativeWindow* win = it->second;
        // GPU teardown FIRST, while the context and the window's DC/display
        // still exist: GL objects can only be deleted with their context
        // current, and a context must be deleted before the window it draws to.
        if (win->backend) {
            win->backend->Shutdown();          // frees GL / Vulkan objects while their context / device is still valid
            win->backend.reset();
        }
#if defined(_WIN32) || defined(_WIN64)
        FreeWindowIcons(win);
        ReleaseDC(win->platform.hwnd, win->platform.hdc);
        DestroyWindow(win->platform.hwnd);
#elif defined(__APPLE__)
        // Forget the window and drop the delegate first, so nothing Cocoa sends while the window closes can reach a
        // NativeWindow that is about to be deleted. Then close it, and release the reference that alloc/init gave us
        // (setReleasedWhenClosed:false above means close no longer does that for us).
        g_macWindowByHandle.erase(reinterpret_cast<uintptr_t>(win->platform.window));
        msgSend<void>(win->platform.window, sel_registerName("setDelegate:"), static_cast<id>(nullptr));
        msgSend<void>(win->platform.window, sel_registerName("close"));
        msgSend<void>(win->platform.window, sel_registerName("release"));
        win->platform.window = nullptr;
#else
        if (win->platform.gpuActive) {
            auto& gpu = win->platform.gpu;
            gpu.glDeleteTextures(1, &win->platform.textureId);
            gpu.glXMakeCurrent(win->platform.display, 0, nullptr);
            gpu.glXDestroyContext(win->platform.display, win->platform.glxContext);
            XFreeColormap(win->platform.display, win->platform.colormap);
        }
        // The graphics context made in window_create (used by ShowPixels) belongs to this display and window.
        if (win->platform.gc) { XFreeGC(win->platform.display, win->platform.gc); win->platform.gc = nullptr; }
        XDestroyWindow(win->platform.display, win->platform.window);
        XCloseDisplay(win->platform.display);
        // libGL registers close hooks on the Display the first time GLX is
        // used, and XCloseDisplay runs them. Unloading the library before
        // that call left those hooks pointing at unmapped memory (a crash
        // inside XCloseDisplay). So the library is released only AFTER the
        // display is closed.
        if (win->platform.gpuActive && win->platform.gpu.libGLHandle) dlclose(win->platform.gpu.libGLHandle);
#endif
        delete win;
        g_windows.erase(it);
        return true;
    }
    return false;
}

static int window_destroy(lua_State* L) {
    DestroyWindowById(static_cast<int>(luaL_checkinteger(L, 1)));
    return 0;
}


// -------------------------------------------------------------------------
// CLEANUP: release everything the module holds, in a safe order. Call it before the program exits (or before loading a
// completely new scene). It is idempotent and also runs automatically when the Lua state closes.
// -------------------------------------------------------------------------
struct CleanupReport { size_t windows = 0, images = 0, textureSets = 0, cameras = 0, lights = 0, fonts = 0; size_t imageBytes = 0; };

static CleanupReport ReleaseEverything() {
    CleanupReport r;
    // 1. Windows first. Each one frees its GPU objects (textures, buffers, pipelines) while its context or device is
    //    still alive, then closes the context, then the window. Collect the ids first: destroying edits the map.
    std::vector<int> ids; ids.reserve(g_windows.size());
    for (const auto& kv : g_windows) ids.push_back(kv.first);
    for (int id : ids) if (DestroyWindowById(id)) ++r.windows;
    // 2. Then the data that windows were reading from.
    r.images = g_images.Count(); r.imageBytes = g_images.BytesHeld(); g_images.Clear();
    r.textureSets = g_textureSets.size(); g_textureSets.clear();
    r.cameras = g_cameras.size(); g_cameras.clear();
    r.lights = g_lights.size(); g_lights.clear();
    r.fonts = g_fonts.ClearLoaded();
    return r;
}

// Lua: window_management.cleanup() -> { windows, images, image_bytes, texture_sets, cameras, lights, fonts }
// Every window is closed and every image, texture set, camera, light and loaded font is freed. The built-in font stays.
// Do not use any id you got before calling it: they all stop existing. Safe to call more than once.
static int module_cleanup(lua_State* L) {
    const CleanupReport r = ReleaseEverything();
    lua_createtable(L, 0, 7);
    lua_pushinteger(L, (lua_Integer)r.windows);      lua_setfield(L, -2, "windows");
    lua_pushinteger(L, (lua_Integer)r.images);       lua_setfield(L, -2, "images");
    lua_pushinteger(L, (lua_Integer)r.imageBytes);   lua_setfield(L, -2, "image_bytes");
    lua_pushinteger(L, (lua_Integer)r.textureSets);  lua_setfield(L, -2, "texture_sets");
    lua_pushinteger(L, (lua_Integer)r.cameras);      lua_setfield(L, -2, "cameras");
    lua_pushinteger(L, (lua_Integer)r.lights);       lua_setfield(L, -2, "lights");
    lua_pushinteger(L, (lua_Integer)r.fonts);        lua_setfield(L, -2, "fonts");
    return 1;
}

// Lua: window_management.get_resource_counts() -> the same fields, describing what is alive right now (nothing is freed).
static int module_resource_counts(lua_State* L) {
    lua_createtable(L, 0, 7);
    lua_pushinteger(L, (lua_Integer)g_windows.size());      lua_setfield(L, -2, "windows");
    lua_pushinteger(L, (lua_Integer)g_images.Count());      lua_setfield(L, -2, "images");
    lua_pushinteger(L, (lua_Integer)g_images.BytesHeld());  lua_setfield(L, -2, "image_bytes");
    lua_pushinteger(L, (lua_Integer)g_textureSets.size());  lua_setfield(L, -2, "texture_sets");
    lua_pushinteger(L, (lua_Integer)g_cameras.size());      lua_setfield(L, -2, "cameras");
    lua_pushinteger(L, (lua_Integer)g_lights.size());       lua_setfield(L, -2, "lights");
    lua_pushinteger(L, (lua_Integer)g_fonts.Count() - (g_fonts.HasDefault() ? 1 : 0)); lua_setfield(L, -2, "fonts");
    return 1;
}

// Runs when the Lua state that loaded this module is closed, so a program that forgets to call cleanup() still frees
// its windows and GPU objects instead of leaving them to the driver.
static int module_gc(lua_State*) { ReleaseEverything(); return 0; }

static const char* classify_object_name(const char* name) {
    // Multi-word tokens first so "texture_set" beats shorter matches
    if (std::strstr(name, "texture_set") != nullptr) {
        return "TextureSetObject";
    }

    struct TokenRule {
        const char* token;
        const char* object_name;
    };

    static const TokenRule kTokenRules[] = {
        {"window",  "WindowObject"},
        {"image",   "ImageObject"},
        {"font",    "FontObject"},
        {"camera",  "CameraObject"},
        {"light",   "LightObject"},
        {"cube",    "CubeObject"},
        {"mesh",    "MeshObject"},
        {"rect",    "RectObject"},
        {"line",    "LineObject"},
        {"circle",  "CircleObject"},
        {"polygon", "PolygonObject"},
        {"text",    "TextObject"},
    };

    // Walk underscore-delimited tokens in `name`
    const char* p = name;
    while (*p != '\0') {
        const char* end = std::strchr(p, '_');
        const size_t len = (end != nullptr) ? static_cast<size_t>(end - p) : std::strlen(p);

        for (const TokenRule& rule : kTokenRules) {
            if (std::strlen(rule.token) == len && std::strncmp(p, rule.token, len) == 0) {
                return rule.object_name;
            }
        }

        if (end == nullptr) {
            break;
        }
        p = end + 1;
    }

    return nullptr;
}

static bool contains_cstr(const std::vector<const char*>& list, const char* target) {
    for (const char* item : list) {
        if (std::strcmp(item, target) == 0) {
            return true;
        }
    }
    return false;
}

extern "C" EXPORT_FN int luaopen_window_management(lua_State* L) {
    static const luaL_Reg WindowManagement[] = {
        {"create_window", window_create},
        {"get_dimensions", window_get_dimensions},
        {"set_renderer", window_set_renderer},
        {"get_renderer", window_get_renderer},
        {"get_available_renderers", window_get_available_renderers},
        {"set_dimensions", window_set_dimensions},
        {"set_fullscreen", window_set_fullscreen},
        {"get_position", window_get_position},
        {"get_mouse_position", window_get_mouse_position},
        {"set_position", window_set_position},
        {"get_display_resolution", get_display_resolution},
        {"poll_events", window_poll_events},
        {"is_focused", window_is_focused},
        {"is_minimized", window_is_minimized},
        {"is_visible", window_is_visible},
        {"focus", window_focus},
        {"show_alert", window_show_alert},
        {"should_close", window_should_close},
        {"clear_canvas", window_clear_canvas},
        {"draw_rect", window_draw_rect},
        {"draw_line", window_draw_line},
        {"draw_circle", window_draw_circle},
        {"draw_text", window_draw_text},
        {"get_max_text_quality", get_max_text_quality},
        {"set_aliasing_quality", window_set_aliasing_quality},
        {"get_aliasing_quality", window_get_aliasing_quality},
        {"get_max_alias_quality", get_max_alias_quality},
        {"draw_polygon", window_draw_polygon},
        {"create_image", image_create},
        {"load_image", image_load},
        {"image_info", image_info},
        {"copy_image", image_copy},
        {"resize_image", image_resize},
        {"rotate_image", image_rotate},
        {"crop_image", image_crop},
        {"flip_image", image_flip},
        {"get_pixels", image_get_pixels},
        {"set_pixel", image_set_pixel},
        {"fill_pixels", image_fill_pixels},
        {"destroy_image", image_destroy},
        {"image_stats", image_stats},
        {"create_texture_set", texture_set_create},
        {"texture_set_bind", texture_set_bind},
        {"texture_set_unbind", texture_set_unbind},
        {"destroy_texture_set", texture_set_destroy},
        {"draw_image", window_draw_image},
        {"draw_image_scaled", image_draw_scaled},
        {"render_text_to_image", text_render_to_image},
        {"render_text", text_render_ttf},
        {"measure_text", text_measure_ttf},
        {"load_font", font_load},
        {"load_font_data", font_load_data},
        {"destroy_font", font_destroy},
        {"font_info", font_info},
        {"draw_cube", window_draw_cube},
        {"draw_mesh", window_draw_mesh},
        {"create_camera", camera_create},
        {"destroy_camera", camera_destroy},
        {"camera_set_position", camera_set_position},
        {"camera_get_position", camera_get_position},
        {"camera_set_rotation", camera_set_rotation},
        {"camera_get_rotation", camera_get_rotation},
        {"camera_set_fov", camera_set_fov},
        {"camera_get_fov", camera_get_fov},
        {"camera_set_clip_planes", camera_set_clip_planes},
        {"set_active_camera", window_set_active_camera},
        {"get_active_camera", window_get_active_camera},
        {"create_light", light_create},
        {"destroy_light", light_destroy},
        {"light_set_direction", light_set_direction},
        {"light_get_direction", light_get_direction},
        {"light_set_ambient", light_set_ambient},
        {"light_get_ambient", light_get_ambient},
        {"light_set_intensity", light_set_intensity},
        {"light_get_intensity", light_get_intensity},
        {"set_active_light", window_set_active_light},
        {"get_active_light", window_get_active_light},
        {"swap_buffers", window_swap_buffers},
        {"set_window_icon", window_apply_icon},
        {"destroy", window_destroy},
        {"cleanup", module_cleanup},
        {"get_resource_counts", module_resource_counts},
        {nullptr, nullptr}
    };
    
    luaL_newlib(L, WindowManagement);  // stack: [mod]

    std::vector<const char*> global_objects;
    for (size_t i = 0; WindowManagement[i].name != nullptr; ++i) {
        const char* obj = classify_object_name(WindowManagement[i].name);
        if (obj != nullptr && !contains_cstr(global_objects, obj)) {
            global_objects.push_back(obj);
        }
    }

    lua_createtable(L, static_cast<int>(global_objects.size()), 0);  // stack: [mod, GlobalObjects]
    for (size_t i = 0; i < global_objects.size(); ++i) {
        lua_pushstring(L, global_objects[i]);
        lua_rawseti(L, -2, static_cast<lua_Integer>(i) + 1);
    }
    lua_setfield(L, -2, "ObjectTypes");  // stack: [mod]

    lua_newtable(L);                       // stack: [mod, mt]
    lua_pushcfunction(L, module_gc);
    lua_setfield(L, -2, "__gc");
    lua_setmetatable(L, -2);               // stack: [mod]

    return 1;
}
