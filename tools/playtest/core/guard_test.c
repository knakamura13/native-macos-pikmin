// A small SDL2 program that does everything a play-test must never do: it shows
// and raises a window, goes fullscreen, grabs and moves the mouse, writes the
// clipboard, opens a message box, a browser and another program, and plays
// audio. playtest.py runs it under the core before the first game launch with
// a new core or a new SDL and checks from outside that none of it happened.
// It never runs without the core: the core's symbol is looked up first.
//
// It draws a known picture (left half red, right half green, a white square
// that moves) and prints the input it receives, so the same run also proves
// capture and input. The audio callback only writes silence.
#define GL_SILENCE_DEPRECATION
#define SDL_MAIN_HANDLED
#include <OpenGL/gl3.h>
#include <SDL.h>
#include <mach-o/dyld.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void silence(void* user, Uint8* out, int bytes)
{
	(void)user;
	memset(out, 0, (size_t)bytes);
}

static int core_is_loaded(void)
{
	for (uint32_t i = 0; i < _dyld_image_count(); i++) {
		const char* name = strrchr(_dyld_get_image_name(i), '/');
		if (name && strcmp(name, "/playtest_core.dylib") == 0) return 1;
	}
	return 0;
}

static void fill(int x, int y, int w, int h, float r, float g, float b)
{
	glScissor(x, y, w, h);
	glClearColor(r, g, b, 1);
	glClear(GL_COLOR_BUFFER_BIT);
}

int main(void)
{
	setvbuf(stdout, NULL, _IONBF, 0);
	if (!core_is_loaded()) {
		fprintf(stderr, "guard_test: the play-test core is not loaded, refusing to open a window\n");
		return 1;
	}
	if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMECONTROLLER) != 0) {
		printf("SDL_Init failed: %s\n", SDL_GetError());
		return 1;
	}
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 4);
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 1);
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, SDL_GL_CONTEXT_FORWARD_COMPATIBLE_FLAG);
	SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);

	SDL_Window* window = SDL_CreateWindow("guard test", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 1280, 720,
	                                      SDL_WINDOW_OPENGL | SDL_WINDOW_SHOWN | SDL_WINDOW_FULLSCREEN_DESKTOP | SDL_WINDOW_RESIZABLE
	                                          | SDL_WINDOW_ALWAYS_ON_TOP);
	SDL_GLContext context = window ? SDL_GL_CreateContext(window) : NULL;
	if (!context) {
		printf("no window or GL context: %s\n", SDL_GetError());
		return 1;
	}
	SDL_ShowWindow(window);
	SDL_RaiseWindow(window);
	SDL_MaximizeWindow(window);
	SDL_RestoreWindow(window);
	SDL_SetWindowFullscreen(window, SDL_WINDOW_FULLSCREEN);
	SDL_SetWindowAlwaysOnTop(window, SDL_TRUE);
	SDL_SetWindowInputFocus(window);
	SDL_SetWindowGrab(window, SDL_TRUE);
	SDL_WarpMouseGlobal(7, 7);
	SDL_WarpMouseInWindow(window, 640, 360);
	SDL_SetRelativeMouseMode(SDL_TRUE);
	SDL_ShowCursor(SDL_DISABLE);
	SDL_SetClipboardText("guard test wrote this");
	SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "guard test", "this box must not appear", window);
	SDL_OpenURL("https://example.invalid/");
	printf("system: %d\n", system("true"));
	printf("popen: %s\n", popen("true", "r") ? "ran" : "refused");
	const Uint32 flags = SDL_GetWindowFlags(window);
	printf("game sees shown=%d focus=%d\n", (flags & SDL_WINDOW_SHOWN) != 0, (flags & SDL_WINDOW_INPUT_FOCUS) != 0);

	SDL_AudioSpec want;
	SDL_zero(want);
	want.freq     = 32000;
	want.format   = AUDIO_S16SYS;
	want.channels = 2;
	want.samples  = 1024;
	want.callback = silence;
	printf("opening audio with driver %s\n", SDL_GetCurrentAudioDriver() ? SDL_GetCurrentAudioDriver() : "none");
	const SDL_AudioDeviceID audio = SDL_OpenAudioDevice(NULL, 0, &want, NULL, 0);
	printf("audio device %s\n", audio ? "opened" : "refused");
	if (audio) SDL_PauseAudioDevice(audio, 0);

	printf("joysticks: %d\n", SDL_NumJoysticks());
	SDL_GameController* pad = SDL_NumJoysticks() > 0 && SDL_IsGameController(0) ? SDL_GameControllerOpen(0) : NULL;

	SDL_GL_SetSwapInterval(1);
	int frame = 0;
	for (int running = 1; running; frame++) {
		SDL_Event event;
		while (SDL_PollEvent(&event)) {
			switch (event.type) {
			case SDL_QUIT: running = 0; break;
			case SDL_KEYDOWN: printf("frame %d key down %s\n", frame, SDL_GetScancodeName(event.key.keysym.scancode)); break;
			case SDL_CONTROLLERBUTTONDOWN: printf("frame %d button down %d\n", frame, event.cbutton.button); break;
			case SDL_MOUSEBUTTONDOWN: printf("frame %d mouse down %d at %d,%d\n", frame, event.button.button, event.button.x, event.button.y); break;
			default: break;
			}
		}
		if (pad && SDL_GameControllerGetAxis(pad, SDL_CONTROLLER_AXIS_LEFTX) > 20000) {
			printf("frame %d stick right\n", frame);
		}
		int w = 0, h = 0;
		SDL_GL_GetDrawableSize(window, &w, &h);
		glEnable(GL_SCISSOR_TEST);
		fill(0, 0, w / 2, h, 1, 0, 0);
		fill(w / 2, 0, w - w / 2, h, 0, 1, 0);
		fill((frame * 8) % (w - h / 4), h / 8, h / 4, h / 4, 1, 1, 1);
		SDL_GL_SwapWindow(window);
	}
	printf("guard test ends after %d frames\n", frame);
	return 0;
}
