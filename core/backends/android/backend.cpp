#include <backend.h>log
#include "android_backend.h"
#include <core.h>
#include <gui/menus/display.h>
#include <gui/widgets/waterfall.h>
#include <gui/gui.h>
#include <gui/brown/tx_hotkey.h>
#include <signal_path/signal_path.h>
#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_impl_android.h"
#include "imgui_impl_opengl3.h"
#include <android/log.h>
#include <android_native_app_glue.h>
#include <android/asset_manager.h>
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <stdint.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <gui/icons.h>
#include <gui/style.h>
#include <gui/menus/theme.h>
#include <filesystem>
#include <implot/implot.h>
#include <gui/menus/display.h>
#include <utils/usleep.h>

// Credit to the ImGui android OpenGL3 example for a lot of this code!

namespace backend {
    SDRPP_EXPORT struct android_app* app = NULL;
    EGLDisplay _EglDisplay = EGL_NO_DISPLAY;
    EGLSurface _EglSurface = EGL_NO_SURFACE;
    EGLContext _EglContext = EGL_NO_CONTEXT;
    bool _Initialized = false;
    char _LogTag[] = "SDR++";
    bool initialized = false;
    bool pauseRendering = false;
    bool exited = false;

    // Forward declaration
    int ShowSoftKeyboardInput();
    int PollUnicodeChars();

    void doPartialInit() {
        std::string root = std::string(core::getRoot());
        backend::init();
        style::loadFonts(root + "/res"); // TODO: Don't hardcode, use config
        icons::load(root + "/res");
        thememenu::applyTheme();
        ImGui::GetStyle().ScaleAllSizes(style::uiScale);
        gui::mainWindow.setFirstMenuRender();
    }

    std::string httpGet(const std::string& url) {
        JNIEnv* java_env;
        JavaVM* java_vm = backend::app->activity->vm;
        jint jni_return = java_vm->AttachCurrentThread(&java_env, NULL);
        if (jni_return != JNI_OK)
            return "#ERROR:JNI:Could not attach to thread";

        // Find class
        jclass mainActivityClass = java_env->GetObjectClass(app->activity->clazz);
        if (!mainActivityClass)
            return "#ERROR:JNI:MainActivity class not found";

        // Find method
        jmethodID httpGetMethodId = java_env->GetMethodID(mainActivityClass, "httpGet", "(Ljava/lang/String;)Ljava/lang/String;");
        if (!httpGetMethodId)
            return "#ERROR:JNI:MainActivity.httpGet method not found";

        // Convert std::string to jstring
        jstring url_jstring = java_env->NewStringUTF(url.c_str());

        // Call method
        jobject result_jstring = java_env->CallObjectMethod(app->activity->clazz, httpGetMethodId, url_jstring);

        // Convert jstring to std::string
        const char *result_cstr = java_env->GetStringUTFChars((jstring) result_jstring, NULL);
        std::string result(result_cstr);
        java_env->ReleaseStringUTFChars((jstring) result_jstring, result_cstr);

        return result;
    }


    void androidHapticFeedback() {
        JavaVM* java_vm = app->activity->vm;
        JNIEnv* java_env = NULL;
        jint jni_return = java_vm->GetEnv((void**)&java_env, JNI_VERSION_1_6);
        if (jni_return == JNI_ERR)
            return;

        jni_return = java_vm->AttachCurrentThread(&java_env, NULL);
        if (jni_return != JNI_OK)
            return;

        jclass native_activity_clazz = java_env->GetObjectClass(app->activity->clazz);

        jmethodID methodId = java_env->GetMethodID(native_activity_clazz, "performHapticFeedback", "()V");
        if (methodId == nullptr) {
            return;
        }

        java_env->CallVoidMethod(app->activity->clazz, methodId);

        java_vm->DetachCurrentThread();

    }

    void doPermissionsDialogs() {
        JavaVM* java_vm = app->activity->vm;
        JNIEnv* java_env = NULL;
        jint jni_return = java_vm->GetEnv((void**)&java_env, JNI_VERSION_1_6);
        if (jni_return == JNI_ERR)
            return;

        jni_return = java_vm->AttachCurrentThread(&java_env, NULL);
        if (jni_return != JNI_OK)
            return;

        jclass native_activity_clazz = java_env->GetObjectClass(app->activity->clazz);

        jmethodID methodId = java_env->GetMethodID(native_activity_clazz, "doPermissionsDialogs", "()V");
        if (methodId == nullptr) {
            return;
        }

        java_env->CallVoidMethod(app->activity->clazz, methodId);

        java_vm->DetachCurrentThread();

    }


