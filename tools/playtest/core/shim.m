// Play-test core. DYLD_INSERT_LIBRARIES loads this dylib into a local build of
// either game. It interposes the SDL2 functions the ports use, so the run is
// hidden, silent and driven by the runner (tools/playtest/playtest.py), with
// no change to the game source.
//
// Sections: guards (window, mouse, sound, processes), clock, input, audio,
// picture, control channel, frame callback, crash report, start-up.
//
// The runner talks to the core over one socket (PLAYTEST_FD) with text lines.
// Lines to the core:        see handle_line().
// Lines from the core:      one JSON object each, see send_*().
#define GL_SILENCE_DEPRECATION
#define SDL_MAIN_HANDLED
#import <AppKit/AppKit.h>
#import <AudioToolbox/AudioToolbox.h>
#import <CoreAudio/CoreAudio.h>
#import <OpenGL/gl3.h>
#import <objc/runtime.h>
#include <SDL.h>

#include <dlfcn.h>
#include <errno.h>
#include <execinfo.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <mach-o/getsect.h>
#include <mach/mach.h>
#include <poll.h>
#include <pthread.h>
#include <sandbox.h>
#include <signal.h>
#include <spawn.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "playtest_plugin.h"

// Exit codes the runner knows (see EXIT_* in playtest.py).
enum {
	kExitSetup      = 94, // the core could not start: bad environment, plugin does not load
	kExitWindow     = 95, // F2
	kExitWallLimit  = 96, // the core's own wall-clock limit
	kExitAudio      = 97, // F1
	kExitRunnerGone = 98, // the runner died, the game must not outlive it
	kExitCrash      = 99, // fatal signal, report written
};

#define INTERPOSE(replacement, original)                                                                      \
	__attribute__((used, section("__DATA,__interpose"))) static struct {                                      \
		const void* a;                                                                                        \
		const void* b;                                                                                        \
	} interpose_##original = { (const void*)(uintptr_t)&replacement, (const void*)(uintptr_t)&original }

static int gFd = -1;
static pthread_mutex_t gSendLock = PTHREAD_MUTEX_INITIALIZER;
static unsigned gFrame;
static char gRunDir[1024];
static SDL_Window* gWindow;

static void send_line(const char* text, size_t length)
{
	if (gFd < 0) return;
	pthread_mutex_lock(&gSendLock);
	while (length > 0) {
		const ssize_t n = send(gFd, text, length, 0);
		if (n < 0 && errno == EINTR) continue;
		if (n <= 0) {
			pthread_mutex_unlock(&gSendLock);
			_exit(kExitRunnerGone);
		}
		text += n;
		length -= (size_t)n;
	}
	pthread_mutex_unlock(&gSendLock);
}

__attribute__((format(printf, 1, 2))) static void send_json(const char* format, ...)
{
	char line[4096];
	va_list args;
	va_start(args, format);
	int n = vsnprintf(line, sizeof(line) - 1, format, args);
	va_end(args);
	if (n < 0) return;
	if (n > (int)sizeof(line) - 2) n = (int)sizeof(line) - 2;
	line[n++] = '\n';
	send_line(line, (size_t)n);
}

static void json_escape(char* out, size_t cap, const char* in)
{
	size_t n = 0;
	for (; *in && n + 7 < cap; in++) {
		const unsigned char c = (unsigned char)*in;
		if (c == '"' || c == '\\') {
			out[n++] = '\\';
			out[n++] = (char)c;
		} else if (c < 0x20) {
			n += (size_t)snprintf(out + n, cap - n, "\\u%04x", c);
		} else {
			out[n++] = (char)c;
		}
	}
	out[n] = 0;
}

// A failsafe that the core decides itself. Never returns.
static void trip(const char* id, int code, const char* detail)
{
	char escaped[1024];
	json_escape(escaped, sizeof(escaped), detail);
	send_json("{\"trip\":\"%s\",\"frame\":%u,\"detail\":\"%s\"}", id, gFrame, escaped);
	fprintf(stderr, "[playtest] %s: %s\n", id, detail);
	_exit(code);
}

// ---------------------------------------------------------------------------
// Guards: nothing appears on screen, nothing moves the real mouse, nothing
// makes a sound, nothing starts another program.
// ---------------------------------------------------------------------------

static unsigned gBlockedShows; // requests to show, raise or focus, all refused

static void note_blocked(const char* what)
{
	if (gBlockedShows++ < 20) fprintf(stderr, "[playtest] blocked %s\n", what);
}

static SDL_Window* pt_CreateWindow(const char* title, int x, int y, int w, int h, Uint32 flags)
{
	flags &= ~(Uint32)(SDL_WINDOW_SHOWN | SDL_WINDOW_FULLSCREEN | SDL_WINDOW_FULLSCREEN_DESKTOP | SDL_WINDOW_MAXIMIZED
	                   | SDL_WINDOW_MINIMIZED | SDL_WINDOW_ALWAYS_ON_TOP | SDL_WINDOW_INPUT_GRABBED | SDL_WINDOW_KEYBOARD_GRABBED
	                   | SDL_WINDOW_MOUSE_CAPTURE);
	SDL_Window* window = SDL_CreateWindow(title, x, y, w, h, flags | SDL_WINDOW_HIDDEN);
	if (window) gWindow = window;
	return window;
}
INTERPOSE(pt_CreateWindow, SDL_CreateWindow);

// PLAYTEST_MSAA=N gives the window N samples, as a driver setting of the player would.
static SDL_GLContext pt_GL_CreateContext(SDL_Window* window)
{
	const char* samples = getenv("PLAYTEST_MSAA");
	if (samples && atoi(samples) > 0) {
		SDL_GL_SetAttribute(SDL_GL_MULTISAMPLEBUFFERS, 1);
		SDL_GL_SetAttribute(SDL_GL_MULTISAMPLESAMPLES, atoi(samples));
	}
	return SDL_GL_CreateContext(window);
}
INTERPOSE(pt_GL_CreateContext, SDL_GL_CreateContext);

static void pt_ShowWindow(SDL_Window* w) { note_blocked("SDL_ShowWindow"); (void)w; }
INTERPOSE(pt_ShowWindow, SDL_ShowWindow);
static void pt_RaiseWindow(SDL_Window* w) { note_blocked("SDL_RaiseWindow"); (void)w; }
INTERPOSE(pt_RaiseWindow, SDL_RaiseWindow);
static void pt_MaximizeWindow(SDL_Window* w) { note_blocked("SDL_MaximizeWindow"); (void)w; }
INTERPOSE(pt_MaximizeWindow, SDL_MaximizeWindow);
static void pt_MinimizeWindow(SDL_Window* w) { note_blocked("SDL_MinimizeWindow"); (void)w; }
INTERPOSE(pt_MinimizeWindow, SDL_MinimizeWindow);
static void pt_RestoreWindow(SDL_Window* w) { note_blocked("SDL_RestoreWindow"); (void)w; }
INTERPOSE(pt_RestoreWindow, SDL_RestoreWindow);
static int pt_SetWindowFullscreen(SDL_Window* w, Uint32 flags) { note_blocked("SDL_SetWindowFullscreen"); (void)w; (void)flags; return 0; }
INTERPOSE(pt_SetWindowFullscreen, SDL_SetWindowFullscreen);
static void pt_SetWindowAlwaysOnTop(SDL_Window* w, SDL_bool on) { note_blocked("SDL_SetWindowAlwaysOnTop"); (void)w; (void)on; }
INTERPOSE(pt_SetWindowAlwaysOnTop, SDL_SetWindowAlwaysOnTop);
static int pt_SetWindowInputFocus(SDL_Window* w) { note_blocked("SDL_SetWindowInputFocus"); (void)w; return 0; }
INTERPOSE(pt_SetWindowInputFocus, SDL_SetWindowInputFocus);
static int pt_FlashWindow(SDL_Window* w, SDL_FlashOperation op) { note_blocked("SDL_FlashWindow"); (void)w; (void)op; return 0; }
INTERPOSE(pt_FlashWindow, SDL_FlashWindow);
static void pt_SetWindowGrab(SDL_Window* w, SDL_bool on) { (void)w; (void)on; }
INTERPOSE(pt_SetWindowGrab, SDL_SetWindowGrab);
static void pt_SetWindowKeyboardGrab(SDL_Window* w, SDL_bool on) { (void)w; (void)on; }
INTERPOSE(pt_SetWindowKeyboardGrab, SDL_SetWindowKeyboardGrab);
static void pt_SetWindowMouseGrab(SDL_Window* w, SDL_bool on) { (void)w; (void)on; }
INTERPOSE(pt_SetWindowMouseGrab, SDL_SetWindowMouseGrab);

// The game sees a normal window that is shown and has the focus.
static Uint32 pt_GetWindowFlags(SDL_Window* w)
{
	const Uint32 flags = SDL_GetWindowFlags(w);
	return (flags & ~(Uint32)(SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED)) | SDL_WINDOW_SHOWN | SDL_WINDOW_INPUT_FOCUS
	     | SDL_WINDOW_MOUSE_FOCUS;
}
INTERPOSE(pt_GetWindowFlags, SDL_GetWindowFlags);
static SDL_Window* pt_GetKeyboardFocus(void) { return gWindow; }
INTERPOSE(pt_GetKeyboardFocus, SDL_GetKeyboardFocus);
static SDL_Window* pt_GetMouseFocus(void) { return gWindow; }
INTERPOSE(pt_GetMouseFocus, SDL_GetMouseFocus);

static int pt_ShowMessageBox(const SDL_MessageBoxData* data, int* button)
{
	fprintf(stderr, "[playtest] blocked message box: %s: %s\n", data && data->title ? data->title : "?",
	        data && data->message ? data->message : "?");
	if (button) *button = -1;
	return 0;
}
INTERPOSE(pt_ShowMessageBox, SDL_ShowMessageBox);
static int pt_ShowSimpleMessageBox(Uint32 flags, const char* title, const char* message, SDL_Window* w)
{
	(void)flags; (void)w;
	fprintf(stderr, "[playtest] blocked message box: %s: %s\n", title ? title : "?", message ? message : "?");
	return 0;
}
INTERPOSE(pt_ShowSimpleMessageBox, SDL_ShowSimpleMessageBox);
static int pt_OpenURL(const char* url) { fprintf(stderr, "[playtest] blocked opening %s\n", url ? url : "?"); return -1; }
INTERPOSE(pt_OpenURL, SDL_OpenURL);

