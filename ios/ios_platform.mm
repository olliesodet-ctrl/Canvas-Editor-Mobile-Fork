// Everything iOS-specific: window and OpenGL ES context (standing in for GLFW), touch input
// (standing in for imgui_impl_glfw), pop-ups, the file picker and the program entry point.
//
// The editor runs its own loop, as on the desktop. It is started from iOS's run loop and hands
// control back to it between frames (glfwPollEvents), the way SDL does.
#import <AVFoundation/AVFoundation.h>
#import <QuartzCore/QuartzCore.h>
#import <UIKit/UIKit.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

#include <GLFW/glfw3.h>

#include <execinfo.h>
#include <fcntl.h>
#include <signal.h>
#include <unistd.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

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
	GLFWframebuffersizefun onFramebufferSize{ nullptr };
};
struct GLFWmonitor {};

namespace
{
	GLFWwindow window;
	GLFWmonitor monitor;
	GLFWmonitor* monitors[] = { &monitor };
	GLFWvidmode videoMode{ 1920, 1080, 8, 8, 8, 60 };
	// a little under iOS's own scale: the editor was designed for large screens
	constexpr float UI_SCALE = 0.7f;

	UIView* screenView = nil;
	UIViewController* controller = nil;
	EAGLContext* context = nil;
	GLuint screenFramebuffer = 0, colorBuffer = 0, depthBuffer = 0;
	GLint pixelWidth = 0, pixelHeight = 0;
	bool editorRunning = false;

	double now()
	{
		static const auto start = std::chrono::steady_clock::now();
		return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
	}

	void runLoop(double seconds)
	{
		CFRunLoopRunInMode(kCFRunLoopDefaultMode, seconds, false);
	}

	// ---- touch -> mouse ----------------------------------------------------------------------
	// one finger: tap = click, drag = drag, hold = right click
	// two fingers: drag = scroll, pinch = zoom (Ctrl + wheel)
	enum class Touch { None, Waiting, Dragging, TwoFingers, Ignore };
	Touch touch = Touch::None;
	CGPoint touchFrom, lastMiddle;
	double lastSpread = 0, touchStart = 0;

	ImGuiIO& mouse()
	{
		ImGuiIO& io = ImGui::GetIO();
		io.AddMouseSourceEvent(ImGuiMouseSource_TouchScreen);
		return io;
	}

	// ---- screen -------------------------------------------------------------------------------
	// (re)creates the picture buffers when the view's size changes
	bool sizeScreen()
	{
		CAEAGLLayer* layer = (CAEAGLLayer*)screenView.layer;
		const GLint width = (GLint)std::lround(screenView.bounds.size.width * layer.contentsScale);
		const GLint height = (GLint)std::lround(screenView.bounds.size.height * layer.contentsScale);
		if (screenFramebuffer && std::abs(width - pixelWidth) <= 1 && std::abs(height - pixelHeight) <= 1)
			return true;
		if (!screenFramebuffer)
		{
			glGenFramebuffers(1, &screenFramebuffer);
			glGenRenderbuffers(1, &colorBuffer);
			glGenRenderbuffers(1, &depthBuffer);
		}
		glBindFramebuffer(GL_FRAMEBUFFER, screenFramebuffer);
		glBindRenderbuffer(GL_RENDERBUFFER, colorBuffer);
		[context renderbufferStorage:GL_RENDERBUFFER fromDrawable:layer];
		glGetRenderbufferParameteriv(GL_RENDERBUFFER, GL_RENDERBUFFER_WIDTH, &pixelWidth);
		glGetRenderbufferParameteriv(GL_RENDERBUFFER, GL_RENDERBUFFER_HEIGHT, &pixelHeight);
		glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, colorBuffer);
		glBindRenderbuffer(GL_RENDERBUFFER, depthBuffer);
		glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, pixelWidth, pixelHeight);
		glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, depthBuffer);
		return glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
	}

	// ---- pop-ups and files --------------------------------------------------------------------
	UIViewController* topController()
	{
		UIViewController* top = controller;
		while (top.presentedViewController && !top.presentedViewController.isBeingDismissed)
			top = top.presentedViewController;
		return top;
	}

	NSString* text(const std::string& value)
	{
		return [NSString stringWithUTF8String:value.c_str()] ?: @"";
	}

	void present(const std::string& title, const std::string& message, int buttons, void (^reply)(int))
	{
		UIAlertController* box = [UIAlertController alertControllerWithTitle:text(title) message:text(message)
			preferredStyle:UIAlertControllerStyleAlert];
		auto add = [&](NSString* label, int value) {
			[box addAction:[UIAlertAction actionWithTitle:label style:UIAlertActionStyleDefault handler:^(UIAlertAction*) {
				if (reply)
					reply(value);
			}]];
		};
		// the order of MessageBoxButtons: Ok, OkCancel, YesNo, YesNoCancel
		add(buttons >= 2 ? @"Yes" : @"OK", 0);
		if (buttons == 1)
			add(@"Cancel", 1);
		if (buttons >= 2)
			add(@"No", 1);
		if (buttons == 3)
			add(@"Cancel", 2);
		[topController() presentViewController:box animated:YES completion:nil];
	}

	// the pop-up or picker is gone: forget the finger that opened it
	void afterModal()
	{
		touch = Touch::None;
		while (controller.presentedViewController)
			runLoop(0.05);
		if (ImGui::GetCurrentContext())
			ImGui::GetIO().AddMouseButtonEvent(0, false);
		[EAGLContext setCurrentContext:context];
	}

	int showMessage(const std::string& title, const std::string& message, int buttons)
	{
		if (!NSThread.isMainThread)
		{
			// a background thread can show a message, but cannot wait for an answer
			if (buttons != 0)
				return -1;
			const std::string t = title, m = message;
			dispatch_async(dispatch_get_main_queue(), ^{ present(t, m, 0, nil); });
			return 0;
		}
		__block int answer = -2;
		present(title, message, buttons, ^(int value) { answer = value; });
		while (answer == -2)
			runLoop(0.05);
		afterModal();
		return answer;
	}
}