    void handleAppCmd(struct android_app* app, int32_t appCmd) {
        switch (appCmd) {
        case APP_CMD_SAVE_STATE:
            flog::warn("APP_CMD_SAVE_STATE");
            break;
        case APP_CMD_INIT_WINDOW:
            flog::warn("APP_CMD_INIT_WINDOW");
            if (pauseRendering && !exited) {
                doPartialInit();
                pauseRendering = false;
            }
            exited = false;
            break;
        case APP_CMD_TERM_WINDOW:
            flog::warn("APP_CMD_TERM_WINDOW");
            pauseRendering = true;
            backend::end();
            break;
        case APP_CMD_GAINED_FOCUS:
            flog::warn("APP_CMD_GAINED_FOCUS");
            gui::waterfall.updateWaterfallFb("onfocus");// recover textures
            break;
        case APP_CMD_LOST_FOCUS:
            flog::warn("APP_CMD_LOST_FOCUS");
            break;
        }
    }

    // ---------------------------------------------------------------------------
    // Single-finger drag-scroll recognizer.
    //
    // ImGui widgets arm on mouse-down, so the only safe way to touch-scroll is to
    // withhold the press from ImGui until the gesture is classified:
    //   - mostly-vertical move past the slop   -> pan the scrollable window under
    //     the finger directly (1:1 tracking + fling); ImGui never sees the press,
    //     so no widget can activate under a scroll gesture;
    //   - mostly-horizontal move past the slop -> replay the press at the
    //     touch-down position and stream events normally (sliders keep working);
    //   - motionless hold                      -> replay the press (kept for
    //     press-and-hold interactions such as menu drag-reorder);
    //   - finger up before any of the above    -> replay press+release as a tap;
    //     the input queue trickles it over two frames so the click lands.
    //
    // Touches with no scrollable window under them (waterfall, top bar), on a
    // scrollbar, from a mouse/stylus, or blocked by a modal pass through with no
    // added latency. Timing and fling velocity use hardware event timestamps
    // (including historical samples), so classification survives render stalls.
    // Runs on the app thread like everything else here — no locking.
    // ---------------------------------------------------------------------------
    struct TouchScrollRecognizer {
        enum class State { IDLE, PENDING, PANNING, PASSTHROUGH, FLING };
        State state = State::IDLE;

        static constexpr float TOUCH_SLOP_DP         = 8.0f;    // Android standard touch slop
        static constexpr int   HOLD_TIMEOUT_MS       = 200;     // motionless press commits as press/long-press
        static constexpr float MIN_FLING_VEL_DP      = 50.0f;   // dp/s (Android ViewConfiguration)
        static constexpr float MAX_FLING_VEL_DP      = 6000.0f; // dp/s
        static constexpr float FLING_STOP_VEL_DP     = 30.0f;   // dp/s
        static constexpr float FLING_DECAY_TAU_SEC   = 0.4f;    // exponential decay time constant