// The clipboard belongs to the person at the Mac.
static char gClipboard[4096];
static int pt_SetClipboardText(const char* text) { strlcpy(gClipboard, text ? text : "", sizeof(gClipboard)); return 0; }
INTERPOSE(pt_SetClipboardText, SDL_SetClipboardText);
static char* pt_GetClipboardText(void) { return SDL_strdup(gClipboard); }
INTERPOSE(pt_GetClipboardText, SDL_GetClipboardText);
static SDL_bool pt_HasClipboardText(void) { return gClipboard[0] ? SDL_TRUE : SDL_FALSE; }
INTERPOSE(pt_HasClipboardText, SDL_HasClipboardText);

// System calls behind SDL, for every library in the process.
static CGError pt_CGWarp(CGPoint p) { (void)p; return kCGErrorSuccess; }
INTERPOSE(pt_CGWarp, CGWarpMouseCursorPosition);
static CGError pt_CGAssociate(boolean_t on) { (void)on; return kCGErrorSuccess; }
INTERPOSE(pt_CGAssociate, CGAssociateMouseAndMouseCursorPosition);
static CGError pt_CGHideCursor(CGDirectDisplayID d) { (void)d; return kCGErrorSuccess; }
INTERPOSE(pt_CGHideCursor, CGDisplayHideCursor);
static CGError pt_CGMoveCursor(CGDirectDisplayID d, CGPoint p) { (void)d; (void)p; return kCGErrorSuccess; }
INTERPOSE(pt_CGMoveCursor, CGDisplayMoveCursorToPoint);
static CGError pt_CGSetDisplayMode(CGDirectDisplayID d, CGDisplayModeRef m, CFDictionaryRef o) { (void)d; (void)m; (void)o; return kCGErrorFailure; }
INTERPOSE(pt_CGSetDisplayMode, CGDisplaySetDisplayMode);
static void pt_CGEventPost(CGEventTapLocation tap, CGEventRef event) { (void)tap; (void)event; }
INTERPOSE(pt_CGEventPost, CGEventPost);
static void pt_NSBeep(void) { }
INTERPOSE(pt_NSBeep, NSBeep);

// No other program: file dialogs (osascript), the crash window of the
// launcher and relaunches all go through these.
static int pt_system(const char* command)
{
	if (!command) return 0;
	fprintf(stderr, "[playtest] blocked system(%s)\n", command);
	return 127 << 8;
}
INTERPOSE(pt_system, system);
static FILE* pt_popen(const char* command, const char* mode)
{
	(void)mode;
	fprintf(stderr, "[playtest] blocked popen(%s)\n", command ? command : "?");
	errno = EPERM;
	return NULL;
}
INTERPOSE(pt_popen, popen);
static int pt_posix_spawn(pid_t* pid, const char* path, const posix_spawn_file_actions_t* fa, const posix_spawnattr_t* attr,
                          char* const argv[], char* const envp[])
{
	(void)pid; (void)fa; (void)attr; (void)argv; (void)envp;
	fprintf(stderr, "[playtest] blocked posix_spawn(%s)\n", path ? path : "?");
	return EPERM;
}
INTERPOSE(pt_posix_spawn, posix_spawn);
INTERPOSE(pt_posix_spawn, posix_spawnp);
static pid_t pt_fork(void)
{
	fprintf(stderr, "[playtest] blocked fork\n");
	errno = EPERM;
	return -1;
}
INTERPOSE(pt_fork, fork);

// AppKit below SDL. A window that is asked to the screen in spite of the
// interposed SDL calls stops the run: a guard above has a hole.
static void swizzle(Class cls, SEL selector, IMP replacement)
{
	Method method = class_getInstanceMethod(cls, selector);
	if (method) class_replaceMethod(cls, selector, replacement, method_getTypeEncoding(method));
}
static void (*gOrderWindow)(id, SEL, NSWindowOrderingMode, NSInteger);
static void guard_orderWindow(id self, SEL sel, NSWindowOrderingMode mode, NSInteger other)
{
	if (mode != NSWindowOut) trip("F2", kExitWindow, "a window was ordered on screen");
	gOrderWindow(self, sel, mode, other);
}
static void guard_orderFront(id self, SEL sel, id sender)
{
	(void)self; (void)sender;
	trip("F2", kExitWindow, sel_getName(sel));
}
static void guard_orderFrontRegardless(id self, SEL sel) { guard_orderFront(self, sel, nil); }
static void guard_setIsVisible(id self, SEL sel, BOOL visible)
{
	(void)self; (void)sel;
	if (visible) trip("F2", kExitWindow, "setIsVisible:YES");
}
static void guard_activateIgnoring(id self, SEL sel, BOOL flag) { (void)self; (void)sel; (void)flag; note_blocked("NSApp activation"); }
static void guard_activate(id self, SEL sel) { (void)self; (void)sel; note_blocked("NSApp activation"); }
static BOOL guard_setActivationPolicy(id self, SEL sel, NSApplicationActivationPolicy policy)
{
	(void)self; (void)sel;
	if (policy != NSApplicationActivationPolicyProhibited) note_blocked("NSApp activation policy");
	return YES;
}
static NSInteger guard_requestAttention(id self, SEL sel, NSInteger type) { (void)self; (void)sel; (void)type; return 0; }
static NSInteger guard_runModal(id self, SEL sel) { (void)self; (void)sel; note_blocked("a modal panel"); return NSModalResponseCancel; }

static void install_window_guards(void)
{
	Class window = [NSWindow class], app = [NSApplication class];
	gOrderWindow = (void (*)(id, SEL, NSWindowOrderingMode, NSInteger))class_getMethodImplementation(window, @selector(orderWindow:relativeTo:));
	swizzle(window, @selector(orderWindow:relativeTo:), (IMP)guard_orderWindow);
	swizzle(window, @selector(orderFront:), (IMP)guard_orderFront);
	swizzle(window, @selector(makeKeyAndOrderFront:), (IMP)guard_orderFront);
	swizzle(window, @selector(orderFrontRegardless), (IMP)guard_orderFrontRegardless);
	swizzle(window, @selector(setIsVisible:), (IMP)guard_setIsVisible);
	swizzle(app, @selector(activateIgnoringOtherApps:), (IMP)guard_activateIgnoring);
	swizzle(app, NSSelectorFromString(@"activate"), (IMP)guard_activate);
	swizzle(app, @selector(setActivationPolicy:), (IMP)guard_setActivationPolicy);
	swizzle(app, @selector(requestUserAttention:), (IMP)guard_requestAttention);
	swizzle([NSAlert class], @selector(runModal), (IMP)guard_runModal);
	swizzle([NSSavePanel class], @selector(runModal), (IMP)guard_runModal);
}

// Independent of the guards: ask AppKit what is on screen.
static void check_hidden(void)
{
	if (!NSApp) return;
	@autoreleasepool {
		for (NSWindow* window in [NSApp windows]) {
			if ([window isVisible]) trip("F2", kExitWindow, "a window is visible");
		}
		if ([NSApp isActive]) trip("F2", kExitWindow, "the game became the active application");
	}
}

// ---------------------------------------------------------------------------
// Clock. In virtual mode the game thread's sleeps advance the clock instead of
// waiting, so a frame is exactly one frame of game time however slow the
// machine is, and the same script gives the same run. PLAYTEST_SPEED limits
// how much faster than real time the game may go (0: no limit).
// ---------------------------------------------------------------------------

extern int64_t cxx_steady_now(void) __asm("__ZNSt3__16chrono12steady_clock3nowEv");
extern void cxx_sleep_for(const int64_t* ns) __asm("__ZNSt3__111this_thread9sleep_forERKNS_6chrono8durationIxNS_5ratioILl1ELl1000000000EEEEE");

static bool gVirtual;
static double gSpeed = 1.0;
static _Atomic int64_t gVirtualNow;
static int64_t gPaceReal, gPaceVirtual;
static int64_t gLastSwapVirtual;
static int gSwapInterval;
static double gRefresh = 60.0;
static uintptr_t gGameText, gGameTextEnd;
static _Thread_local unsigned tClockReads;
static _Thread_local int64_t tClockSeen;

static int64_t real_now(void) { return (int64_t)clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW); }
static bool from_game(const void* caller) { return (uintptr_t)caller >= gGameText && (uintptr_t)caller < gGameTextEnd; }

static void real_sleep(int64_t ns)
{
	if (ns <= 0) return;
	struct timespec wait = { ns / 1000000000, ns % 1000000000 };
	while (nanosleep(&wait, &wait) != 0 && errno == EINTR) { }
}

static void pace(void)
{
	if (gSpeed <= 0.0) return;
	const int64_t now    = real_now();
	const int64_t target = gPaceReal + (int64_t)((double)(gVirtualNow - gPaceVirtual) / gSpeed);
	if (target > now) {
		real_sleep(target - now);
	} else if (now - target > 50000000) {
		gPaceReal    = now; // the machine is slower than the game: slow motion, no catching up
		gPaceVirtual = gVirtualNow;
	}
}

static int64_t virtual_now(void)
{
	const int64_t now = gVirtualNow;
	if (tClockSeen != now) {
		tClockSeen  = now;
		tClockReads = 0;
	} else if (++tClockReads > 5000) {
		return atomic_fetch_add(&gVirtualNow, 10000) + 10000; // a loop waits for the clock without sleeping
	}
	return now;
}

static int64_t pt_steady_now(void)
{
	if (!gVirtual || !from_game(__builtin_return_address(0))) return cxx_steady_now();
	return virtual_now();
}
INTERPOSE(pt_steady_now, cxx_steady_now);

static void game_sleep(int64_t ns)
{
	if (ns <= 0) return;
	if (pthread_main_np()) {
		atomic_fetch_add(&gVirtualNow, ns);
		pace();
		return;
	}
	// Other threads really wait. When the game thread stood still meanwhile
	// (it may be waiting for this thread), time passes here.
	const int64_t before = gVirtualNow;
	real_sleep(ns);
	int64_t expected = before;
	atomic_compare_exchange_strong(&gVirtualNow, &expected, before + ns);
}
static void pt_sleep_for(const int64_t* ns)
{
	if (!gVirtual || !from_game(__builtin_return_address(0))) cxx_sleep_for(ns);
	else game_sleep(*ns);
}
INTERPOSE(pt_sleep_for, cxx_sleep_for);
static int pt_sched_yield(void)
{
	if (gVirtual && pthread_main_np() && from_game(__builtin_return_address(0))) atomic_fetch_add(&gVirtualNow, 50000);
	return sched_yield();
}
INTERPOSE(pt_sched_yield, sched_yield);
static void pt_Delay(Uint32 ms) { if (gVirtual) game_sleep((int64_t)ms * 1000000); else SDL_Delay(ms); }
INTERPOSE(pt_Delay, SDL_Delay);

