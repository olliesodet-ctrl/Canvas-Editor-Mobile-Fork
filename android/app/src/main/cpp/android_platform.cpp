// Everything Android-specific: window and OpenGL ES context (standing in for GLFW), touch input
// (standing in for imgui_impl_glfw) and the program entry point.
#include <EGL/egl.h>
#include <GLFW/glfw3.h>
#include <android/log.h>
#include <android_native_app_glue.h>
#include <fcntl.h>
#include <signal.h>
#include <unistd.h>

#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

#include "Application.h"
#include "IO.h"
#include "ImGui/imgui.h"
#include "ImGui/imgui_impl_glfw.h"

int canvas_main(int argc, char** argv);
extern MikuMikuWorld::Application app;

struct GLFWwindow
{
	bool shouldClose{ false };
	void* userPointer{ nullptr };
	GLFWwindowclosefun onClose{ nullptr };
	GLFWframebuffersizefun onFramebufferSize{ nullptr };
};
struct GLFWmonitor {};

namespace
{
	android_app* android = nullptr;
	GLFWwindow window;
	GLFWmonitor monitor;
	GLFWmonitor* monitors[] = { &monitor };
	GLFWvidmode videoMode{ 1920, 1080, 8, 8, 8, 60 };

	EGLDisplay display = EGL_NO_DISPLAY;
	EGLSurface surface = EGL_NO_SURFACE;
	EGLContext context = EGL_NO_CONTEXT;
	EGLConfig eglConfig{};
	int swapInterval = 1;
	bool resumed = false;
	bool focused = false;
	bool editorRunning = false;
	const char* lastError = nullptr;

	// ---- touch -> mouse ----------------------------------------------------------------------
	// one finger: tap = click, drag = drag, hold = right click
	// two fingers: drag = scroll, pinch = zoom (Ctrl + wheel)
	enum class Touch { None, Waiting, Dragging, TwoFingers, Ignore };
	Touch touch = Touch::None;
	float startX = 0, startY = 0, lastMidY = 0, lastMidX = 0, lastSpread = 0;
	double touchStart = 0;

	double now()
	{
		static const auto start = std::chrono::steady_clock::now();
		return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
	}

	float uiScale()
	{
		const int density = AConfiguration_getDensity(android->config);
		// a little under Android's own scale: the editor was designed for large screens
		return density > 0 && density < 1000 ? density / 160.0f * 0.7f : 1.5f;
	}

	ImGuiIO& mouse()
	{
		ImGuiIO& io = ImGui::GetIO();
		io.AddMouseSourceEvent(ImGuiMouseSource_TouchScreen);
		return io;
	}