@interface CanvasPicker : NSObject <UIDocumentPickerDelegate>
@property(nonatomic) BOOL done;
@property(nonatomic) NSURL* chosen;
@end

@implementation CanvasPicker
- (void)documentPicker:(UIDocumentPickerViewController*)picker didPickDocumentsAtURLs:(NSArray<NSURL*>*)urls
{
	self.chosen = urls.firstObject;
	self.done = YES;
}
- (void)documentPickerWasCancelled:(UIDocumentPickerViewController*)picker
{
	self.done = YES;
}
@end

namespace
{
	NSString* documents()
	{
		return NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES).firstObject;
	}

	std::string pickFile(bool save, const std::string& name, const std::string& extension)
	{
		NSFileManager* files = NSFileManager.defaultManager;
		if (save)
		{
			// saved straight into the app's folder, which the Files app shows; never over another file
			std::string base = name.empty() ? "chart" : name;
			const std::string ending = extension.empty() ? "" : "." + extension;
			if (!ending.empty() && base.size() >= ending.size() && base.compare(base.size() - ending.size(), ending.size(), ending) == 0)
				base.resize(base.size() - ending.size());
			std::string path = std::string(documents().UTF8String) + "/" + base + ending;
			for (int i = 2; [files fileExistsAtPath:text(path)]; ++i)
				path = std::string(documents().UTF8String) + "/" + base + " " + std::to_string(i) + ending;
			return path;
		}

		if (!NSThread.isMainThread)
			return {};
		CanvasPicker* delegate = [CanvasPicker new];
		UIDocumentPickerViewController* picker = [[UIDocumentPickerViewController alloc]
			initForOpeningContentTypes:@[ UTTypeItem ] asCopy:YES];
		picker.delegate = delegate;
		[topController() presentViewController:picker animated:YES completion:nil];
		while (!delegate.done)
			runLoop(0.05);
		afterModal();
		if (!delegate.chosen)
			return {};

		// kept in its own folder, so two files called "LevelData" do not overwrite each other
		NSString* folder = [[documents() stringByAppendingPathComponent:@"Opened"]
			stringByAppendingPathComponent:[NSString stringWithFormat:@"%lld", (long long)(NSDate.date.timeIntervalSince1970 * 1000)]];
		[files createDirectoryAtPath:folder withIntermediateDirectories:YES attributes:nil error:nil];
		NSString* copy = [folder stringByAppendingPathComponent:delegate.chosen.lastPathComponent];
		NSError* error = nil;
		if (![files copyItemAtURL:delegate.chosen toURL:[NSURL fileURLWithPath:copy] error:&error])
		{
			showMessage("Canvas Editor", std::string("Could not open the file: ") + error.localizedDescription.UTF8String, 0);
			return {};
		}
		return copy.UTF8String;
	}
}