        // Returns 1 if the event was consumed (do NOT forward to ImGui).
        int32_t handle(AInputEvent* ev) {
            if (AInputEvent_getType(ev) != AINPUT_EVENT_TYPE_MOTION) return 0;
            if (!ImGui::GetCurrentContext()) { state = State::IDLE; return 0; }

            int32_t action = AMotionEvent_getAction(ev) & AMOTION_EVENT_ACTION_MASK;

            // A second finger means pinch: drop any gesture in progress and let
            // the pinch recognizer (next in the chain) take over.
            if (action == AMOTION_EVENT_ACTION_POINTER_DOWN) {
                state = State::IDLE;
                return 0;
            }

            if (action == AMOTION_EVENT_ACTION_DOWN) {
                if (state != State::FLING) state = State::IDLE; // stale gesture (missed UP)
                // Mice and styluses keep desktop-style interaction.
                int32_t tool = AMotionEvent_getToolType(ev, 0);
                if (tool != AMOTION_EVENT_TOOL_TYPE_FINGER && tool != AMOTION_EVENT_TOOL_TYPE_UNKNOWN) return 0;
                float x = AMotionEvent_getX(ev, 0);
                float y = AMotionEvent_getY(ev, 0);
                ImGuiWindow* target = findScrollTarget(ImVec2(x, y));
                if (!target) return 0; // an unrelated fling (if any) keeps running
                // Touching the flinging window catches it: stop, and swallow the
                // tap so stopping a fling can't click a widget.
                bool caughtFling = (state == State::FLING) && (target->ID == targetId);
                targetId = target->ID;
                suppressTap = caughtFling;
                downX = x;
                downY = y;
                lastY = y;
                pendingScrollDelta = 0.0f;
                downTime = std::chrono::steady_clock::now();
                sampleHead = sampleCount = 0;
                pushSample(y, AMotionEvent_getEventTime(ev));
                state = State::PENDING;
                return 1; // withhold the press until the gesture is classified
            }

            if (state == State::IDLE || state == State::FLING) return 0;

            if (action == AMOTION_EVENT_ACTION_MOVE) {
                float x = AMotionEvent_getX(ev, 0);
                float y = AMotionEvent_getY(ev, 0);
                // Touch panels sample faster than events are delivered; the
                // intermediate samples ride along as history. Feed them all so
                // fling velocity is computed at full sensor rate.
                int32_t histCount = (int32_t)AMotionEvent_getHistorySize(ev);
                for (int32_t h = 0; h < histCount; h++) {
                    pushSample(AMotionEvent_getHistoricalY(ev, 0, h), AMotionEvent_getHistoricalEventTime(ev, h));
                }
                pushSample(y, AMotionEvent_getEventTime(ev));

                if (state == State::PENDING) {
                    float dx = x - downX;
                    float dy = y - downY;
                    if (std::max(fabsf(dx), fabsf(dy)) >= (TOUCH_SLOP_DP * style::uiScale)) {
                        if (fabsf(dy) > fabsf(dx)) {
                            state = State::PANNING;
                            lastY = y; // eat the slop distance: no content jump
                        }
                        else {
                            beginPassthrough();
                            return 0; // widget sees the press, then this motion
                        }
                    }
                    return 1;
                }
                if (state == State::PANNING) {
                    pendingScrollDelta += lastY - y; // content follows the finger
                    lastY = y;
                    return 1;
                }
                return 0; // PASSTHROUGH: stream normally
            }

            if (action == AMOTION_EVENT_ACTION_UP) {
                State s = state;
                state = State::IDLE;
                if (s == State::PENDING) {
                    if (!suppressTap) replayTap();
                    return 1;
                }
                if (s == State::PANNING) {
                    pushSample(AMotionEvent_getY(ev, 0), AMotionEvent_getEventTime(ev));
                    float v = -fingerVelocity(); // finger up = content up = scroll down
                    if (fabsf(v) >= (MIN_FLING_VEL_DP * style::uiScale)) {
                        float maxVel = (MAX_FLING_VEL_DP * style::uiScale);
                        flingVel = std::clamp(v, -maxVel, maxVel);
                        state = State::FLING;
                    }
                    return 1;
                }
                return 0; // PASSTHROUGH: ImGui gets the release
            }

            if (action == AMOTION_EVENT_ACTION_CANCEL) {
                // Gesture stolen by the system: no tap, no fling.
                int32_t consumed = (state == State::PASSTHROUGH) ? 0 : 1;
                state = State::IDLE;
                return consumed;
            }

            return (state == State::PASSTHROUGH) ? 0 : 1;
        }

        // Per-frame work: the hold timeout fires without events, pan deltas are
        // applied once per frame, and the fling animates. Call before NewFrame;
        // the scroll target set here is consumed by the window's Begin().
        void tick() {
            if (!ImGui::GetCurrentContext()) { state = State::IDLE; return; }
            if (state == State::IDLE) return; // nothing to animate; lastTickTime is refreshed on PENDING/PANNING before any fling
            auto now = std::chrono::steady_clock::now();
            float dt = std::chrono::duration<float>(now - lastTickTime).count();
            lastTickTime = now;

            if (state == State::PENDING) {
                if (now - downTime >= std::chrono::milliseconds(HOLD_TIMEOUT_MS)) {
                    beginPassthrough();
                }
            }
            else if (state == State::PANNING) {
                if (pendingScrollDelta != 0.0f) {
                    // Overflow past the edges is dropped, which rebases the
                    // gesture: pulling back responds immediately.
                    applyScroll(pendingScrollDelta);
                    pendingScrollDelta = 0.0f;
                }
            }
            else if (state == State::FLING) {
                dt = std::min(dt, 0.1f); // first-tick / stall protection
                bool moved = applyScroll(flingVel * dt);
                flingVel *= expf(-dt / FLING_DECAY_TAU_SEC);
                if (!moved || fabsf(flingVel) < (FLING_STOP_VEL_DP * style::uiScale)) {
                    state = State::IDLE;
                }
            }
        }

        // All remaining fields are initialized when the next DOWN starts.
        void reset() { state = State::IDLE; }

    private:
        ImGuiID targetId = 0;            // scrolled window, by ID: windows can vanish mid-gesture
        float downX = 0.0f, downY = 0.0f;
        float lastY = 0.0f;              // finger y already accounted for in pendingScrollDelta
        float pendingScrollDelta = 0.0f; // finger motion accumulated between frames
        bool suppressTap = false;        // touch caught a fling: swallow the tap
        float flingVel = 0.0f;           // scroll velocity in px/s (positive scrolls down)
        std::chrono::steady_clock::time_point downTime;
        std::chrono::steady_clock::time_point lastTickTime;