static int64_t gTicksStart;
static Uint32 pt_GetTicks(void) { return gVirtual ? (Uint32)((virtual_now() - gTicksStart) / 1000000) : SDL_GetTicks(); }
INTERPOSE(pt_GetTicks, SDL_GetTicks);
static Uint64 pt_GetTicks64(void) { return gVirtual ? (Uint64)((virtual_now() - gTicksStart) / 1000000) : SDL_GetTicks64(); }
INTERPOSE(pt_GetTicks64, SDL_GetTicks64);
static Uint64 pt_GetPerformanceCounter(void) { return gVirtual ? (Uint64)virtual_now() : SDL_GetPerformanceCounter(); }
INTERPOSE(pt_GetPerformanceCounter, SDL_GetPerformanceCounter);
static Uint64 pt_GetPerformanceFrequency(void) { return gVirtual ? 1000000000ull : SDL_GetPerformanceFrequency(); }
INTERPOSE(pt_GetPerformanceFrequency, SDL_GetPerformanceFrequency);

// The display of the Mac must not decide how a run goes.
static int pt_GL_SetSwapInterval(int interval) { gSwapInterval = interval; return SDL_GL_SetSwapInterval(0); }
INTERPOSE(pt_GL_SetSwapInterval, SDL_GL_SetSwapInterval);
static int pt_GL_GetSwapInterval(void) { return gSwapInterval; }
INTERPOSE(pt_GL_GetSwapInterval, SDL_GL_GetSwapInterval);
static int pt_GetCurrentDisplayMode(int display, SDL_DisplayMode* mode)
{
	const int result = SDL_GetCurrentDisplayMode(display, mode);
	if (result == 0 && mode && gVirtual) mode->refresh_rate = (int)(gRefresh + 0.5);
	return result;
}
INTERPOSE(pt_GetCurrentDisplayMode, SDL_GetCurrentDisplayMode);
static int pt_GetDesktopDisplayMode(int display, SDL_DisplayMode* mode)
{
	const int result = SDL_GetDesktopDisplayMode(display, mode);
	if (result == 0 && mode && gVirtual) mode->refresh_rate = (int)(gRefresh + 0.5);
	return result;
}
INTERPOSE(pt_GetDesktopDisplayMode, SDL_GetDesktopDisplayMode);

static void clock_on_swap(void)
{
	if (!gVirtual) return;
	if (gSwapInterval != 0) {
		// The game leaves its pacing to vsync: wait for the next refresh.
		const int64_t period = (int64_t)(1e9 / gRefresh) * (gSwapInterval > 0 ? gSwapInterval : 1);
		if (gVirtualNow < gLastSwapVirtual + period) gVirtualNow = gLastSwapVirtual + period;
		pace();
	} else if (gVirtualNow == gLastSwapVirtual) {
		atomic_fetch_add(&gVirtualNow, 1000000); // unpaced frames still take time
	}
	gLastSwapVirtual = gVirtualNow;
}

// ---------------------------------------------------------------------------
// Input. The game sees the devices of the script and nothing else: SDL's
// joystick code is never started, and real key and mouse events are dropped.
// ---------------------------------------------------------------------------

#define MAX_PADS 4
typedef struct {
	bool connected;
	int opened;
	Uint32 buttons;
	Sint16 axis[SDL_CONTROLLER_AXIS_MAX];
} Pad;
static Pad gPads[MAX_PADS];
static int gPadType = SDL_CONTROLLER_TYPE_XBOX360;
static const char* gPadName = "Playtest Controller";
static Uint16 gPadVendor = 0x045e, gPadProduct = 0x028e;

static Uint8 gKeys[SDL_NUM_SCANCODES];
static SDL_Keymod gMods = KMOD_NONE;
static int gMouseX = -1, gMouseY = -1, gMouseRelX, gMouseRelY;
static Uint32 gMouseButtons;
static SDL_bool gRelativeMouse = SDL_FALSE;
static int gCursorShown = SDL_ENABLE;

#define EVENT_CAP 256
static SDL_Event gEvents[EVENT_CAP];
static unsigned gEventHead, gEventTail;

static Uint32 event_time(void) { return pt_GetTicks(); }
static Uint32 window_id(void) { return gWindow ? SDL_GetWindowID(gWindow) : 0; }

static void push_event(SDL_Event event)
{
	if (gEventTail - gEventHead == EVENT_CAP) gEventHead++;
	event.common.timestamp = event_time();
	gEvents[gEventTail++ % EVENT_CAP] = event;
}

static bool is_input_event(Uint32 type)
{
	return (type >= SDL_KEYDOWN && type < SDL_CLIPBOARDUPDATE) || type == SDL_DROPFILE || type == SDL_DROPTEXT
	    || type == SDL_DROPBEGIN || type == SDL_DROPCOMPLETE || type == SDL_CLIPBOARDUPDATE || type == SDL_SENSORUPDATE
	    || type == SDL_AUDIODEVICEADDED || type == SDL_AUDIODEVICEREMOVED;
}

static int pt_PollEvent(SDL_Event* event)
{
	if (gEventHead != gEventTail) {
		if (event) *event = gEvents[gEventHead++ % EVENT_CAP];
		return 1;
	}
	SDL_Event real;
	while (SDL_PollEvent(&real)) {
		if (is_input_event(real.type)) continue;
		if (real.type == SDL_WINDOWEVENT) {
			const Uint8 kind = real.window.event;
			if (kind != SDL_WINDOWEVENT_RESIZED && kind != SDL_WINDOWEVENT_SIZE_CHANGED) continue;
		}
		if (event) *event = real;
		return 1;
	}
	return 0;
}
INTERPOSE(pt_PollEvent, SDL_PollEvent);
static int pt_WaitEventTimeout(SDL_Event* event, int timeout)
{
	if (pt_PollEvent(event)) return 1;
	pt_Delay(timeout > 0 && timeout < 10 ? (Uint32)timeout : 10);
	return pt_PollEvent(event);
}
INTERPOSE(pt_WaitEventTimeout, SDL_WaitEventTimeout);
static int pt_WaitEvent(SDL_Event* event)
{
	while (!pt_WaitEventTimeout(event, 10)) { }
	return 1;
}
INTERPOSE(pt_WaitEvent, SDL_WaitEvent);

static const Uint8* pt_GetKeyboardState(int* count) { if (count) *count = SDL_NUM_SCANCODES; return gKeys; }
INTERPOSE(pt_GetKeyboardState, SDL_GetKeyboardState);
static SDL_Keymod pt_GetModState(void) { return gMods; }
INTERPOSE(pt_GetModState, SDL_GetModState);

static Uint32 pt_GetMouseState(int* x, int* y) { if (x) *x = gMouseX; if (y) *y = gMouseY; return gMouseButtons; }
INTERPOSE(pt_GetMouseState, SDL_GetMouseState);
INTERPOSE(pt_GetMouseState, SDL_GetGlobalMouseState);
static Uint32 pt_GetRelativeMouseState(int* x, int* y)
{
	if (x) *x = gMouseRelX;
	if (y) *y = gMouseRelY;
	gMouseRelX = gMouseRelY = 0;
	return gMouseButtons;
}
INTERPOSE(pt_GetRelativeMouseState, SDL_GetRelativeMouseState);
static void pt_WarpMouseInWindow(SDL_Window* w, int x, int y) { (void)w; gMouseX = x; gMouseY = y; }
INTERPOSE(pt_WarpMouseInWindow, SDL_WarpMouseInWindow);
static int pt_WarpMouseGlobal(int x, int y) { (void)x; (void)y; return 0; }
INTERPOSE(pt_WarpMouseGlobal, SDL_WarpMouseGlobal);
static int pt_SetRelativeMouseMode(SDL_bool on) { gRelativeMouse = on; return 0; }
INTERPOSE(pt_SetRelativeMouseMode, SDL_SetRelativeMouseMode);
static SDL_bool pt_GetRelativeMouseMode(void) { return gRelativeMouse; }
INTERPOSE(pt_GetRelativeMouseMode, SDL_GetRelativeMouseMode);
static int pt_CaptureMouse(SDL_bool on) { (void)on; return 0; }
INTERPOSE(pt_CaptureMouse, SDL_CaptureMouse);
static int pt_ShowCursor(int toggle)
{
	const int before = gCursorShown;
	if (toggle != SDL_QUERY) gCursorShown = toggle ? SDL_ENABLE : SDL_DISABLE;
	return before;
}
INTERPOSE(pt_ShowCursor, SDL_ShowCursor);
static void pt_SetCursor(SDL_Cursor* cursor) { (void)cursor; }
INTERPOSE(pt_SetCursor, SDL_SetCursor);
static void pt_StartTextInput(void) { }
INTERPOSE(pt_StartTextInput, SDL_StartTextInput);