// ---- crash reports ----------------------------------------------------------------------------
// written while crashing, offered for copying at the next start (as on Android)
namespace
{
	char crashFile[1024];
	char signalStack[64 * 1024];

	void onCrash(int number)
	{
		const int file = open(crashFile, O_WRONLY | O_CREAT | O_APPEND, 0644);
		if (file >= 0)
		{
			char line[] = "crashed with signal 00\n";
			line[20] = static_cast<char>('0' + number / 10 % 10);
			line[21] = static_cast<char>('0' + number % 10);
			(void)!write(file, line, sizeof(line) - 1);
			void* calls[48];
			backtrace_symbols_fd(calls, backtrace(calls, 48), file);
			close(file);
		}
		signal(number, SIG_DFL);
		raise(number);
	}

	void onException(NSException* exception)
	{
		if (FILE* file = std::fopen(crashFile, "a"))
		{
			std::fprintf(file, "%s: %s\n", exception.name.UTF8String, exception.reason.UTF8String);
			std::fclose(file);
		}
	}

	void watchForCrashes(const std::string& path)
	{
		std::snprintf(crashFile, sizeof(crashFile), "%s", path.c_str());
		stack_t stack{};
		stack.ss_sp = signalStack;
		stack.ss_size = sizeof(signalStack);
		sigaltstack(&stack, nullptr);
		struct sigaction action{};
		action.sa_handler = onCrash;
		action.sa_flags = SA_ONSTACK;
		for (int number : { SIGSEGV, SIGABRT, SIGBUS, SIGFPE, SIGILL, SIGTRAP })
			sigaction(number, &action, nullptr);
		NSSetUncaughtExceptionHandler(onException);
	}

	// the end of a text file, nil when there is none
	NSString* tail(NSString* path, NSUInteger most)
	{
		NSData* data = [NSData dataWithContentsOfFile:path];
		if (!data)
			return nil;
		if (data.length > most)
			data = [data subdataWithRange:NSMakeRange(data.length - most, most)];
		return [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding]
			?: [[NSString alloc] initWithData:data encoding:NSISOLatin1StringEncoding];
	}

	void offerReport(NSString* report)
	{
		__block BOOL done = NO;
		UIAlertController* box = [UIAlertController alertControllerWithTitle:@"The editor crashed last time"
			message:@"Copy the error and send it to whoever is fixing the app." preferredStyle:UIAlertControllerStyleAlert];
		[box addAction:[UIAlertAction actionWithTitle:@"Copy error" style:UIAlertActionStyleDefault handler:^(UIAlertAction*) {
			UIPasteboard.generalPasteboard.string = report;
			done = YES;
		}]];
		[box addAction:[UIAlertAction actionWithTitle:@"Open the editor" style:UIAlertActionStyleDefault handler:^(UIAlertAction*) {
			done = YES;
		}]];
		[topController() presentViewController:box animated:YES completion:nil];
		while (!done)
			runLoop(0.05);
		afterModal();
	}
}

// ---- GLFW stand-in ---------------------------------------------------------------------------

int glfwInit() { now(); return GLFW_TRUE; }

int glfwGetError(const char** description)
{
	if (description)
		*description = context ? nullptr : "This device could not start OpenGL ES 3.";
	return context ? GLFW_NO_ERROR : GLFW_PLATFORM_ERROR;
}

void glfwWindowHint(int, int) {}

GLFWwindow* glfwCreateWindow(int, int, const char*, GLFWmonitor*, GLFWwindow*)
{
	context = [[EAGLContext alloc] initWithAPI:kEAGLRenderingAPIOpenGLES3];
	if (!context || ![EAGLContext setCurrentContext:context] || !sizeScreen())
	{
		context = nil;
		return nullptr;
	}
	return &window;
}

void glfwDestroyWindow(GLFWwindow*) {}
void glfwTerminate() {}
GLFWmonitor* glfwGetPrimaryMonitor() { return &monitor; }
GLFWmonitor** glfwGetMonitors(int* count) { *count = 1; return monitors; }

const GLFWvidmode* glfwGetVideoMode(GLFWmonitor*)
{
	videoMode.width = pixelWidth > 0 ? pixelWidth : 1920;
	videoMode.height = pixelHeight > 0 ? pixelHeight : 1080;
	return &videoMode;
}