	int32_t onInput(android_app*, AInputEvent* event)
	{
		if (!ImGui::GetCurrentContext())
			return 0;

		if (AInputEvent_getType(event) == AINPUT_EVENT_TYPE_KEY)
		{
			// Back asks the editor to close, so unsaved changes are not lost
			if (AKeyEvent_getKeyCode(event) != AKEYCODE_BACK)
				return 0;
			if (AKeyEvent_getAction(event) == AKEY_EVENT_ACTION_UP)
			{
				window.shouldClose = true;
				if (window.onClose)
					window.onClose(&window);
			}
			return 1;
		}
		if (AInputEvent_getType(event) != AINPUT_EVENT_TYPE_MOTION)
			return 0;

		const int action = AMotionEvent_getAction(event) & AMOTION_EVENT_ACTION_MASK;
		const size_t count = AMotionEvent_getPointerCount(event);
		const float x = AMotionEvent_getX(event, 0), y = AMotionEvent_getY(event, 0);
		float midX = x, midY = y, spread = 0;
		if (count > 1)
		{
			const float x2 = AMotionEvent_getX(event, 1), y2 = AMotionEvent_getY(event, 1);
			midX = (x + x2) / 2;
			midY = (y + y2) / 2;
			spread = std::hypot(x2 - x, y2 - y);
		}

		switch (action)
		{
		case AMOTION_EVENT_ACTION_DOWN:
			touch = Touch::Waiting;
			startX = x;
			startY = y;
			touchStart = now();
			mouse().AddMousePosEvent(x, y);
			break;

		case AMOTION_EVENT_ACTION_POINTER_DOWN:
			if (touch == Touch::Dragging)
				mouse().AddMouseButtonEvent(0, false);
			touch = Touch::TwoFingers;
			lastMidX = midX;
			lastMidY = midY;
			lastSpread = spread;
			mouse().AddMousePosEvent(midX, midY);
			break;

		case AMOTION_EVENT_ACTION_MOVE:
			if (touch == Touch::Waiting && std::hypot(x - startX, y - startY) > 8 * uiScale())
			{
				mouse().AddMouseButtonEvent(0, true);
				touch = Touch::Dragging;
			}
			if (touch == Touch::Dragging)
				mouse().AddMousePosEvent(x, y);
			else if (touch == Touch::TwoFingers && count > 1)
			{
				const float step = 40 * uiScale();
				const float zoom = (spread - lastSpread) / step;
				if (std::fabs(spread - lastSpread) > std::fabs(midY - lastMidY))
				{
					ImGuiIO& io = mouse();
					io.AddKeyEvent(ImGuiMod_Ctrl, true);
					io.AddMouseWheelEvent(0, zoom);
					io.AddKeyEvent(ImGuiMod_Ctrl, false);
				}
				else
					mouse().AddMouseWheelEvent((midX - lastMidX) / step, (midY - lastMidY) / step);
				lastMidX = midX;
				lastMidY = midY;
				lastSpread = spread;
			}
			break;

		case AMOTION_EVENT_ACTION_POINTER_UP:
			// wait for every finger to lift before reading a new gesture
			if (touch == Touch::TwoFingers)
				touch = Touch::Ignore;
			break;

		case AMOTION_EVENT_ACTION_UP:
		case AMOTION_EVENT_ACTION_CANCEL:
			if (touch == Touch::Waiting && action == AMOTION_EVENT_ACTION_UP)
			{
				mouse().AddMouseButtonEvent(0, true);
				mouse().AddMouseButtonEvent(0, false);
			}
			else if (touch == Touch::Dragging)
			{
				mouse().AddMousePosEvent(x, y);
				mouse().AddMouseButtonEvent(0, false);
			}
			touch = Touch::None;
			break;
		}
		return 1;
	}

	bool createSurface()
	{
		if (surface != EGL_NO_SURFACE || !android->window)
			return surface != EGL_NO_SURFACE;
		EGLint format = 0;
		eglGetConfigAttrib(display, eglConfig, EGL_NATIVE_VISUAL_ID, &format);
		ANativeWindow_setBuffersGeometry(android->window, 0, 0, format);
		surface = eglCreateWindowSurface(display, eglConfig, android->window, nullptr);
		if (surface == EGL_NO_SURFACE || !eglMakeCurrent(display, surface, surface, context))
			return false;
		eglSwapInterval(display, swapInterval);
		return true;
	}

	void destroySurface()
	{
		if (surface == EGL_NO_SURFACE)
			return;
		eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
		eglDestroySurface(display, surface);
		surface = EGL_NO_SURFACE;
	}

	void flushFiles();

	void onCommand(android_app*, int32_t command)
	{
		switch (command)
		{
		case APP_CMD_INIT_WINDOW:
			if (context != EGL_NO_CONTEXT)
				createSurface();
			break;
		case APP_CMD_TERM_WINDOW:
			destroySurface();
			break;
		case APP_CMD_RESUME:
			resumed = true;
			break;
		case APP_CMD_PAUSE:
			resumed = false;
			break;
		case APP_CMD_STOP:
			// Android may end a background app without warning: keep the settings
			if (editorRunning)
			{
				app.writeSettings();
				flushFiles();
			}
			break;
		case APP_CMD_GAINED_FOCUS:
			focused = true;
			break;
		case APP_CMD_LOST_FOCUS:
			focused = false;
			break;
		}
	}

	void pump(int timeout)
	{
		android_poll_source* source = nullptr;
		while (ALooper_pollOnce(timeout, nullptr, nullptr, reinterpret_cast<void**>(&source)) >= 0)
		{
			if (source)
				source->process(android, source);
			if (android->destroyRequested)
				break;
			timeout = 0;
		}
	}

	std::string filesDir;
	std::string errorFile;

	void onCrash(int signalNumber)
	{
		const int file = open(errorFile.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0600);
		if (file >= 0)
		{
			char text[] = "crashed with signal 00\n";
			text[20] = static_cast<char>('0' + signalNumber / 10 % 10);
			text[21] = static_cast<char>('0' + signalNumber % 10);
			(void)!write(file, text, sizeof(text) - 1);
			close(file);
		}
		signal(signalNumber, SIG_DFL);
		raise(signalNumber);
	}
}