// Controllers. The handles are addresses of our own table; no SDL function
// that would look inside a handle is left without a replacement here.
static int pad_index(const void* handle)
{
	for (int i = 0; i < MAX_PADS; i++) if (handle == &gPads[i]) return i;
	return -1;
}
static int device_to_pad(int device)
{
	for (int i = 0; i < MAX_PADS; i++) if (gPads[i].connected && device-- == 0) return i;
	return -1;
}
static int pt_NumJoysticks(void)
{
	int n = 0;
	for (int i = 0; i < MAX_PADS; i++) n += gPads[i].connected;
	return n;
}
INTERPOSE(pt_NumJoysticks, SDL_NumJoysticks);
static SDL_bool pt_IsGameController(int device) { return device_to_pad(device) >= 0 ? SDL_TRUE : SDL_FALSE; }
INTERPOSE(pt_IsGameController, SDL_IsGameController);
static SDL_GameController* pt_GameControllerOpen(int device)
{
	const int i = device_to_pad(device);
	if (i < 0) return NULL;
	gPads[i].opened++;
	return (SDL_GameController*)&gPads[i];
}
INTERPOSE(pt_GameControllerOpen, SDL_GameControllerOpen);
static SDL_Joystick* pt_JoystickOpen(int device) { return (SDL_Joystick*)pt_GameControllerOpen(device); }
INTERPOSE(pt_JoystickOpen, SDL_JoystickOpen);
static void pt_GameControllerClose(SDL_GameController* c) { const int i = pad_index(c); if (i >= 0 && gPads[i].opened > 0) gPads[i].opened--; }
INTERPOSE(pt_GameControllerClose, SDL_GameControllerClose);
static void pt_JoystickClose(SDL_Joystick* j) { pt_GameControllerClose((SDL_GameController*)j); }
INTERPOSE(pt_JoystickClose, SDL_JoystickClose);
static SDL_GameController* pt_GameControllerFromInstanceID(SDL_JoystickID id)
{
	return id >= 0 && id < MAX_PADS && gPads[id].connected && gPads[id].opened ? (SDL_GameController*)&gPads[id] : NULL;
}
INTERPOSE(pt_GameControllerFromInstanceID, SDL_GameControllerFromInstanceID);
static SDL_Joystick* pt_JoystickFromInstanceID(SDL_JoystickID id) { return (SDL_Joystick*)pt_GameControllerFromInstanceID(id); }
INTERPOSE(pt_JoystickFromInstanceID, SDL_JoystickFromInstanceID);
static SDL_Joystick* pt_GameControllerGetJoystick(SDL_GameController* c) { return (SDL_Joystick*)c; }
INTERPOSE(pt_GameControllerGetJoystick, SDL_GameControllerGetJoystick);
static SDL_JoystickID pt_JoystickInstanceID(SDL_Joystick* j) { return pad_index(j); }
INTERPOSE(pt_JoystickInstanceID, SDL_JoystickInstanceID);
static SDL_JoystickID pt_JoystickGetDeviceInstanceID(int device) { return device_to_pad(device); }
INTERPOSE(pt_JoystickGetDeviceInstanceID, SDL_JoystickGetDeviceInstanceID);
static Sint16 pt_GameControllerGetAxis(SDL_GameController* c, SDL_GameControllerAxis axis)
{
	const int i = pad_index(c);
	return i >= 0 && gPads[i].connected && axis >= 0 && axis < SDL_CONTROLLER_AXIS_MAX ? gPads[i].axis[axis] : 0;
}
INTERPOSE(pt_GameControllerGetAxis, SDL_GameControllerGetAxis);
static Uint8 pt_GameControllerGetButton(SDL_GameController* c, SDL_GameControllerButton button)
{
	const int i = pad_index(c);
	return i >= 0 && gPads[i].connected && button >= 0 && button < 32 ? (gPads[i].buttons >> button) & 1 : 0;
}
INTERPOSE(pt_GameControllerGetButton, SDL_GameControllerGetButton);
static Sint16 pt_JoystickGetAxis(SDL_Joystick* j, int axis) { return pt_GameControllerGetAxis((SDL_GameController*)j, (SDL_GameControllerAxis)axis); }
INTERPOSE(pt_JoystickGetAxis, SDL_JoystickGetAxis);
static Uint8 pt_JoystickGetButton(SDL_Joystick* j, int button) { return pt_GameControllerGetButton((SDL_GameController*)j, (SDL_GameControllerButton)button); }
INTERPOSE(pt_JoystickGetButton, SDL_JoystickGetButton);
static const char* pt_GameControllerName(SDL_GameController* c) { return pad_index(c) >= 0 ? gPadName : NULL; }
INTERPOSE(pt_GameControllerName, SDL_GameControllerName);
static const char* pt_JoystickName(SDL_Joystick* j) { return pad_index(j) >= 0 ? gPadName : NULL; }
INTERPOSE(pt_JoystickName, SDL_JoystickName);
static const char* pt_NameForIndex(int device) { return device_to_pad(device) >= 0 ? gPadName : NULL; }
INTERPOSE(pt_NameForIndex, SDL_GameControllerNameForIndex);
INTERPOSE(pt_NameForIndex, SDL_JoystickNameForIndex);
static SDL_GameControllerType pt_GameControllerGetType(SDL_GameController* c) { return pad_index(c) >= 0 ? (SDL_GameControllerType)gPadType : SDL_CONTROLLER_TYPE_UNKNOWN; }
INTERPOSE(pt_GameControllerGetType, SDL_GameControllerGetType);
static SDL_GameControllerType pt_GameControllerTypeForIndex(int device) { return device_to_pad(device) >= 0 ? (SDL_GameControllerType)gPadType : SDL_CONTROLLER_TYPE_UNKNOWN; }
INTERPOSE(pt_GameControllerTypeForIndex, SDL_GameControllerTypeForIndex);
static Uint16 pt_GameControllerGetVendor(SDL_GameController* c) { return pad_index(c) >= 0 ? gPadVendor : 0; }
INTERPOSE(pt_GameControllerGetVendor, SDL_GameControllerGetVendor);
static Uint16 pt_GameControllerGetProduct(SDL_GameController* c) { return pad_index(c) >= 0 ? gPadProduct : 0; }
INTERPOSE(pt_GameControllerGetProduct, SDL_GameControllerGetProduct);
static Uint16 pt_JoystickGetDeviceVendor(int device) { return device_to_pad(device) >= 0 ? gPadVendor : 0; }
INTERPOSE(pt_JoystickGetDeviceVendor, SDL_JoystickGetDeviceVendor);
static Uint16 pt_JoystickGetDeviceProduct(int device) { return device_to_pad(device) >= 0 ? gPadProduct : 0; }
INTERPOSE(pt_JoystickGetDeviceProduct, SDL_JoystickGetDeviceProduct);
static SDL_JoystickGUID pad_guid(void)
{
	SDL_JoystickGUID guid;
	memset(&guid, 0, sizeof(guid));
	guid.data[0] = 0x03; // USB
	guid.data[4] = (Uint8)gPadVendor;
	guid.data[5] = (Uint8)(gPadVendor >> 8);
	guid.data[8] = (Uint8)gPadProduct;
	guid.data[9] = (Uint8)(gPadProduct >> 8);
	return guid;
}
static SDL_JoystickGUID pt_JoystickGetDeviceGUID(int device) { (void)device; return pad_guid(); }
INTERPOSE(pt_JoystickGetDeviceGUID, SDL_JoystickGetDeviceGUID);
static SDL_JoystickGUID pt_JoystickGetGUID(SDL_Joystick* j) { (void)j; return pad_guid(); }
INTERPOSE(pt_JoystickGetGUID, SDL_JoystickGetGUID);
static SDL_bool pt_GameControllerGetAttached(SDL_GameController* c) { const int i = pad_index(c); return i >= 0 && gPads[i].connected ? SDL_TRUE : SDL_FALSE; }
INTERPOSE(pt_GameControllerGetAttached, SDL_GameControllerGetAttached);
static SDL_bool pt_JoystickGetAttached(SDL_Joystick* j) { return pt_GameControllerGetAttached((SDL_GameController*)j); }
INTERPOSE(pt_JoystickGetAttached, SDL_JoystickGetAttached);
static SDL_bool pt_GameControllerHasSensor(SDL_GameController* c, SDL_SensorType t) { (void)c; (void)t; return SDL_FALSE; }
INTERPOSE(pt_GameControllerHasSensor, SDL_GameControllerHasSensor);
static int pt_GameControllerSetSensorEnabled(SDL_GameController* c, SDL_SensorType t, SDL_bool on) { (void)c; (void)t; (void)on; return -1; }
INTERPOSE(pt_GameControllerSetSensorEnabled, SDL_GameControllerSetSensorEnabled);
static int pt_GameControllerGetSensorData(SDL_GameController* c, SDL_SensorType t, float* data, int n) { (void)c; (void)t; (void)data; (void)n; return -1; }
INTERPOSE(pt_GameControllerGetSensorData, SDL_GameControllerGetSensorData);
static unsigned gRumbles;
static int pt_GameControllerRumble(SDL_GameController* c, Uint16 low, Uint16 high, Uint32 ms) { (void)c; (void)ms; if (low || high) gRumbles++; return 0; }
INTERPOSE(pt_GameControllerRumble, SDL_GameControllerRumble);
static int pt_JoystickRumble(SDL_Joystick* j, Uint16 low, Uint16 high, Uint32 ms) { return pt_GameControllerRumble((SDL_GameController*)j, low, high, ms); }
INTERPOSE(pt_JoystickRumble, SDL_JoystickRumble);
static SDL_bool pt_GameControllerHasRumble(SDL_GameController* c) { return pad_index(c) >= 0 ? SDL_TRUE : SDL_FALSE; }
INTERPOSE(pt_GameControllerHasRumble, SDL_GameControllerHasRumble);
static SDL_bool pt_GameControllerHasLED(SDL_GameController* c) { (void)c; return SDL_FALSE; }
INTERPOSE(pt_GameControllerHasLED, SDL_GameControllerHasLED);
static int pt_GameControllerSetLED(SDL_GameController* c, Uint8 r, Uint8 g, Uint8 b) { (void)c; (void)r; (void)g; (void)b; return -1; }
INTERPOSE(pt_GameControllerSetLED, SDL_GameControllerSetLED);
static void pt_ControllerUpdate(void) { }
INTERPOSE(pt_ControllerUpdate, SDL_GameControllerUpdate);
INTERPOSE(pt_ControllerUpdate, SDL_JoystickUpdate);

// SDL never starts its joystick, sensor and haptic code, but the game is told
// that it did.
#define DEVICE_SUBSYSTEMS (SDL_INIT_JOYSTICK | SDL_INIT_GAMECONTROLLER | SDL_INIT_HAPTIC | SDL_INIT_SENSOR)
static Uint32 gClaimedSubsystems;
static void check_audio_driver(const char* where);
static int pt_InitSubSystem(Uint32 flags)
{
	gClaimedSubsystems |= flags & DEVICE_SUBSYSTEMS;
	flags &= ~(Uint32)DEVICE_SUBSYSTEMS;
	const int result = flags ? SDL_InitSubSystem(flags) : 0;
	if (result == 0 && (flags & SDL_INIT_AUDIO)) check_audio_driver("SDL_INIT_AUDIO");
	return result;
}
INTERPOSE(pt_InitSubSystem, SDL_InitSubSystem);
static int pt_Init(Uint32 flags) { return pt_InitSubSystem(flags); }
INTERPOSE(pt_Init, SDL_Init);
static Uint32 pt_WasInit(Uint32 flags)
{
	const Uint32 all = SDL_WasInit(0) | gClaimedSubsystems;
	return flags ? all & flags : all;
}
INTERPOSE(pt_WasInit, SDL_WasInit);
static void pt_QuitSubSystem(Uint32 flags)
{
	gClaimedSubsystems &= ~(flags & DEVICE_SUBSYSTEMS);
	flags &= ~(Uint32)DEVICE_SUBSYSTEMS;
	if (flags) SDL_QuitSubSystem(flags);
}
INTERPOSE(pt_QuitSubSystem, SDL_QuitSubSystem);

// ---------------------------------------------------------------------------
// Audio. Two walls: SDL must use its dummy driver, or the run stops (F1), and
// no library may start a CoreAudio stream. In virtual mode the devices are
// played by the virtual clock, because the games use the length of the audio
// queue as a clock.
// ---------------------------------------------------------------------------

static void check_audio_driver(const char* where)
{
	const char* driver = SDL_GetCurrentAudioDriver();
	if (driver && strcmp(driver, "dummy") == 0) return;
	char detail[160];
	snprintf(detail, sizeof(detail), "audio driver is '%s', not 'dummy' (%s)", driver ? driver : "none", where);
	trip("F1", kExitAudio, detail);
}