void glfwGetMonitorWorkarea(GLFWmonitor* m, int* x, int* y, int* width, int* height)
{
	const GLFWvidmode* mode = glfwGetVideoMode(m);
	*x = *y = 0;
	*width = mode->width;
	*height = mode->height;
}

void glfwMakeContextCurrent(GLFWwindow*) { [EAGLContext setCurrentContext:context]; }
GLFWwindow* glfwGetCurrentContext() { return context ? &window : nullptr; }
GLFWglproc glfwGetProcAddress(const char*) { return nullptr; }
void glfwSwapInterval(int) {}

void glfwSwapBuffers(GLFWwindow*)
{
	@autoreleasepool
	{
		glBindRenderbuffer(GL_RENDERBUFFER, colorBuffer);
		[context presentRenderbuffer:GL_RENDERBUFFER];

		// no more than 60 frames a second, handling touches while waiting
		static double last = 0;
		while (now() - last < 1.0 / 60.0)
			CFRunLoopRunInMode(kCFRunLoopDefaultMode, 1.0 / 60.0 - (now() - last), true);
		last = now();
	}
}

void glfwPollEvents()
{
	@autoreleasepool
	{
		while (CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0, true) == kCFRunLoopRunHandledSource) {}
		// iOS stops apps that draw in the background: wait until we are in front again
		while (UIApplication.sharedApplication.applicationState == UIApplicationStateBackground)
			runLoop(0.1);
		[EAGLContext setCurrentContext:context];
		sizeScreen();
		glBindFramebuffer(GL_FRAMEBUFFER, 0);

		static bool audioSet = false;
		if (!audioSet)
		{
			// play like a music app, also with the silent switch on
			[AVAudioSession.sharedInstance setCategory:AVAudioSessionCategoryPlayback error:nil];
			audioSet = true;
		}

		if (touch == Touch::Waiting && now() - touchStart > 0.5 && ImGui::GetCurrentContext())
		{
			mouse().AddMouseButtonEvent(1, true);
			mouse().AddMouseButtonEvent(1, false);
			touch = Touch::Ignore;
		}
	}
}

double glfwGetTime() { return now(); }
int glfwWindowShouldClose(GLFWwindow* w) { return w->shouldClose; }
void glfwSetWindowShouldClose(GLFWwindow* w, int value) { w->shouldClose = value != 0; }
int glfwGetWindowAttrib(GLFWwindow*, int attrib)
{
	return attrib == GLFW_FOCUSED ? UIApplication.sharedApplication.applicationState == UIApplicationStateActive : 0;
}
void glfwSetWindowAttrib(GLFWwindow*, int, int) {}

void glfwGetFramebufferSize(GLFWwindow*, int* width, int* height)
{
	*width = pixelWidth;
	*height = pixelHeight;
}

void glfwGetWindowContentScale(GLFWwindow*, float* x, float* y) { *x = *y = UI_SCALE; }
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
GLFWwindowclosefun glfwSetWindowCloseCallback(GLFWwindow*, GLFWwindowclosefun) { return nullptr; }
GLFWwindowmaximizefun glfwSetWindowMaximizeCallback(GLFWwindow*, GLFWwindowmaximizefun) { return nullptr; }
GLFWdropfun glfwSetDropCallback(GLFWwindow*, GLFWdropfun) { return nullptr; }

// ---- OpenGL differences ------------------------------------------------------------------------

#undef glBindFramebuffer
void canvasBindFramebuffer(GLenum target, GLuint framebuffer)
{
	glBindFramebuffer(target, framebuffer ? framebuffer : screenFramebuffer);
}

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
	const GLchar* result = source.c_str();
	glShaderSource(shader, 1, &result, nullptr);
}

// ---- ImGui platform backend ------------------------------------------------------------------

bool ImGui_ImplGlfw_InitForOpenGL(GLFWwindow*, bool)
{
	ImGui::GetIO().BackendPlatformName = "canvas_ios";
	return true;
}

void ImGui_ImplGlfw_Shutdown() { ImGui::GetIO().BackendPlatformName = nullptr; }