namespace
{
	// ---- talking to EditorActivity (Java) -----------------------------------------------------
	// text crosses as UTF-8 bytes: JNI strings use a different encoding for emoji and the like

	JNIEnv* java()
	{
		JNIEnv* env = nullptr;
		android->activity->vm->AttachCurrentThread(&env, nullptr);
		return env;
	}

	jbyteArray toBytes(JNIEnv* env, const std::string& text)
	{
		jbyteArray bytes = env->NewByteArray(static_cast<jsize>(text.size()));
		env->SetByteArrayRegion(bytes, 0, static_cast<jsize>(text.size()), reinterpret_cast<const jbyte*>(text.data()));
		return bytes;
	}

	jmethodID method(JNIEnv* env, const char* name, const char* signature)
	{
		jclass type = env->GetObjectClass(android->activity->clazz);
		jmethodID id = env->GetMethodID(type, name, signature);
		env->DeleteLocalRef(type);
		return id;
	}

	// waits for the answer to a pop-up or the file picker, still handling Android's messages
	std::thread::id mainThread;

	std::string waitForAnswer()
	{
		JNIEnv* env = java();
		const jmethodID take = method(env, "takeAnswer", "()[B");
		std::string answer;
		touch = Touch::None;
		while (!android->destroyRequested)
		{
			pump(50);
			jbyteArray bytes = static_cast<jbyteArray>(env->CallObjectMethod(android->activity->clazz, take));
			if (!bytes)
				continue;
			answer.resize(static_cast<size_t>(env->GetArrayLength(bytes)));
			env->GetByteArrayRegion(bytes, 0, static_cast<jsize>(answer.size()), reinterpret_cast<jbyte*>(answer.data()));
			env->DeleteLocalRef(bytes);
			break;
		}
		// the screen may have been taken away meanwhile: drawing and loading need it back
		while (!android->destroyRequested && (!resumed || surface == EGL_NO_SURFACE))
			pump(-1);
		if (ImGui::GetCurrentContext())
			ImGui::GetIO().AddMouseButtonEvent(0, false);
		return answer;
	}

	int showMessage(const std::string& title, const std::string& message, int buttons)
	{
		const bool background = std::this_thread::get_id() != mainThread;
		if (background && buttons != 0)
			return -1;	// only the drawing thread can wait for an answer
		JNIEnv* env = java();
		jbyteArray t = toBytes(env, title), m = toBytes(env, message);
		env->CallVoidMethod(android->activity->clazz, method(env, "showMessage", "([B[BI)V"), t, m, background ? -1 : buttons);
		env->DeleteLocalRef(t);
		env->DeleteLocalRef(m);
		if (background)
		{
			// just shown, nobody waits
			android->activity->vm->DetachCurrentThread();
			return 0;
		}
		const std::string answer = waitForAnswer();
		return answer.empty() ? -1 : answer[0] - '0';
	}

	std::string pickFile(bool save, const std::string& name, const std::string& extension)
	{
		if (std::this_thread::get_id() != mainThread)
			return {};
		JNIEnv* env = java();
		jbyteArray n = toBytes(env, name), e = toBytes(env, extension);
		env->CallVoidMethod(android->activity->clazz, method(env, "pickFile", "(Z[B[B)V"), static_cast<jboolean>(save), n, e);
		env->DeleteLocalRef(n);
		env->DeleteLocalRef(e);
		return waitForAnswer();
	}

	// copies anything saved in the last moments back to the person's files
	void flushFiles()
	{
		JNIEnv* env = java();
		env->CallVoidMethod(android->activity->clazz, method(env, "flushFiles", "()V"));
	}
}

// ---- GLFW stand-in ---------------------------------------------------------------------------

int glfwInit() { now(); return GLFW_TRUE; }

int glfwGetError(const char** description)
{
	if (description)
		*description = lastError;
	const int code = lastError ? GLFW_PLATFORM_ERROR : GLFW_NO_ERROR;
	lastError = nullptr;
	return code;
}

void glfwWindowHint(int, int) {}