static OSStatus deny_sound(const char* what)
{
	trip("F1", kExitAudio, what);
	return -1;
}
static OSStatus pt_AudioQueueStart(AudioQueueRef q, const AudioTimeStamp* t) { (void)q; (void)t; return deny_sound("AudioQueueStart"); }
INTERPOSE(pt_AudioQueueStart, AudioQueueStart);
static OSStatus pt_AudioOutputUnitStart(AudioUnit u) { (void)u; return deny_sound("AudioOutputUnitStart"); }
INTERPOSE(pt_AudioOutputUnitStart, AudioOutputUnitStart);
static OSStatus pt_AudioDeviceStart(AudioObjectID d, AudioDeviceIOProcID p) { (void)d; (void)p; return deny_sound("AudioDeviceStart"); }
INTERPOSE(pt_AudioDeviceStart, AudioDeviceStart);
static void pt_AudioServicesPlaySystemSound(SystemSoundID s) { (void)s; }
INTERPOSE(pt_AudioServicesPlaySystemSound, AudioServicesPlaySystemSound);
INTERPOSE(pt_AudioServicesPlaySystemSound, AudioServicesPlayAlertSound);

#define MAX_AUDIO 8
#define AUDIO_ID_BASE 0x5000
typedef struct {
	bool open, playing;
	SDL_AudioSpec spec;
	double bytes_per_ns;
	double debt; // bytes the clock has asked for and the device has not taken
	int64_t clock;
	Uint32 queued;
	Uint8* buffer;
} Audio;
static Audio gAudio[MAX_AUDIO];
static pthread_mutex_t gAudioLock;

static Audio* audio_of(SDL_AudioDeviceID id) { return id >= AUDIO_ID_BASE && id < AUDIO_ID_BASE + MAX_AUDIO && gAudio[id - AUDIO_ID_BASE].open ? &gAudio[id - AUDIO_ID_BASE] : NULL; }

static SDL_AudioDeviceID pt_OpenAudioDevice(const char* name, int capture, const SDL_AudioSpec* want, SDL_AudioSpec* have, int changes)
{
	check_audio_driver("SDL_OpenAudioDevice");
	if (!gVirtual || capture) return SDL_OpenAudioDevice(name, capture, want, have, changes);
	for (int i = 0; i < MAX_AUDIO; i++) {
		if (gAudio[i].open) continue;
		Audio* a = &gAudio[i];
		memset(a, 0, sizeof(*a));
		a->open         = true;
		a->spec         = *want;
		a->spec.silence = SDL_AUDIO_ISSIGNED(want->format) ? 0 : 0x80;
		if (!a->spec.samples) a->spec.samples = 1024;
		a->spec.size    = (Uint32)a->spec.samples * a->spec.channels * (SDL_AUDIO_BITSIZE(a->spec.format) / 8);
		a->bytes_per_ns = (double)a->spec.freq * a->spec.channels * (SDL_AUDIO_BITSIZE(a->spec.format) / 8) / 1e9;
		a->clock        = gVirtualNow;
		a->buffer       = malloc(a->spec.size);
		if (have) *have = a->spec;
		return (SDL_AudioDeviceID)(AUDIO_ID_BASE + i);
	}
	return 0;
}
INTERPOSE(pt_OpenAudioDevice, SDL_OpenAudioDevice);
static int pt_OpenAudio(SDL_AudioSpec* want, SDL_AudioSpec* have) { check_audio_driver("SDL_OpenAudio"); return SDL_OpenAudio(want, have); }
INTERPOSE(pt_OpenAudio, SDL_OpenAudio);
static void pt_CloseAudioDevice(SDL_AudioDeviceID id)
{
	Audio* a = audio_of(id);
	if (!a) { if (id && id < AUDIO_ID_BASE) SDL_CloseAudioDevice(id); return; }
	pthread_mutex_lock(&gAudioLock);
	free(a->buffer);
	memset(a, 0, sizeof(*a));
	pthread_mutex_unlock(&gAudioLock);
}
INTERPOSE(pt_CloseAudioDevice, SDL_CloseAudioDevice);
static void pt_PauseAudioDevice(SDL_AudioDeviceID id, int pause)
{
	Audio* a = audio_of(id);
	if (!a) { if (id < AUDIO_ID_BASE) SDL_PauseAudioDevice(id, pause); return; }
	pthread_mutex_lock(&gAudioLock);
	a->playing = !pause;
	a->clock   = gVirtualNow;
	pthread_mutex_unlock(&gAudioLock);
}
INTERPOSE(pt_PauseAudioDevice, SDL_PauseAudioDevice);
static SDL_AudioStatus pt_GetAudioDeviceStatus(SDL_AudioDeviceID id)
{
	Audio* a = audio_of(id);
	if (!a) return id < AUDIO_ID_BASE ? SDL_GetAudioDeviceStatus(id) : SDL_AUDIO_STOPPED;
	return a->playing ? SDL_AUDIO_PLAYING : SDL_AUDIO_PAUSED;
}
INTERPOSE(pt_GetAudioDeviceStatus, SDL_GetAudioDeviceStatus);
static void pt_LockAudioDevice(SDL_AudioDeviceID id) { if (id && id < AUDIO_ID_BASE) SDL_LockAudioDevice(id); else pthread_mutex_lock(&gAudioLock); }
INTERPOSE(pt_LockAudioDevice, SDL_LockAudioDevice);
static void pt_UnlockAudioDevice(SDL_AudioDeviceID id) { if (id && id < AUDIO_ID_BASE) SDL_UnlockAudioDevice(id); else pthread_mutex_unlock(&gAudioLock); }
INTERPOSE(pt_UnlockAudioDevice, SDL_UnlockAudioDevice);

// Plays every running device up to the virtual clock. A queue device only
// counts bytes. A callback device gets its callback on the game thread.
static void audio_run(bool callbacks)
{
	pthread_mutex_lock(&gAudioLock);
	const int64_t now = gVirtualNow;
	for (int i = 0; i < MAX_AUDIO; i++) {
		Audio* a = &gAudio[i];
		if (!a->open || !a->playing) continue;
		if (a->spec.callback && !callbacks) continue;
		a->debt += (double)(now - a->clock) * a->bytes_per_ns;
		a->clock = now;
		if (!a->spec.callback) {
			const Uint32 taken = a->debt >= a->queued ? a->queued : (Uint32)a->debt;
			a->queued -= taken;
			a->debt = a->queued ? a->debt - taken : 0; // an empty queue plays silence, no debt
			continue;
		}
		if (a->debt > a->spec.size * 16.0) a->debt = a->spec.size * 16.0;
		while (a->open && a->debt >= a->spec.size) {
			a->debt -= a->spec.size;
			a->spec.callback(a->spec.userdata, a->buffer, (int)a->spec.size);
		}
	}
	pthread_mutex_unlock(&gAudioLock);
}
static int pt_QueueAudio(SDL_AudioDeviceID id, const void* data, Uint32 bytes)
{
	Audio* a = audio_of(id);
	if (!a) return id < AUDIO_ID_BASE ? SDL_QueueAudio(id, data, bytes) : -1;
	audio_run(false);
	pthread_mutex_lock(&gAudioLock);
	a->queued += bytes;
	pthread_mutex_unlock(&gAudioLock);
	return 0;
}
INTERPOSE(pt_QueueAudio, SDL_QueueAudio);
static Uint32 pt_GetQueuedAudioSize(SDL_AudioDeviceID id)
{
	Audio* a = audio_of(id);
	if (!a) return id < AUDIO_ID_BASE ? SDL_GetQueuedAudioSize(id) : 0;
	audio_run(false);
	return a->queued;
}
INTERPOSE(pt_GetQueuedAudioSize, SDL_GetQueuedAudioSize);
static void pt_ClearQueuedAudio(SDL_AudioDeviceID id)
{
	Audio* a = audio_of(id);
	if (!a) { if (id < AUDIO_ID_BASE) SDL_ClearQueuedAudio(id); return; }
	pthread_mutex_lock(&gAudioLock);
	a->queued = 0;
	pthread_mutex_unlock(&gAudioLock);
}
INTERPOSE(pt_ClearQueuedAudio, SDL_ClearQueuedAudio);

// ---------------------------------------------------------------------------
// Picture. Reads the finished frame from the window's back buffer, scaled down
// on the GPU, and puts back every GL state it touched.
// ---------------------------------------------------------------------------

#define SAMPLE_W 64
#define SAMPLE_H 36
static Uint8 gSample[SAMPLE_W * SAMPLE_H * 4], gPrevSample[SAMPLE_W * SAMPLE_H * 4];
static unsigned gSampleCount, gSampleEvery = 6;
static double gLuma, gBusy, gDiff;
static bool gPictureOk;
static bool gFaultBlank, gFaultFreeze;

// Samples per pixel of the window itself, 0 for a normal window.
static int window_samples(void)
{
	GLint drawFbo, samples = 0;
	glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &drawFbo);
	glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
	glGetIntegerv(GL_SAMPLES, &samples);
	glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)drawFbo);
	return samples;
}