        // Finger samples for fling velocity, hardware-timestamped.
        static constexpr int MAX_SAMPLES = 32;
        static constexpr int64_t VELOCITY_HORIZON_NS = 100000000; // 100 ms
        struct Sample { float y; int64_t tNs; };
        Sample samples[MAX_SAMPLES];
        int sampleHead = 0, sampleCount = 0;

        // Resolve the window a vertical drag at `pos` should scroll, mirroring
        // ImGui's mouse-wheel routing. NULL means "don't intercept".
        static ImGuiWindow* findScrollTarget(ImVec2 pos) {
            ImGuiContext& g = *GImGui;

            // Top-most window under the touch. FindHoveredWindow() is not usable
            // here: it works off g.IO.MousePos, which is stale before touch-down.
            ImGuiWindow* hit = NULL;
            for (int i = g.Windows.Size - 1; i >= 0; i--) {
                ImGuiWindow* w = g.Windows[i];
                if (!w->Active || w->Hidden) continue;
                if (w->Flags & ImGuiWindowFlags_NoMouseInputs) continue;
                if (!w->OuterRectClipped.Contains(pos)) continue;
                hit = w;
                break;
            }
            if (!hit) return NULL;

            // A modal blocks windows outside its hierarchy (match hover rules).
            ImGuiWindow* modal = ImGui::GetTopMostPopupModal();
            if (modal && !ImGui::IsWindowChildOf(hit->RootWindow, modal, true)) return NULL;

            // A titled root window moves only from its title bar. Do not let a
            // scrollable body make the touch recognizer swallow that handle.
            ImGuiWindow* root = hit->RootWindow;
            if (!(root->Flags & ImGuiWindowFlags_NoTitleBar) && root->TitleBarRect().Contains(pos)) return NULL;

            // Scrollbars keep their native thumb-drag behavior.
            if ((hit->ScrollbarY && ImGui::GetWindowScrollbarRect(hit, ImGuiAxis_Y).Contains(pos)) ||
                (hit->ScrollbarX && ImGui::GetWindowScrollbarRect(hit, ImGuiAxis_X).Contains(pos))) return NULL;

            // Climb to the window the wheel would scroll.
            ImGuiWindow* w = hit;
            while ((w->Flags & ImGuiWindowFlags_ChildWindow) && (w->ScrollMax.y <= 0.0f || (w->Flags & ImGuiWindowFlags_NoScrollWithMouse))) {
                w = w->ParentWindow;
            }
            if (!w || w->ScrollMax.y <= 0.0f || (w->Flags & ImGuiWindowFlags_NoScrollWithMouse)) return NULL;

            // The waterfall-controls column is all vertical sliders; if it ever
            // overflows, drag-scrolling would fight them. Leave it native.
            if (strstr(w->Name, "WaterfallControls")) return NULL;
            return w;
        }

        // Returns true if the scroll moved by (approximately) the full delta.
        bool applyScroll(float delta) {
            ImGuiWindow* w = ImGui::FindWindowByID(targetId);
            if (!w || !w->Active) return false;
            float desired = w->Scroll.y + delta;
            float clamped = ImClamp(desired, 0.0f, w->ScrollMax.y);
            if (clamped != w->Scroll.y) ImGui::SetScrollY(w, clamped);
            return fabsf(desired - clamped) < 0.5f;
        }

        void beginPassthrough() {
            ImGuiIO& io = ImGui::GetIO();
            io.AddMousePosEvent(downX, downY);
            io.AddMouseButtonEvent(0, true);
            state = State::PASSTHROUGH;
        }

        void replayTap() {
            // Queued as pos+down, then up; the trickle queue spreads the pair
            // across two frames so the widget sees a full click.
            ImGuiIO& io = ImGui::GetIO();
            io.AddMousePosEvent(downX, downY);
            io.AddMouseButtonEvent(0, true);
            io.AddMouseButtonEvent(0, false);
        }

        void pushSample(float y, int64_t tNs) {
            samples[sampleHead] = { y, tNs };
            sampleHead = (sampleHead + 1) % MAX_SAMPLES;
            sampleCount = std::min(sampleCount + 1, MAX_SAMPLES);
        }