GLFWwindow* glfwCreateWindow(int, int, const char*, GLFWmonitor*, GLFWwindow*)
{
	while (!android->window && !android->destroyRequested)
		pump(-1);

	display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
	eglInitialize(display, nullptr, nullptr);
	const EGLint wanted[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
		EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_DEPTH_SIZE, 24, EGL_STENCIL_SIZE, 8, EGL_NONE };
	EGLint configs = 0;
	const EGLint version[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
	if (eglChooseConfig(display, wanted, &eglConfig, 1, &configs) && configs > 0)
		context = eglCreateContext(display, eglConfig, EGL_NO_CONTEXT, version);
	if (context == EGL_NO_CONTEXT || !createSurface())
	{
		lastError = "This device could not start OpenGL ES 3.";
		return nullptr;
	}
	return &window;
}

void glfwDestroyWindow(GLFWwindow*) { destroySurface(); }

void glfwTerminate()
{
	destroySurface();
	if (context != EGL_NO_CONTEXT)
		eglDestroyContext(display, context);
	context = EGL_NO_CONTEXT;
	if (display != EGL_NO_DISPLAY)
		eglTerminate(display);
	display = EGL_NO_DISPLAY;
}

GLFWmonitor* glfwGetPrimaryMonitor() { return &monitor; }
GLFWmonitor** glfwGetMonitors(int* count) { *count = 1; return monitors; }

const GLFWvidmode* glfwGetVideoMode(GLFWmonitor*)
{
	if (android->window)
	{
		videoMode.width = ANativeWindow_getWidth(android->window);
		videoMode.height = ANativeWindow_getHeight(android->window);
	}
	return &videoMode;
}

void glfwGetMonitorWorkarea(GLFWmonitor* m, int* x, int* y, int* width, int* height)
{
	const GLFWvidmode* mode = glfwGetVideoMode(m);
	*x = *y = 0;
	*width = mode->width;
	*height = mode->height;
}

void glfwMakeContextCurrent(GLFWwindow*)
{
	if (surface != EGL_NO_SURFACE)
		eglMakeCurrent(display, surface, surface, context);
}

GLFWwindow* glfwGetCurrentContext() { return context != EGL_NO_CONTEXT ? &window : nullptr; }
GLFWglproc glfwGetProcAddress(const char* name) { return eglGetProcAddress(name); }

void glfwSwapInterval(int interval)
{
	swapInterval = interval;
	if (display != EGL_NO_DISPLAY)
		eglSwapInterval(display, interval);
}

void glfwSwapBuffers(GLFWwindow*)
{
	if (surface != EGL_NO_SURFACE)
		eglSwapBuffers(display, surface);
}

void glfwPollEvents()
{
	pump(0);
	// nothing to draw on while in the background: sleep until the app comes back
	while (!android->destroyRequested && (!resumed || surface == EGL_NO_SURFACE))
		pump(-1);
	if (android->destroyRequested)
		window.shouldClose = true;

	if (touch == Touch::Waiting && now() - touchStart > 0.5 && ImGui::GetCurrentContext())
	{
		mouse().AddMouseButtonEvent(1, true);
		mouse().AddMouseButtonEvent(1, false);
		touch = Touch::Ignore;
	}
}

double glfwGetTime() { return now(); }
int glfwWindowShouldClose(GLFWwindow* w) { return w->shouldClose; }
void glfwSetWindowShouldClose(GLFWwindow* w, int value) { w->shouldClose = value != 0; }
int glfwGetWindowAttrib(GLFWwindow*, int attrib) { return attrib == GLFW_FOCUSED ? focused : 0; }
void glfwSetWindowAttrib(GLFWwindow*, int, int) {}

void glfwGetFramebufferSize(GLFWwindow*, int* width, int* height)
{
	const GLFWvidmode* mode = glfwGetVideoMode(&monitor);
	*width = mode->width;
	*height = mode->height;
}

void glfwGetWindowContentScale(GLFWwindow*, float* x, float* y) { *x = *y = uiScale(); }
void glfwSetWindowUserPointer(GLFWwindow* w, void* pointer) { w->userPointer = pointer; }
void* glfwGetWindowUserPointer(GLFWwindow* w) { return w->userPointer; }
void glfwSetWindowTitle(GLFWwindow*, const char*) {}
void glfwSetWindowIcon(GLFWwindow*, int, const GLFWimage*) {}
void glfwSetWindowPos(GLFWwindow*, int, int) {}
void glfwSetWindowSize(GLFWwindow*, int, int) {}
void glfwSetWindowMonitor(GLFWwindow*, GLFWmonitor*, int, int, int, int, int) {}
void glfwMaximizeWindow(GLFWwindow*) {}
GLFWwindowposfun glfwSetWindowPosCallback(GLFWwindow*, GLFWwindowposfun) { return nullptr; }
GLFWwindowsizefun glfwSetWindowSizeCallback(GLFWwindow*, GLFWwindowsizefun) { return nullptr; }
GLFWframebuffersizefun glfwSetFramebufferSizeCallback(GLFWwindow* w, GLFWframebuffersizefun callback) { w->onFramebufferSize = callback; return nullptr; }
GLFWwindowclosefun glfwSetWindowCloseCallback(GLFWwindow* w, GLFWwindowclosefun callback) { w->onClose = callback; return nullptr; }
GLFWwindowmaximizefun glfwSetWindowMaximizeCallback(GLFWwindow*, GLFWwindowmaximizefun) { return nullptr; }
GLFWdropfun glfwSetDropCallback(GLFWwindow*, GLFWdropfun) { return nullptr; }

// ---- shaders ---------------------------------------------------------------------------------

#undef glShaderSource
void canvasShaderSource(GLuint shader, GLsizei count, const GLchar* const* strings, const GLint* lengths)
{
	std::string source;
	for (GLsizei i = 0; i < count; ++i)
		source.append(strings[i], lengths && lengths[i] >= 0 ? static_cast<size_t>(lengths[i]) : std::strlen(strings[i]));
	const std::string desktop = "#version 330 core";
	const size_t at = source.find(desktop);
	if (at != std::string::npos)
		source.replace(at, desktop.size(), "#version 300 es\nprecision highp float;\nprecision highp int;");
	const GLchar* text = source.c_str();
	glShaderSource(shader, 1, &text, nullptr);
}

// ---- ImGui platform backend ------------------------------------------------------------------

bool ImGui_ImplGlfw_InitForOpenGL(GLFWwindow*, bool)
{
	ImGui::GetIO().BackendPlatformName = "canvas_android";
	return true;
}

void ImGui_ImplGlfw_Shutdown() { ImGui::GetIO().BackendPlatformName = nullptr; }

void ImGui_ImplGlfw_NewFrame()
{
	ImGuiIO& io = ImGui::GetIO();
	int width = 0, height = 0;
	glfwGetFramebufferSize(&window, &width, &height);
	io.DisplaySize = ImVec2(static_cast<float>(width), static_cast<float>(height));
	if (window.onFramebufferSize)
		window.onFramebufferSize(&window, width, height);
	static double previous = 0;
	const double time = now();
	io.DeltaTime = previous > 0 && time > previous ? static_cast<float>(time - previous) : 1.0f / 60.0f;
	previous = time;
}

// ---- entry point -----------------------------------------------------------------------------

void android_main(android_app* state)
{
	android = state;
	state->onAppCmd = onCommand;
	state->onInputEvent = onInput;

	// SetupActivity has unpacked res/ here
	filesDir = state->activity->internalDataPath;
	setenv("HOME", filesDir.c_str(), 1);
	(void)!chdir(filesDir.c_str());

	// what the desktop app prints goes to a file that can be shown after a crash
	const std::string log = filesDir + "/log.txt";
	(void)!std::freopen(log.c_str(), "w", stdout);
	(void)!std::freopen(log.c_str(), "a", stderr);
	setvbuf(stdout, nullptr, _IOLBF, 0);
	setvbuf(stderr, nullptr, _IONBF, 0);
	errorFile = filesDir + "/last_error.txt";
	for (int s : { SIGSEGV, SIGABRT, SIGBUS, SIGFPE, SIGILL })
		signal(s, onCrash);

	std::string program = filesDir + "/CanvasEditor";
	char* argv[] = { program.data(), nullptr };
	mainThread = std::this_thread::get_id();
	IO::androidMessage = showMessage;
	IO::androidPickFile = pickFile;
	editorRunning = true;
	canvas_main(1, argv);
	editorRunning = false;
	flushFiles();
	state->activity->vm->DetachCurrentThread();

	std::fflush(nullptr);
	ANativeActivity_finish(state->activity);
	while (!state->destroyRequested)
		pump(-1);
	_exit(0);
}