static bool grab(int width, int height, Uint8* rgba)
{
	int dw = 0, dh = 0;
	SDL_GL_GetDrawableSize(gWindow, &dw, &dh);
	if (dw <= 0 || dh <= 0) return false;
	GLint readFbo, drawFbo, renderbuffer, packBuffer, alignment, rowLength, skipRows, skipPixels, readBuffer;
	glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &readFbo);
	glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &drawFbo);
	glGetIntegerv(GL_RENDERBUFFER_BINDING, &renderbuffer);
	glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &packBuffer);
	glGetIntegerv(GL_PACK_ALIGNMENT, &alignment);
	glGetIntegerv(GL_PACK_ROW_LENGTH, &rowLength);
	glGetIntegerv(GL_PACK_SKIP_ROWS, &skipRows);
	glGetIntegerv(GL_PACK_SKIP_PIXELS, &skipPixels);
	const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST), srgb = glIsEnabled(GL_FRAMEBUFFER_SRGB);

	// GL refuses to scale while it resolves samples, so such a window is first resolved at its own size.
	const bool resolve = window_samples() > 0;
	GLuint fbo = 0, rbo = 0, flatFbo = 0, flatRbo = 0;
	glGenFramebuffers(1, &fbo);
	glGenRenderbuffers(1, &rbo);
	glBindRenderbuffer(GL_RENDERBUFFER, rbo);
	glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, width, height);
	glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo);
	glFramebufferRenderbuffer(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rbo);
	glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
	glGetIntegerv(GL_READ_BUFFER, &readBuffer);
	glReadBuffer(GL_BACK);
	bool ok = glCheckFramebufferStatus(GL_READ_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE
	       && glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
	glDisable(GL_SCISSOR_TEST);
	glDisable(GL_FRAMEBUFFER_SRGB);
	if (ok && resolve) {
		glGenFramebuffers(1, &flatFbo);
		glGenRenderbuffers(1, &flatRbo);
		glBindRenderbuffer(GL_RENDERBUFFER, flatRbo);
		glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, dw, dh);
		glBindFramebuffer(GL_DRAW_FRAMEBUFFER, flatFbo);
		glFramebufferRenderbuffer(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, flatRbo);
		ok = glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
		if (ok) glBlitFramebuffer(0, 0, dw, dh, 0, 0, dw, dh, GL_COLOR_BUFFER_BIT, GL_NEAREST);
	}
	if (ok) {
		glBindFramebuffer(GL_READ_FRAMEBUFFER, resolve ? flatFbo : 0);
		glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo);
		glBlitFramebuffer(0, 0, dw, dh, 0, 0, width, height, GL_COLOR_BUFFER_BIT, GL_LINEAR);
		glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
		glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
		glPixelStorei(GL_PACK_ALIGNMENT, 4);
		glPixelStorei(GL_PACK_ROW_LENGTH, 0);
		glPixelStorei(GL_PACK_SKIP_ROWS, 0);
		glPixelStorei(GL_PACK_SKIP_PIXELS, 0);
		glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
	}
	glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
	glReadBuffer((GLenum)readBuffer);
	glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)readFbo);
	glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)drawFbo);
	glBindRenderbuffer(GL_RENDERBUFFER, (GLuint)renderbuffer);
	glBindBuffer(GL_PIXEL_PACK_BUFFER, (GLuint)packBuffer);
	glPixelStorei(GL_PACK_ALIGNMENT, alignment);
	glPixelStorei(GL_PACK_ROW_LENGTH, rowLength);
	glPixelStorei(GL_PACK_SKIP_ROWS, skipRows);
	glPixelStorei(GL_PACK_SKIP_PIXELS, skipPixels);
	if (scissor) glEnable(GL_SCISSOR_TEST);
	if (srgb) glEnable(GL_FRAMEBUFFER_SRGB);
	glDeleteFramebuffers(1, &fbo);
	glDeleteRenderbuffers(1, &rbo);
	if (flatFbo) glDeleteFramebuffers(1, &flatFbo);
	if (flatRbo) glDeleteRenderbuffers(1, &flatRbo);
	return ok;
}

// luma: mean brightness, 0 to 255. busy: share of the samples that differ from
// the most common colour (0: one flat colour). diff: share that changed since
// the last sample.
static void sample_picture(void)
{
	memcpy(gPrevSample, gSample, sizeof(gSample));
	gPictureOk = grab(SAMPLE_W, SAMPLE_H, gSample);
	if (!gPictureOk) return;
	enum { kCount = SAMPLE_W * SAMPLE_H };
	static unsigned short histogram[4096];
	memset(histogram, 0, sizeof(histogram));
	double luma = 0;
	int changed = 0, best = 0;
	for (int i = 0; i < kCount; i++) {
		const Uint8* p = gSample + i * 4;
		const Uint8* q = gPrevSample + i * 4;
		luma += 0.299 * p[0] + 0.587 * p[1] + 0.114 * p[2];
		changed += abs(p[0] - q[0]) > 3 || abs(p[1] - q[1]) > 3 || abs(p[2] - q[2]) > 3;
		const int bin = (p[0] >> 4) << 8 | (p[1] >> 4) << 4 | p[2] >> 4;
		if (++histogram[bin] > histogram[best]) best = bin;
	}
	// The common colour is the mean of its bin, so a colour on a bin edge or
	// a faint gradient still counts as flat.
	int sum[3] = { 0, 0, 0 }, n = 0, busy = 0;
	for (int i = 0; i < kCount; i++) {
		const Uint8* p = gSample + i * 4;
		if (((p[0] >> 4) << 8 | (p[1] >> 4) << 4 | p[2] >> 4) != best) continue;
		for (int c = 0; c < 3; c++) sum[c] += p[c];
		n++;
	}
	for (int i = 0; i < kCount; i++) {
		const Uint8* p = gSample + i * 4;
		bool far = false;
		for (int c = 0; c < 3; c++) far = far || abs(p[c] - sum[c] / n) > 12;
		busy += far;
	}
	gLuma = luma / kCount;
	gBusy = (double)busy / kCount;
	gDiff = gSampleCount ? (double)changed / kCount : 1.0;
	gSampleCount++;
}

// "shot <id> <max width> <path>": the next finished frame as raw RGBA with an
// 8 byte size header; the runner turns it into a PNG.
static struct { int id, maxWidth; char path[900]; } gShot;
static void take_shot(void)
{
	int dw = 0, dh = 0;
	SDL_GL_GetDrawableSize(gWindow, &dw, &dh);
	Uint32 size[2] = { (Uint32)dw, (Uint32)dh };
	if (dw > gShot.maxWidth) {
		size[0] = (Uint32)gShot.maxWidth;
		size[1] = (Uint32)((double)dh * gShot.maxWidth / dw + 0.5);
	}
	Uint8* pixels = malloc((size_t)size[0] * size[1] * 4 + 4);
	bool ok = pixels && dw > 0 && grab((int)size[0], (int)size[1], pixels);
	if (ok) {
		FILE* file = fopen(gShot.path, "wb");
		ok = file && fwrite(size, sizeof(size), 1, file) == 1 && fwrite(pixels, (size_t)size[0] * 4, size[1], file) == size[1];
		if (file) fclose(file);
	}
	free(pixels);
	send_json("{\"shot\":%d,\"ok\":%s,\"w\":%u,\"h\":%u,\"frame\":%u}", gShot.id, ok ? "true" : "false", size[0], size[1], gFrame);
	gShot.id = 0;
}

// ---------------------------------------------------------------------------
// Control channel
// ---------------------------------------------------------------------------

static int (*gPluginTelemetry)(char*, size_t);
static int (*gPluginCommand)(const char*, char*, size_t);
static int gCredit = 1; // frames the runner has allowed; the first one is free
static int64_t gLastFrameReal;
static double gFps;
static volatile bool gWaiting; // the game thread waits for the runner
static struct { double picture, swap, plugin, wait; } gSpent; // real milliseconds since the start, for the verdict
static double real_ms(void) { return (double)real_now() / 1e6; }

static void set_key(int scancode, bool down)
{
	if (scancode <= 0 || scancode >= SDL_NUM_SCANCODES || gKeys[scancode] == down) return;
	gKeys[scancode] = down;
	SDL_Keymod bit = KMOD_NONE;
	switch (scancode) {
	case SDL_SCANCODE_LSHIFT: bit = KMOD_LSHIFT; break;
	case SDL_SCANCODE_RSHIFT: bit = KMOD_RSHIFT; break;
	case SDL_SCANCODE_LCTRL: bit = KMOD_LCTRL; break;
	case SDL_SCANCODE_RCTRL: bit = KMOD_RCTRL; break;
	case SDL_SCANCODE_LALT: bit = KMOD_LALT; break;
	case SDL_SCANCODE_RALT: bit = KMOD_RALT; break;
	case SDL_SCANCODE_LGUI: bit = KMOD_LGUI; break;
	case SDL_SCANCODE_RGUI: bit = KMOD_RGUI; break;
	default: break;
	}
	gMods = (SDL_Keymod)(down ? gMods | bit : gMods & ~bit);
	SDL_Event e = { .type = down ? SDL_KEYDOWN : SDL_KEYUP };
	e.key.windowID        = window_id();
	e.key.state           = down ? SDL_PRESSED : SDL_RELEASED;
	e.key.keysym.scancode = (SDL_Scancode)scancode;
	e.key.keysym.sym      = SDL_GetKeyFromScancode((SDL_Scancode)scancode);
	e.key.keysym.mod      = (Uint16)gMods;
	push_event(e);
}

static void set_pad(int index, Uint32 buttons, const int* axis)
{
	if (index < 0 || index >= MAX_PADS) return;
	Pad* pad = &gPads[index];
	for (int b = 0; b < SDL_CONTROLLER_BUTTON_MAX; b++) {
		if (((pad->buttons ^ buttons) >> b & 1) == 0) continue;
		const bool down = buttons >> b & 1;
		SDL_Event e = { .type = down ? SDL_CONTROLLERBUTTONDOWN : SDL_CONTROLLERBUTTONUP };
		e.cbutton.which  = index;
		e.cbutton.button = (Uint8)b;
		e.cbutton.state  = down ? SDL_PRESSED : SDL_RELEASED;
		if (pad->connected) push_event(e);
	}
	pad->buttons = buttons;
	for (int a = 0; a < SDL_CONTROLLER_AXIS_MAX; a++) {
		const Sint16 value = (Sint16)SDL_clamp(axis[a], -32768, 32767);
		if (pad->axis[a] == value) continue;
		pad->axis[a] = value;
		SDL_Event e = { .type = SDL_CONTROLLERAXISMOTION };
		e.caxis.which = index;
		e.caxis.axis  = (Uint8)a;
		e.caxis.value = value;
		if (pad->connected) push_event(e);
	}
}

static void connect_pads(int count, bool announce)
{
	for (int i = 0; i < MAX_PADS; i++) {
		const bool want = i < count;
		if (gPads[i].connected == want) continue;
		gPads[i].connected = want;
		if (!announce) continue;
		int device = 0;
		for (int k = 0; k < i; k++) device += gPads[k].connected;
		SDL_Event e = { .type = want ? SDL_JOYDEVICEADDED : SDL_JOYDEVICEREMOVED };
		e.jdevice.which = want ? device : i;
		push_event(e);
		e.type          = want ? SDL_CONTROLLERDEVICEADDED : SDL_CONTROLLERDEVICEREMOVED;
		e.cdevice.which = want ? device : i;
		push_event(e);
	}
}

static void set_mouse(int x, int y, Uint32 buttons)
{
	if (x != gMouseX || y != gMouseY) {
		SDL_Event e = { .type = SDL_MOUSEMOTION };
		e.motion.windowID = window_id();
		e.motion.state    = gMouseButtons;
		e.motion.x        = x;
		e.motion.y        = y;
		e.motion.xrel     = gMouseX < 0 ? 0 : x - gMouseX;
		e.motion.yrel     = gMouseY < 0 ? 0 : y - gMouseY;
		gMouseRelX += e.motion.xrel;
		gMouseRelY += e.motion.yrel;
		gMouseX = x;
		gMouseY = y;
		push_event(e);
	}
	for (int b = 1; b <= 5; b++) {
		const Uint32 mask = SDL_BUTTON(b);
		if (((gMouseButtons ^ buttons) & mask) == 0) continue;
		const bool down = (buttons & mask) != 0;
		SDL_Event e = { .type = down ? SDL_MOUSEBUTTONDOWN : SDL_MOUSEBUTTONUP };
		e.button.windowID = window_id();
		e.button.button   = (Uint8)b;
		e.button.state    = down ? SDL_PRESSED : SDL_RELEASED;
		e.button.clicks   = 1;
		e.button.x        = x;
		e.button.y        = y;
		gMouseButtons     = down ? gMouseButtons | mask : gMouseButtons & ~mask;
		push_event(e);
	}
}