void ImGui_ImplGlfw_NewFrame()
{
	ImGuiIO& io = ImGui::GetIO();
	const CGSize size = screenView.bounds.size;
	io.DisplaySize = ImVec2(static_cast<float>(size.width), static_cast<float>(size.height));
	if (size.width > 0 && size.height > 0)
		io.DisplayFramebufferScale = ImVec2(pixelWidth / static_cast<float>(size.width), pixelHeight / static_cast<float>(size.height));
	if (window.onFramebufferSize)
		window.onFramebufferSize(&window, pixelWidth, pixelHeight);
	static double previous = 0;
	const double time = now();
	io.DeltaTime = previous > 0 && time > previous ? static_cast<float>(time - previous) : 1.0f / 60.0f;
	previous = time;
}

// ---- UIKit -------------------------------------------------------------------------------------

@interface CanvasView : UIView
@end

@implementation CanvasView
{
	NSMutableArray<UITouch*>* _fingers;
}

+ (Class)layerClass { return [CAEAGLLayer class]; }

- (instancetype)initWithFrame:(CGRect)frame
{
	if ((self = [super initWithFrame:frame]))
	{
		_fingers = [NSMutableArray array];
		self.multipleTouchEnabled = YES;
		CAEAGLLayer* layer = (CAEAGLLayer*)self.layer;
		layer.opaque = YES;
		layer.contentsScale = UIScreen.mainScreen.scale;
	}
	return self;
}

- (CGPoint)middle
{
	const CGPoint a = [_fingers[0] locationInView:self], b = [_fingers[1] locationInView:self];
	return CGPointMake((a.x + b.x) / 2, (a.y + b.y) / 2);
}

- (double)spread
{
	const CGPoint a = [_fingers[0] locationInView:self], b = [_fingers[1] locationInView:self];
	return std::hypot(b.x - a.x, b.y - a.y);
}

- (void)touchesBegan:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event
{
	for (UITouch* finger in touches)
	{
		[_fingers addObject:finger];
		if (!ImGui::GetCurrentContext())
			continue;
		if (_fingers.count == 1)
		{
			touch = Touch::Waiting;
			touchFrom = [finger locationInView:self];
			touchStart = now();
			mouse().AddMousePosEvent(touchFrom.x, touchFrom.y);
		}
		else if (_fingers.count == 2)
		{
			if (touch == Touch::Dragging)
				mouse().AddMouseButtonEvent(0, false);
			touch = Touch::TwoFingers;
			lastMiddle = [self middle];
			lastSpread = [self spread];
			mouse().AddMousePosEvent(lastMiddle.x, lastMiddle.y);
		}
	}
}

- (void)touchesMoved:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event
{
	if (!ImGui::GetCurrentContext() || _fingers.count == 0)
		return;
	const CGPoint at = [_fingers[0] locationInView:self];
	if (touch == Touch::Waiting && std::hypot(at.x - touchFrom.x, at.y - touchFrom.y) > 8)
	{
		mouse().AddMouseButtonEvent(0, true);
		touch = Touch::Dragging;
	}
	if (touch == Touch::Dragging)
		mouse().AddMousePosEvent(at.x, at.y);
	else if (touch == Touch::TwoFingers && _fingers.count >= 2)
	{
		const CGPoint middle = [self middle];
		const double spread = [self spread];
		const double step = 40;
		if (std::fabs(spread - lastSpread) > std::fabs(middle.y - lastMiddle.y))
		{
			ImGuiIO& io = mouse();
			io.AddKeyEvent(ImGuiMod_Ctrl, true);
			io.AddMouseWheelEvent(0, (spread - lastSpread) / step);
			io.AddKeyEvent(ImGuiMod_Ctrl, false);
		}
		else
			mouse().AddMouseWheelEvent((middle.x - lastMiddle.x) / step, (middle.y - lastMiddle.y) / step);
		lastMiddle = middle;
		lastSpread = spread;
	}
}

- (void)lift:(NSSet<UITouch*>*)touches cancelled:(BOOL)cancelled
{
	for (UITouch* finger in touches)
		[_fingers removeObject:finger];
	if (!ImGui::GetCurrentContext())
		return;
	if (_fingers.count > 0)
	{
		// wait for every finger to lift before reading a new gesture
		if (touch == Touch::TwoFingers)
			touch = Touch::Ignore;
		return;
	}
	if (touch == Touch::Waiting && !cancelled)
	{
		mouse().AddMouseButtonEvent(0, true);
		mouse().AddMouseButtonEvent(0, false);
	}
	else if (touch == Touch::Dragging)
		mouse().AddMouseButtonEvent(0, false);
	touch = Touch::None;
}