        // Finger velocity in px/s over the last ~100 ms of samples.
        float fingerVelocity() const {
            if (sampleCount < 2) return 0.0f;
            int newestIdx = (sampleHead + MAX_SAMPLES - 1) % MAX_SAMPLES;
            Sample newest = samples[newestIdx];
            Sample oldest = newest;
            for (int i = 1; i < sampleCount; i++) {
                const Sample& s = samples[(newestIdx + MAX_SAMPLES - i) % MAX_SAMPLES];
                if (newest.tNs - s.tNs > VELOCITY_HORIZON_NS) break;
                oldest = s;
            }
            int64_t dtNs = newest.tNs - oldest.tNs;
            if (dtNs < 1000000) return 0.0f; // < 1 ms: not enough signal
            return (newest.y - oldest.y) * 1e9f / (float)dtNs;
        }
    };

    static TouchScrollRecognizer touchScrollRecognizer;

    int32_t handleInputEvent(struct android_app* app, AInputEvent* inputEvent) {
        bool qsoPanelShown = gui::mainWindow.qsoMode == MobileMainWindow::VIEW_QSO ||
            (gui::mainWindow.qsoMode == MobileMainWindow::VIEW_CONFIG && gui::mainWindow.prevMode == MobileMainWindow::VIEW_QSO);
        ImGui_ImplAndroid_SetCaptureVolumeKeys(gui::volumeKeyActsAsPtt(
            sigpath::transmitter != nullptr,
            displaymenu::transcieverLayout != displaymenu::TRAL_NONE,
            qsoPanelShown));
        if (touchScrollRecognizer.handle(inputEvent)) return 1;
        return ImGui_ImplAndroid_HandleInputEvent(inputEvent);
    }

    int aquireWindow() {
        while (!app->window) {
            flog::warn("Waiting on the shitty window thing"); std::this_thread::sleep_for(std::chrono::milliseconds(30));
            int out_events;
            struct android_poll_source* out_data;

            while (ALooper_pollAll(0, NULL, &out_events, (void**)&out_data) >= 0) {
                // Process one event
                if (out_data != NULL) { out_data->process(app, out_data); }

                // Exit the app by returning from within the infinite loop
                if (app->destroyRequested != 0) {
                    return -1;
                }
            }
        }
        ANativeWindow_acquire(app->window);
        return 0;
    }