static void plugin_command(int id, const char* command)
{
	static char reply[32768], escaped[65536], line[66000];
	reply[0] = 0;
	const int rc = gPluginCommand ? gPluginCommand(command, reply, sizeof(reply)) : PT_ERROR;
	if (!gPluginCommand) snprintf(reply, sizeof(reply), "no game plugin is loaded");
	reply[sizeof(reply) - 1] = 0;
	json_escape(escaped, sizeof(escaped), reply);
	const int n = snprintf(line, sizeof(line), "{\"reply\":%d,\"rc\":%d,\"text\":\"%s\"}\n", id, rc, escaped);
	send_line(line, (size_t)n);
}

// Faults for `playtest selftest`. Each makes the real failure happen in the
// running game; none can show a window or make a sound.
static void fault(const char* name)
{
	fprintf(stderr, "[playtest] provoked fault: %s\n", name);
	if (strcmp(name, "hang") == 0) {
		for (;;) pause();
	} else if (strcmp(name, "spin") == 0) {
		for (volatile unsigned n = 0;; n++) { }
	} else if (strcmp(name, "blank") == 0) {
		gFaultBlank = true;
	} else if (strcmp(name, "freeze") == 0) {
		gFaultFreeze = true;
	} else if (strcmp(name, "crash") == 0) {
		*(volatile int*)8 = 1;
	} else if (strcmp(name, "window") == 0) {
		[[[NSApp windows] firstObject] orderFrontRegardless]; // refused by the guard, which trips F2
	} else if (strcmp(name, "logspam") == 0) {
		for (int i = 0; i < 400; i++) printf("[playtest] the same line again\n");
	}
}

static void handle_line(char* line)
{
	int id = 0, n = 0, x = 0, y = 0, down = 0;
	unsigned buttons = 0;
	double number = 0;
	int axis[SDL_CONTROLLER_AXIS_MAX] = { 0 };
	if (sscanf(line, "go %d", &n) == 1) {
		gCredit += n;
	} else if (sscanf(line, "pad %d %u %d %d %d %d %d %d", &id, &buttons, &axis[0], &axis[1], &axis[2], &axis[3], &axis[4], &axis[5]) == 8) {
		set_pad(id, buttons, axis);
	} else if (sscanf(line, "key %d %d", &id, &down) == 2) {
		set_key(id, down != 0);
	} else if (sscanf(line, "mouse %d %d %u", &x, &y, &buttons) == 3) {
		set_mouse(x, y, buttons);
	} else if (sscanf(line, "wheel %d", &n) == 1) {
		SDL_Event e = { .type = SDL_MOUSEWHEEL };
		e.wheel.windowID = window_id();
		e.wheel.y        = n;
		push_event(e);
	} else if (strncmp(line, "text ", 5) == 0) {
		SDL_Event e = { .type = SDL_TEXTINPUT };
		e.text.windowID = window_id();
		strlcpy(e.text.text, line + 5, sizeof(e.text.text));
		push_event(e);
	} else if (sscanf(line, "pads %d", &n) == 1) {
		connect_pads(n, true);
	} else if (sscanf(line, "cmd %d %n", &id, &n) == 1 && n > 0) {
		plugin_command(id, line + n);
	} else if (sscanf(line, "shot %d %d %n", &id, &x, &n) == 2 && n > 0) {
		gShot.id       = id;
		gShot.maxWidth = x;
		strlcpy(gShot.path, line + n, sizeof(gShot.path));
	} else if (sscanf(line, "speed %lf", &number) == 1) {
		gSpeed       = number;
		gPaceReal    = real_now();
		gPaceVirtual = gVirtualNow;
	} else if (sscanf(line, "sample %d", &n) == 1) {
		gSampleEvery = n > 0 ? (unsigned)n : 1;
	} else if (strcmp(line, "quit") == 0) {
		SDL_Event e = { .type = SDL_QUIT };
		push_event(e);
	} else if (strncmp(line, "fault ", 6) == 0) {
		fault(line + 6);
	} else {
		fprintf(stderr, "[playtest] unknown line from the runner: %s\n", line);
	}
}

// Reads runner lines. Blocks until the runner has allowed another frame, so
// every decision of a script belongs to an exact frame.
static void run_channel(void)
{
	static char buffer[65536];
	static size_t used;
	for (;;) {
		char* newline;
		while ((newline = memchr(buffer, '\n', used)) != NULL) {
			*newline = 0;
			char line[8192];
			strlcpy(line, buffer, sizeof(line));
			const size_t taken = (size_t)(newline - buffer) + 1;
			memmove(buffer, buffer + taken, used - taken);
			used -= taken;
			handle_line(line);
		}
		if (gCredit > 0) {
			struct pollfd ready = { gFd, POLLIN, 0 };
			if (poll(&ready, 1, 0) <= 0) return;
		}
		if (used == sizeof(buffer)) used = 0;
		const double before = real_ms();
		gWaiting = true;
		const ssize_t n = read(gFd, buffer + used, sizeof(buffer) - used);
		gWaiting = false;
		gSpent.wait += real_ms() - before;
		if (n < 0 && errno == EINTR) continue;
		if (n <= 0) _exit(kExitRunnerGone);
		used += (size_t)n;
	}
}

// ---------------------------------------------------------------------------
// Frame callback
// ---------------------------------------------------------------------------

static bool gStarted;
static unsigned gSwapEvery = 10;
static char gPluginPath[1024];
static int64_t gStartReal;

// The plugin is loaded at the first frame: the game's globals exist by then.
static void start_run(void)
{
	gStarted = true;
	if (gPluginPath[0]) {
		void* plugin = dlopen(gPluginPath, RTLD_NOW | RTLD_LOCAL);
		if (!plugin) trip("setup", kExitSetup, dlerror());
		gPluginTelemetry = (int (*)(char*, size_t))dlsym(plugin, "pt_telemetry");
		gPluginCommand   = (int (*)(const char*, char*, size_t))dlsym(plugin, "pt_command");
		if (!gPluginTelemetry || !gPluginCommand) trip("setup", kExitSetup, "the plugin lacks pt_telemetry or pt_command");
	}
	int w = 0, h = 0, dw = 0, dh = 0;
	SDL_GetWindowSize(gWindow, &w, &h);
	SDL_GL_GetDrawableSize(gWindow, &dw, &dh);
	send_json("{\"start\":1,\"w\":%d,\"h\":%d,\"dw\":%d,\"dh\":%d,\"samples\":%d,\"renderer\":\"%s\"}", w, h, dw, dh, window_samples(), (const char*)glGetString(GL_RENDERER));
}

static void present(SDL_Window* window)
{
	gFrame++;
	if (gFaultBlank) {
		GLint fbo;
		GLfloat color[4];
		GLboolean mask[4];
		const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
		glGetBooleanv(GL_COLOR_WRITEMASK, mask);
		glDisable(GL_SCISSOR_TEST);
		glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
		glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &fbo);
		glGetFloatv(GL_COLOR_CLEAR_VALUE, color);
		glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
		glClearColor(0, 0, 0, 1);
		glClear(GL_COLOR_BUFFER_BIT);
		glClearColor(color[0], color[1], color[2], color[3]);
		glColorMask(mask[0], mask[1], mask[2], mask[3]);
		if (scissor) glEnable(GL_SCISSOR_TEST);
		glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)fbo);
	}
	double before = real_ms();
	if (gFrame % gSampleEvery == 1 || gSampleEvery == 1) sample_picture();
	if (gShot.id) take_shot();
	gSpent.picture += real_ms() - before;
	before = real_ms();
	// Nobody sees the window, and the window server makes a real swap wait. One in gSwapEvery is enough to
	// keep the driver's frame boundaries; the others only hand the commands to the GPU.
	if (gFrame % gSwapEvery == 0) SDL_GL_SwapWindow(window);
	else glFlush();
	gSpent.swap += real_ms() - before;
	clock_on_swap();
	if (gVirtual) audio_run(true);
	if (gFrame % 30 == 1) check_hidden();

	const int64_t now = real_now();
	if (gLastFrameReal) {
		const double seconds = (double)(now - gLastFrameReal) / 1e9;
		gFps = gFps > 0 ? gFps * 0.9 + 0.1 / (seconds > 0.0001 ? seconds : 0.0001) : 1.0 / (seconds > 0.0001 ? seconds : 0.0001);
	}
	gLastFrameReal = now;

	static char state[32768], line[33500];
	before     = real_ms();
	int length = gPluginTelemetry ? gPluginTelemetry(state, sizeof(state)) : 0;
	gSpent.plugin += real_ms() - before;
	if (length <= 0 || length >= (int)sizeof(state)) length = snprintf(state, sizeof(state), "null");
	const double clock = gVirtual ? (double)(gVirtualNow - gTicksStart) / 1e9 : (double)(now - gStartReal) / 1e9;
	const int n = snprintf(line, sizeof(line),
	                       "{\"f\":%u,\"clock\":%.4f,\"real\":%.3f,\"fps\":%.1f,\"pic\":{\"ok\":%s,\"n\":%u,\"luma\":%.1f,\"busy\":%.4f,\"diff\":%.4f},\"rumble\":%u,\"spent\":[%.0f,%.0f,%.0f,%.0f],\"st\":%.*s}\n",
	                       gFrame, clock, (double)(now - gStartReal) / 1e9, gFps, gPictureOk ? "true" : "false", gSampleCount, gLuma, gBusy,
	                       gDiff, gRumbles, gSpent.picture, gSpent.swap, gSpent.plugin, gSpent.wait, length, state);
	send_line(line, (size_t)n);
	gCredit--;
	run_channel();
}

static void pt_GL_SwapWindow(SDL_Window* window)
{
	gWindow = window;
	if (gFd < 0) { SDL_GL_SwapWindow(window); return; }
	if (!gStarted) start_run();
	do present(window); while (gFaultFreeze); // the fault: frames go on, the game's own loop stands still
}
INTERPOSE(pt_GL_SwapWindow, SDL_GL_SwapWindow);

// ---------------------------------------------------------------------------
// Crash report. The games install no handler on macOS, and the system's crash
// reporter must not put a dialog on the screen.
// ---------------------------------------------------------------------------

