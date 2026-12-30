#pragma once

#include <mln/actor/actor_ref.hpp>
#include <mln/actor/scheduler.hpp>
#include <mln/util/image.hpp>

#include <memory>
#include <mutex>
#include <utility>
#include <optional>

#include <jni/jni.hpp>
#include <android/native_window.h>

namespace mln {

template <class>
class ActorRef;
class Mailbox;
class Renderer;
class RendererBackend;
class RendererObserver;
class ThreadPool;
class UpdateParameters;

namespace android {

class AndroidRendererBackend;

class AndroidSurface {
public:
    static constexpr auto Name() { return "android/view/Surface"; };
};

/**
 * The MapRenderer is a peer class that encapsulates the actions
 * performed on the GL Thread.
 *
 * The public methods are safe to call from the main thread, others are not.
 *
 * NOTE: Any derived class must invalidate `weakFactory` in the destructor
 */
class MapRenderer final : public Scheduler {
public:
    static constexpr auto Name() { return "org/maplibre/android/maps/renderer/MapRenderer"; };

    static void registerNative(jni::JNIEnv&);

    static MapRenderer& getNativePeer(JNIEnv&, const jni::Object<MapRenderer>&);

    MapRenderer(jni::JNIEnv& _env,
                const jni::Object<MapRenderer>&,
                jni::jfloat pixelRatio,
                const jni::String& localIdeographFontFamily,
                const jni::String& shaderCacheDirectory);

    ~MapRenderer() override;

    // Resets the renderer to clean up on the calling thread
    void reset();

    // Takes the RendererObserver by shared_ptr so we
    // don't have to make the header public. Use
    // this instead of Renderer#setObserver directly
    void setObserver(std::shared_ptr<RendererObserver>);

    // Sets the new update parameters to use on subsequent
    // renders. Be sure to trigger a render with
    // requestRender().
    void update(std::shared_ptr<UpdateParameters>);

    // Gives a handle to the Renderer to enable actions on
    // any thread.
    std::optional<ActorRef<Renderer>> actor();

    // From Scheduler. Schedules by using callbacks to the
    // JVM to process the mailbox on the right thread.
    void schedule(std::function<void()>&& scheduled) override;
    void schedule(const util::SimpleIdentity, std::function<void()>&& fn) override { schedule(std::move(fn)); };

    mapbox::base::WeakPtr<Scheduler> makeWeakPtr() override { return weakFactory.makeWeakPtr(); }

    // Wait for the queue to be empty
    void waitForEmpty(const util::SimpleIdentity tag) override;

    void requestRender();
    void requestRender(JNIEnv&, jni::Local<jni::Object<MapRenderer>>&);

    // Snapshot - requires a RunLoop on the calling thread
    using SnapshotCallback = std::function<void(PremultipliedImage)>;
    void requestSnapshot(SnapshotCallback);

    AndroidRendererBackend& getRendererBackend() const { return *backend; }
    const TaggedScheduler& getThreadPool() const { return threadPool; }

    void SetAsyncRendererCleanup(bool value) { asyncRendererCleanup = value; }

protected:
    // Called from the GL Thread //

    void scheduleSnapshot(std::unique_ptr<SnapshotCallback>);

    // Allows derived classes to invalidate weak pointers in
    // their destructor before their own members are torn down.
    void invalidateWeakPtrsEarly() { weakFactory.invalidateWeakPtrs(); }

private:
    struct MailboxData {
        explicit MailboxData(Scheduler*);
        void reset();
        std::shared_ptr<Mailbox> getMailbox() const noexcept;

    private:
        Scheduler* scheduler;
        // getMailbox() is called from the main thread and the render thread, reset() from the render thread
        mutable std::mutex mutex;
        mutable std::shared_ptr<Mailbox> mailbox;
    };
    // Called from the GL Thread //

    // Resets the renderer
    void resetRenderer();

    // Renders a frame.
    void render(JNIEnv&);

    void onSurfaceCreated(JNIEnv&, const jni::Object<AndroidSurface>& surface);

    void onSurfaceChanged(JNIEnv&, jint width, jint height);

    void onSurfaceDestroyed(JNIEnv&);

    void saveShaderCache(JNIEnv&);

private:
    // Called on either Main or render thread //
    void onRendererReset(JNIEnv&);

    void setSwapBehaviorFlush(JNIEnv&, jboolean flush);

    void setAntialiasingSampleCount(JNIEnv&, jint sampleCount);

private:
    jni::WeakReference<jni::Object<MapRenderer>, jni::EnvAttachingDeleter> javaPeer;

    float pixelRatio;
    std::optional<std::string> localIdeographFontFamily;

    TaggedScheduler threadPool;
    MailboxData mailboxData;

    std::mutex initialisationMutex;
    std::shared_ptr<RendererObserver> rendererObserver;

    std::unique_ptr<AndroidRendererBackend> backend;
    std::unique_ptr<Renderer> renderer;
    std::unique_ptr<ActorRef<Renderer>> rendererRef;

    using UniqueANativeWindow = std::unique_ptr<ANativeWindow, std::function<void(ANativeWindow*)>>;
    UniqueANativeWindow window;

    std::shared_ptr<UpdateParameters> updateParameters;
    std::mutex updateMutex;

    std::atomic<bool> destroyed{false};

    std::unique_ptr<SnapshotCallback> snapshotCallback;

    bool framebufferSizeChanged = false;
    bool swapBehaviorFlush = false;
    uint32_t antialiasingSampleCount = 1;
    bool asyncRendererCleanup = false;

    mapbox::base::WeakPtrFactory<Scheduler> weakFactory{this};
    // Do not add members here, see `WeakPtrFactory`
};

} // namespace android
} // namespace mln