    int init(std::string resDir) {
        flog::warn("Backend init");

        // Get window
        aquireWindow();

        // EGL Init
        {
            _EglDisplay = eglGetDisplay(EGL_DEFAULT_DISPLAY);
            if (_EglDisplay == EGL_NO_DISPLAY)
                __android_log_print(ANDROID_LOG_ERROR, _LogTag, "%s", "eglGetDisplay(EGL_DEFAULT_DISPLAY) returned EGL_NO_DISPLAY");

            if (eglInitialize(_EglDisplay, 0, 0) != EGL_TRUE)
                __android_log_print(ANDROID_LOG_ERROR, _LogTag, "%s", "eglInitialize() returned with an error");

            const EGLint egl_attributes[] = { EGL_BLUE_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_RED_SIZE, 8, EGL_DEPTH_SIZE, 24, EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_NONE };
            EGLint num_configs = 0;
            if (eglChooseConfig(_EglDisplay, egl_attributes, nullptr, 0, &num_configs) != EGL_TRUE)
                __android_log_print(ANDROID_LOG_ERROR, _LogTag, "%s", "eglChooseConfig() returned with an error");
            if (num_configs == 0)
                __android_log_print(ANDROID_LOG_ERROR, _LogTag, "%s", "eglChooseConfig() returned 0 matching config");

            // Get the first matching config
            EGLConfig egl_config;
            eglChooseConfig(_EglDisplay, egl_attributes, &egl_config, 1, &num_configs);
            EGLint egl_format;
            eglGetConfigAttrib(_EglDisplay, egl_config, EGL_NATIVE_VISUAL_ID, &egl_format);
            ANativeWindow_setBuffersGeometry(app->window, 0, 0, egl_format);

            const EGLint egl_context_attributes[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
            _EglContext = eglCreateContext(_EglDisplay, egl_config, EGL_NO_CONTEXT, egl_context_attributes);

            if (_EglContext == EGL_NO_CONTEXT)
                __android_log_print(ANDROID_LOG_ERROR, _LogTag, "%s", "eglCreateContext() returned EGL_NO_CONTEXT");

            _EglSurface = eglCreateWindowSurface(_EglDisplay, egl_config, app->window, NULL);
            eglMakeCurrent(_EglDisplay, _EglSurface, _EglSurface, _EglContext);
        }

        // Setup Dear ImGui context
        IMGUI_CHECKVERSION();
        ImGui::CreateContext();
        ImPlot::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        (void)io;

        // Disable loading/saving of .ini file from disk.
        // FIXME: Consider using LoadIniSettingsFromMemory() / SaveIniSettingsToMemory() to save in appropriate location for Android.
        io.IniFilename = NULL;

        // Setup Platform/Renderer backends
        ImGui_ImplAndroid_Init(app->window);
        ImGui_ImplOpenGL3_Init("#version 300 es");

        return 0;
    }

    void beginFrame() {
        // Start the Dear ImGui frame
        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplAndroid_NewFrame();
        ImGui::NewFrame();
    }

    void render(bool vsync) {
        // Rendering
        ImGui::Render();
        auto dSize = ImGui::GetIO().DisplaySize;
        glViewport(0, 0, dSize.x, dSize.y);
        glClearColor(gui::themeManager.clearColor.x, gui::themeManager.clearColor.y, gui::themeManager.clearColor.z, gui::themeManager.clearColor.w);
        glClear(GL_COLOR_BUFFER_BIT);
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
        eglSwapBuffers(_EglDisplay, _EglSurface);
        if (glSleepTime != 0) {
            usleep(glSleepTime * 1000);
        }
    }

    // No screen pos to detect
    void getMouseScreenPos(double& x, double& y) { x = 0; y = 0; }
    void setMouseScreenPos(double x, double y) {}

    int renderLoop() {
        while (true) {
            int out_events;
            struct android_poll_source* out_data;

            while (ALooper_pollAll(0, NULL, &out_events, (void**)&out_data) >= 0) {
                // Process one event
                if (out_data != NULL) { out_data->process(app, out_data); }

                // Exit the app by returning from within the infinite loop
                if (app->destroyRequested != 0) {
                    flog::warn("ASKED TO EXIT");
                    exited = true;

                    // Stop SDR
                    gui::mainWindow.setPlayState(false);
                    return 0;
                }
            }

            if (_EglDisplay == EGL_NO_DISPLAY) { continue; }

            if (!pauseRendering) {
                // Apply touch drag-scroll and fling before ImGui begins the frame.
                touchScrollRecognizer.tick();

                // Initiate a new frame
                ImGuiIO& io = ImGui::GetIO();
                auto dsize = io.DisplaySize;

                // Poll Unicode characters via JNI
                // FIXME: do not call this every frame because of JNI overhead
                PollUnicodeChars();

                // Open on-screen (soft) input if requested by Dear ImGui
                static bool WantTextInputLast = false;
                if (io.WantTextInput && !WantTextInputLast)
                ShowSoftKeyboardInput();
                WantTextInputLast = io.WantTextInput;

                auto ctm = currentTimeNanos() / 1000;
                // Render
                beginFrame();
                
                if (dsize.x > 0 && dsize.y > 0) {
                    ImGui::SetNextWindowPos(ImVec2(0, 0));
                    ImGui::SetNextWindowSize(ImVec2(dsize.x, dsize.y));
                    gui::mainWindow.draw();
                }
                render();

                ctm = currentTimeNanos() / 1000 - ctm;
                lastDrawTimeBackend = ctm - lastDrawTime; // only glfw time.

            } else {
                std::this_thread::sleep_for(std::chrono::milliseconds(30));
            }
        }

        return 0;
    }

    int end() {
        // Cleanup
        touchScrollRecognizer.reset();
        ImGui_ImplOpenGL3_Shutdown();
        ImGui_ImplAndroid_Shutdown();
        ImPlot::DestroyContext();
        ImGui::DestroyContext();

        // Destroy all
        if (_EglDisplay != EGL_NO_DISPLAY) {
            eglMakeCurrent(_EglDisplay, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
            if (_EglContext != EGL_NO_CONTEXT) { eglDestroyContext(_EglDisplay, _EglContext); }
            if (_EglSurface != EGL_NO_SURFACE) { eglDestroySurface(_EglDisplay, _EglSurface); }
            eglTerminate(_EglDisplay);
        }

        _EglDisplay = EGL_NO_DISPLAY;
        _EglContext = EGL_NO_CONTEXT;
        _EglSurface = EGL_NO_SURFACE;

        if (app->window) { ANativeWindow_release(app->window); }

        return 0;
    }

    int ShowSoftKeyboardInput() {
        JavaVM* java_vm = app->activity->vm;
        JNIEnv* java_env = NULL;

        jint jni_return = java_vm->GetEnv((void**)&java_env, JNI_VERSION_1_6);
        if (jni_return == JNI_ERR)
            return -1;

        jni_return = java_vm->AttachCurrentThread(&java_env, NULL);
        if (jni_return != JNI_OK)
            return -2;

        jclass native_activity_clazz = java_env->GetObjectClass(app->activity->clazz);
        if (native_activity_clazz == NULL)
            return -3;

        jmethodID method_id = java_env->GetMethodID(native_activity_clazz, "showSoftInput", "()V");
        if (method_id == NULL)
            return -4;

        java_env->CallVoidMethod(app->activity->clazz, method_id);

        jni_return = java_vm->DetachCurrentThread();
        if (jni_return != JNI_OK)
            return -5;

        return 0;
    }

    int getDeviceFD(int& vid, int& pid, const std::vector<DevVIDPID>& allowedVidPids) {
        JavaVM* java_vm = app->activity->vm;
        JNIEnv* java_env = NULL;

        jint jni_return = java_vm->GetEnv((void**)&java_env, JNI_VERSION_1_6);
        if (jni_return == JNI_ERR)
            return -1;

        jni_return = java_vm->AttachCurrentThread(&java_env, NULL);
        if (jni_return != JNI_OK)
            return -1;

        jclass native_activity_clazz = java_env->GetObjectClass(app->activity->clazz);
        if (native_activity_clazz == NULL)
            return -1;

        jfieldID fd_field_id = java_env->GetFieldID(native_activity_clazz, "SDR_FD", "I");
        jfieldID vid_field_id = java_env->GetFieldID(native_activity_clazz, "SDR_VID", "I");
        jfieldID pid_field_id = java_env->GetFieldID(native_activity_clazz, "SDR_PID", "I");
        
        if (!vid_field_id || !vid_field_id || !pid_field_id)
            return -1;

        int fd = java_env->GetIntField(app->activity->clazz, fd_field_id);
        vid = java_env->GetIntField(app->activity->clazz, vid_field_id);
        pid = java_env->GetIntField(app->activity->clazz, pid_field_id);

        jni_return = java_vm->DetachCurrentThread();
        if (jni_return != JNI_OK)
            return -1;

        // If no vid/pid was given, just return successfully
        if (allowedVidPids.empty()) {
            return fd;
        }

        // Otherwise, check that the vid/pid combo is allowed
        for (auto const& vp : allowedVidPids) {
            if (vp.vid != vid || vp.pid != pid) { continue; }
            return fd;
        }

        return -1;
    }

    // Unfortunately, the native KeyEvent implementation has no getUnicodeChar() function.
    // Therefore, we implement the processing of KeyEvents in MainActivity.kt and poll
    // the resulting Unicode characters here via JNI and send them to Dear ImGui.
    int PollUnicodeChars() {
        JavaVM* java_vm = app->activity->vm;
        JNIEnv* java_env = NULL;

        jint jni_return = java_vm->GetEnv((void**)&java_env, JNI_VERSION_1_6);
        if (jni_return == JNI_ERR)
            return -1;

        jni_return = java_vm->AttachCurrentThread(&java_env, NULL);
        if (jni_return != JNI_OK)
            return -2;

        jclass native_activity_clazz = java_env->GetObjectClass(app->activity->clazz);
        if (native_activity_clazz == NULL)
            return -3;

        jmethodID method_id = java_env->GetMethodID(native_activity_clazz, "pollUnicodeChar", "()I");
        if (method_id == NULL)
            return -4;

        // Send the actual characters to Dear ImGui
        ImGuiIO& io = ImGui::GetIO();
        jint unicode_character;
        while ((unicode_character = java_env->CallIntMethod(app->activity->clazz, method_id)) != 0)
            io.AddInputCharacter(unicode_character);

        jni_return = java_vm->DetachCurrentThread();
        if (jni_return != JNI_OK)
            return -5;

        return 0;
    }

    std::string callStringGetter(const std::string &methodName) {
        JavaVM* java_vm = app->activity->vm;
        JNIEnv* java_env = NULL;

        jint jni_return = java_vm->GetEnv((void**)&java_env, JNI_VERSION_1_6);
        if (jni_return == JNI_ERR)
            throw std::runtime_error("Could not get JNI environment");

        jni_return = java_vm->AttachCurrentThread(&java_env, NULL);
        if (jni_return != JNI_OK)
            throw std::runtime_error("Could not attach to thread");

        jclass native_activity_clazz = java_env->GetObjectClass(app->activity->clazz);
        if (native_activity_clazz == NULL)
            throw std::runtime_error("Could not get MainActivity class");

        jmethodID method_id = java_env->GetMethodID(native_activity_clazz, methodName.c_str(), "()Ljava/lang/String;");
        if (method_id == NULL)
            throw std::runtime_error("Could not get method ID");

        jstring jstr = (jstring)java_env->CallObjectMethod(app->activity->clazz, method_id);

        const char* _str = java_env->GetStringUTFChars(jstr, NULL);
        std::string str(_str);
        java_env->ReleaseStringUTFChars(jstr, _str);

        jni_return = java_vm->DetachCurrentThread();
        if (jni_return != JNI_OK)
            throw std::runtime_error("Could not detach from thread");


        return str;
    }

    std::string getAppFilesDir() {
        return callStringGetter("getAppDir");
    }

    std::string getBatteryLevel() {
        return callStringGetter("getBatteryLevel");
    }

    std::string getCacheDir() {
        return callStringGetter("getThisCacheDir");
    }

    std::string getDisplayDensityStr() {
        return callStringGetter("getDisplayDensityStr");
    }

    std::string getAudioSinkIds() {
        return callStringGetter("getAudioSinkIds");
    }

    std::string getAudioSourceIds() {
        return callStringGetter("getAudioSourceIds");
    }

    std::string scanAudioDevices() {
        return callStringGetter("scanAudioDevices");
    }

    std::string startBtSco() {
        return callStringGetter("startBtSco");
    }

    std::string stopBtSco() {
        return callStringGetter("stopBtSco");
    }

    const std::vector<DevVIDPID> AIRSPY_VIDPIDS = {
        { 0x1d50, 0x60a1 }
    };

    const std::vector<DevVIDPID> AIRSPYHF_VIDPIDS = {
        { 0x03EB, 0x800C }
    };

    const std::vector<DevVIDPID> HACKRF_VIDPIDS = {
        { 0x1d50, 0x604b },
        { 0x1d50, 0x6089 },
        { 0x1d50, 0xcc15 }
    };

    const std::vector<DevVIDPID> HYDRASDR_VIDPIDS = {
        { 0x1d50, 0x60a1 },
        { 0x38af, 0x0001 }
    };

    const std::vector<DevVIDPID> RTL_SDR_VIDPIDS = {
        { 0x0bda, 0x2832 },
        { 0x0bda, 0x2838 },
        { 0x0413, 0x6680 },
        { 0x0413, 0x6f0f },
        { 0x0458, 0x707f },
        { 0x0ccd, 0x00a9 },
        { 0x0ccd, 0x00b3 },
        { 0x0ccd, 0x00b4 },
        { 0x0ccd, 0x00b5 },
        { 0x0ccd, 0x00b7 },
        { 0x0ccd, 0x00b8 },
        { 0x0ccd, 0x00b9 },
        { 0x0ccd, 0x00c0 },
        { 0x0ccd, 0x00c6 },
        { 0x0ccd, 0x00d3 },
        { 0x0ccd, 0x00d7 },
        { 0x0ccd, 0x00e0 },
        { 0x1554, 0x5020 },
        { 0x15f4, 0x0131 },
        { 0x15f4, 0x0133 },
        { 0x185b, 0x0620 },
        { 0x185b, 0x0650 },
        { 0x185b, 0x0680 },
        { 0x1b80, 0xd393 },
        { 0x1b80, 0xd394 },
        { 0x1b80, 0xd395 },
        { 0x1b80, 0xd397 },
        { 0x1b80, 0xd398 },
        { 0x1b80, 0xd39d },
        { 0x1b80, 0xd3a4 },
        { 0x1b80, 0xd3a8 },
        { 0x1b80, 0xd3af },
        { 0x1b80, 0xd3b0 },
        { 0x1d19, 0x1101 },
        { 0x1d19, 0x1102 },
        { 0x1d19, 0x1103 },
        { 0x1d19, 0x1104 },
        { 0x1f4d, 0xa803 },
        { 0x1f4d, 0xb803 },
        { 0x1f4d, 0xc803 },
        { 0x1f4d, 0xd286 },
        { 0x1f4d, 0xd803 }
    };
}


extern "C" {
    void android_main(struct android_app* app) {
        // Save app instance
        app->onAppCmd = backend::handleAppCmd;
        app->onInputEvent = backend::handleInputEvent;
        backend::app = app;


//        doDecode("/data/data/org.sdrpp.sdrpp/cache/sdrpp_ft8_mshv.wav.101");


        // Check if this is the first time we run or not
        if (backend::initialized) {
            flog::warn("android_main called again");
            backend::doPartialInit();
            backend::pauseRendering = false;
            backend::renderLoop();
            return;
        }
        backend::initialized = true;

        // Grab files dir
        std::string appdir = backend::getAppFilesDir();

        // Call main
        char* rootpath = new char[appdir.size() + 1];
        strcpy(rootpath, appdir.c_str());

        auto cacheDir = backend::getCacheDir();
        char* cacheDirPath = new char[cacheDir.size() + 1];
        strcpy(cacheDirPath, cacheDir.c_str());

        float displayDensity = atof(backend::getDisplayDensityStr().c_str());
        flog::info("Display density: %f", displayDensity);
        if (displayDensity != 0.0f) {
            displaymenu::displayDensity = displayDensity;
        }

        char* dummy[] = { "", "-r", rootpath, "-x", cacheDirPath };
        sdrpp_main(5, dummy);
    }



}