- (void)touchesEnded:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event { [self lift:touches cancelled:NO]; }
- (void)touchesCancelled:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event { [self lift:touches cancelled:YES]; }
@end

@interface CanvasController : UIViewController
@end

@implementation CanvasController
- (void)viewDidLoad
{
	[super viewDidLoad];
	self.view.backgroundColor = UIColor.blackColor;
	screenView = [[CanvasView alloc] initWithFrame:self.view.bounds];
	[self.view addSubview:screenView];
}
- (void)viewDidLayoutSubviews
{
	[super viewDidLayoutSubviews];
	// stay clear of the notch and the rounded corners
	screenView.frame = UIEdgeInsetsInsetRect(self.view.bounds, self.view.safeAreaInsets);
}
- (UIInterfaceOrientationMask)supportedInterfaceOrientations { return UIInterfaceOrientationMaskLandscape; }
- (BOOL)prefersStatusBarHidden { return YES; }
- (BOOL)prefersHomeIndicatorAutoHidden { return YES; }
- (UIRectEdge)preferredScreenEdgesDeferringSystemGestures { return UIRectEdgeAll; }
@end

@interface CanvasSceneDelegate : UIResponder <UIWindowSceneDelegate>
@property(nonatomic) UIWindow* window;
@end

@implementation CanvasSceneDelegate
- (void)scene:(UIScene*)scene willConnectToSession:(UISceneSession*)session options:(UISceneConnectionOptions*)options
{
	self.window = [[UIWindow alloc] initWithWindowScene:(UIWindowScene*)scene];
	controller = [CanvasController new];
	self.window.rootViewController = controller;
	[self.window makeKeyAndVisible];
	[self.window layoutIfNeeded];
	// after this returns, so the app counts as launched
	[self performSelector:@selector(runEditor) withObject:nil afterDelay:0.1];
}

- (void)runEditor
{
	if (editorRunning)
		return;
	editorRunning = true;
	UIApplication.sharedApplication.idleTimerDisabled = YES;

	// what went wrong last time, read before this start's log replaces the old one
	NSString* errorPath = [documents() stringByAppendingPathComponent:@"last_error.txt"];
	NSString* report = tail(errorPath, 6000);
	if (report)
	{
		report = [NSString stringWithFormat:@"Canvas Editor iOS error (iOS %@)\n%@\n--- log ---\n%@", UIDevice.currentDevice.systemVersion,
			report, tail([documents() stringByAppendingPathComponent:@"log.txt"], 3000) ?: @""];
		[NSFileManager.defaultManager removeItemAtPath:errorPath error:nil];
	}

	// what the desktop app prints goes to a file the Files app can show
	const std::string log = std::string(documents().UTF8String) + "/log.txt";
	(void)!std::freopen(log.c_str(), "w", stdout);
	(void)!std::freopen(log.c_str(), "a", stderr);
	setvbuf(stdout, nullptr, _IOLBF, 0);
	setvbuf(stderr, nullptr, _IONBF, 0);

	watchForCrashes(errorPath.UTF8String);
	if (report)
		offerReport(report);

	IO::mobileMessage = showMessage;
	IO::mobilePickFile = pickFile;
	// res/ is inside the app itself
	std::string program = std::string(NSBundle.mainBundle.bundlePath.UTF8String) + "/CanvasEditor";
	char* argv[] = { program.data(), nullptr };
	canvas_main(1, argv);
	showMessage("Canvas Editor", "The editor has stopped. Close the app and open it again.", 0);
}

- (void)sceneDidEnterBackground:(UIScene*)scene
{
	if (editorRunning && context)
	{
		// iOS may end a background app without warning: keep the settings
		app.writeSettings();
		glFinish();
	}
}
@end

@interface CanvasAppDelegate : UIResponder <UIApplicationDelegate>
@end

@implementation CanvasAppDelegate
- (UISceneConfiguration*)application:(UIApplication*)application
	configurationForConnectingSceneSession:(UISceneSession*)session options:(UISceneConnectionOptions*)options
{
	UISceneConfiguration* configuration = [UISceneConfiguration configurationWithName:@"Canvas" sessionRole:session.role];
	configuration.delegateClass = [CanvasSceneDelegate class];
	return configuration;
}
@end

int main(int argc, char** argv)
{
	@autoreleasepool
	{
		return UIApplicationMain(argc, argv, nil, NSStringFromClass([CanvasAppDelegate class]));
	}
}