static const int kFatal[] = { SIGSEGV, SIGBUS, SIGABRT, SIGILL, SIGFPE, SIGTRAP };
static struct sigaction gGameHandlers[32];
static char gCrashPath[1100];
static volatile sig_atomic_t gCrashing;

static bool is_fatal(int sig)
{
	for (size_t i = 0; i < sizeof(kFatal) / sizeof(kFatal[0]); i++) if (kFatal[i] == sig) return true;
	return false;
}

static void crash_handler(int sig, siginfo_t* info, void* context)
{
	if (gCrashing) _exit(kExitCrash);
	gCrashing = 1;
	alarm(10); // a report that hangs must not keep the process
	void* frames[64];
	int count = backtrace(frames, 64);
	uintptr_t pc = 0;
#if defined(__arm64__)
	pc = (uintptr_t)__darwin_arm_thread_state64_get_pc(((ucontext_t*)context)->uc_mcontext->__ss);
#elif defined(__x86_64__)
	pc = (uintptr_t)((ucontext_t*)context)->uc_mcontext->__ss.__rip;
#endif
	const int file = open(gCrashPath, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	const int outs[2] = { STDERR_FILENO, file };
	for (int i = 0; i < 2; i++) {
		if (outs[i] < 0) continue;
		dprintf(outs[i], "\n=== [playtest] CRASH: signal %d (%s) at frame %u, faulting address %p ===\n", sig, strsignal(sig), gFrame, info ? info->si_addr : NULL);
		dprintf(outs[i], "game text = 0x%lx\npc 0x%lx\n", (unsigned long)gGameText, (unsigned long)pc);
		for (int k = 0; k < count; k++) dprintf(outs[i], "frame %d 0x%lx\n", k, (unsigned long)(uintptr_t)frames[k]);
		dprintf(outs[i], "=== end backtrace ===\n");
	}
	if (file >= 0) close(file);
	const struct sigaction* game = &gGameHandlers[sig];
	if (game->sa_flags & SA_SIGINFO) {
		if (game->sa_sigaction) game->sa_sigaction(sig, info, context); // its own report, if it has one
	} else if (game->sa_handler != SIG_DFL && game->sa_handler != SIG_IGN) {
		game->sa_handler(sig);
	}
	fflush(stdout);
	_exit(kExitCrash);
}

static int pt_sigaction(int sig, const struct sigaction* action, struct sigaction* old)
{
	if (!is_fatal(sig)) return sigaction(sig, action, old);
	if (old) *old = gGameHandlers[sig];
	if (action) gGameHandlers[sig] = *action;
	return 0;
}
INTERPOSE(pt_sigaction, sigaction);
typedef void (*SignalHandler)(int);
static SignalHandler pt_signal(int sig, SignalHandler handler)
{
	if (!is_fatal(sig)) return signal(sig, handler);
	SignalHandler before = gGameHandlers[sig].sa_flags & SA_SIGINFO ? SIG_DFL : gGameHandlers[sig].sa_handler;
	memset(&gGameHandlers[sig], 0, sizeof(gGameHandlers[sig]));
	gGameHandlers[sig].sa_handler = handler;
	return before;
}
INTERPOSE(pt_signal, signal);
static int pt_raise(int sig)
{
	if (gCrashing && is_fatal(sig)) _exit(kExitCrash);
	return raise(sig);
}
INTERPOSE(pt_raise, raise);

// ---------------------------------------------------------------------------
// Start-up
// ---------------------------------------------------------------------------

static thread_t gMainThread;
static double gWallLimit = 300.0;
static pid_t gParent;

// Beats ten times a second beside the game thread. The runner counts beats, not
// seconds, to judge a missing frame: on a starved machine this thread starves
// too. It also ends the game when the runner is gone or the wall limit passed.
static void* heartbeat(void* unused)
{
	(void)unused;
	pthread_setname_np("playtest heartbeat");
	for (unsigned beat = 1;; beat++) {
		real_sleep(100000000);
		if (getppid() != gParent) _exit(kExitRunnerGone);
		if ((double)(real_now() - gStartReal) / 1e9 > gWallLimit) trip("F9", kExitWallLimit, "wall-clock limit of the core");
		thread_basic_info_data_t info;
		mach_msg_type_number_t size = THREAD_BASIC_INFO_COUNT;
		double cpu = 0;
		int state = 0;
		if (thread_info(gMainThread, THREAD_BASIC_INFO, (thread_info_t)&info, &size) == KERN_SUCCESS) {
			cpu   = info.user_time.seconds + info.system_time.seconds + (info.user_time.microseconds + info.system_time.microseconds) / 1e6;
			state = info.run_state;
		}
		send_json("{\"beat\":%u,\"frame\":%u,\"cpu\":%.3f,\"state\":%d,\"waiting\":%s}", beat, gFrame, cpu, state, gWaiting ? "true" : "false");
	}
	return NULL;
}

static const char* env(const char* name, const char* fallback) { const char* v = getenv(name); return v && v[0] ? v : fallback; }

// The kernel refuses writes outside the run folder and all network traffic.
static void enter_sandbox(void)
{
	char profile[4096];
	snprintf(profile, sizeof(profile),
	         "(version 1)(allow default)"
	         "(deny file-write*)"
	         "(allow file-write* (subpath \"%s\") (subpath \"/dev\") (subpath \"/private/var/folders\"))"
	         "(deny network*)(allow network* (local unix-socket))"
	         "(deny process-fork)(deny process-exec*)",
	         gRunDir);
	char* error = NULL;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
	if (sandbox_init(profile, 0, &error) != 0) {
		char detail[600];
		snprintf(detail, sizeof(detail), "sandbox: %s", error ? error : "?");
		trip("setup", kExitSetup, detail);
	}
#pragma clang diagnostic pop
}

__attribute__((constructor)) static void playtest_core_start(void)
{
	gStartReal = real_now();
	unsetenv("DYLD_INSERT_LIBRARIES");
	setenv("SDL_MAC_BACKGROUND_APP", "1", 1);
	setenv("SDL_VIDEO_ALLOW_SCREENSAVER", "1", 1); // do not keep the display awake

	// Not image 0: with DYLD_INSERT_LIBRARIES that is this dylib.
	for (uint32_t i = 0; i < _dyld_image_count(); i++) {
		const struct mach_header_64* header = (const struct mach_header_64*)_dyld_get_image_header(i);
		if (header->filetype != MH_EXECUTE) continue;
		unsigned long size = 0;
		gGameText    = (uintptr_t)getsegmentdata(header, "__TEXT", &size);
		gGameTextEnd = gGameText + size;
		break;
	}

	pthread_mutexattr_t recursive;
	pthread_mutexattr_init(&recursive);
	pthread_mutexattr_settype(&recursive, PTHREAD_MUTEX_RECURSIVE);
	pthread_mutex_init(&gAudioLock, &recursive);

	install_window_guards();

	// Without a runner the guards still hold, but nothing drives the game, so
	// it may not run at all.
	const char* fd = getenv("PLAYTEST_FD");
	if (!fd) {
		fprintf(stderr, "[playtest] PLAYTEST_FD is not set: start games with playtest.py\n");
		_exit(kExitSetup);
	}
	gFd = atoi(fd);
	fcntl(gFd, F_SETFD, FD_CLOEXEC);
	int one = 1;
	setsockopt(gFd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));

	strlcpy(gRunDir, env("PLAYTEST_RUN_DIR", ""), sizeof(gRunDir));
	strlcpy(gPluginPath, env("PLAYTEST_PLUGIN", ""), sizeof(gPluginPath));
	snprintf(gCrashPath, sizeof(gCrashPath), "%s/crash.txt", gRunDir);
	if (gRunDir[0] != '/') trip("setup", kExitSetup, "PLAYTEST_RUN_DIR is not set");
	gWallLimit = atof(env("PLAYTEST_WALL_LIMIT", "300"));
	if (!(gWallLimit > 0 && gWallLimit <= 300)) gWallLimit = 300;
	gVirtual     = strcmp(env("PLAYTEST_CLOCK", "virtual"), "real") != 0;
	gSpeed       = atof(env("PLAYTEST_SPEED", "1"));
	gRefresh     = atof(env("PLAYTEST_REFRESH", "60"));
	if (!(gRefresh >= 20 && gRefresh <= 1000)) gRefresh = 60;
	gVirtualNow  = 1000000000000; // the same start in every run: clock-seeded random numbers repeat
	gTicksStart  = gVirtualNow;
	gPaceVirtual = gVirtualNow;
	gPaceReal    = gStartReal;
	gSwapEvery   = (unsigned)atoi(env("PLAYTEST_SWAP_EVERY", "10"));
	if (gSwapEvery < 1) gSwapEvery = 1;
	gPadType     = atoi(env("PLAYTEST_PAD_TYPE", "1"));
	gPadVendor   = (Uint16)strtol(env("PLAYTEST_PAD_VENDOR", "045e"), NULL, 16);
	gPadProduct  = (Uint16)strtol(env("PLAYTEST_PAD_PRODUCT", "028e"), NULL, 16);
	gPadName     = strdup(env("PLAYTEST_PAD_NAME", "Playtest Controller"));
	connect_pads(atoi(env("PLAYTEST_PADS", "1")), false);

	if (!getenv("PLAYTEST_NO_SANDBOX")) enter_sandbox();

	static char crashStack[256 * 1024]; // a stack overflow leaves no room on the game's own stack
	const stack_t alternate = { .ss_sp = crashStack, .ss_size = sizeof(crashStack), .ss_flags = 0 };
	sigaltstack(&alternate, NULL);
	struct sigaction action;
	memset(&action, 0, sizeof(action));
	action.sa_sigaction = crash_handler;
	action.sa_flags     = SA_SIGINFO | SA_NODEFER | SA_ONSTACK;
	for (size_t i = 0; i < sizeof(kFatal) / sizeof(kFatal[0]); i++) sigaction(kFatal[i], &action, NULL);

	// App Nap would stretch the timers of a hidden background process.
	static __attribute__((unused)) id activity;
	activity = [[NSProcessInfo processInfo] beginActivityWithOptions:NSActivityUserInitiatedAllowingIdleSystemSleep | NSActivityLatencyCritical
	                                                          reason:@"playtest"];
	pthread_set_qos_class_self_np(QOS_CLASS_USER_INITIATED, 0);

	gParent     = getppid();
	gMainThread = mach_thread_self();
	pthread_t thread;
	pthread_attr_t attributes;
	pthread_attr_init(&attributes);
	pthread_attr_set_qos_class_np(&attributes, QOS_CLASS_USER_INITIATED, 0);
	pthread_create(&thread, &attributes, heartbeat, NULL);
	send_json("{\"hello\":1,\"pid\":%d,\"abi\":%d,\"virtual\":%s}", getpid(), PT_PLUGIN_ABI, gVirtual ? "true" : "false");
}
