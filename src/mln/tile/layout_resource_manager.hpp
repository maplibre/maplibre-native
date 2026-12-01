#pragma once

#include <map>
#include <memory>
#include <set>
#include <string>

#if MLN_WITH_PLUGINS
#include <mln/plugin/plugin_api.h>
#include <mln/util/chrono.hpp>

#include <cstdint>
#include <mutex>
#endif

namespace mln {

class FileSource;
class LayoutResource;

// The URLs a layout needs loaded before it builds its buckets, and the resources loaded from them. Only plugin layer
// types have layout resources, so without plugins both stay empty.
using LayoutResourceDependencies = std::set<std::string>;
using LayoutResourceMap = std::map<std::string, std::shared_ptr<const LayoutResource>>;

class LayoutResourceRequestor {
public:
    virtual ~LayoutResourceRequestor() = default;
    // Some or all of the requested resources, in one or more calls.
    virtual void onLayoutResourcesAvailable(LayoutResourceMap) = 0;
};

#if MLN_WITH_PLUGINS

class AsyncRequest;
class Response;

namespace plugin {
struct RegisteredLayer;
} // namespace plugin

// What a plugin layer type's create_resource made from a resource. Its destroy_resource frees it.
class PluginResourceHandle {
public:
    PluginResourceHandle(void* value_, mln_plugin_destroy_resource_fn destroy_)
        : value(value_),
          destroy(destroy_) {}
    ~PluginResourceHandle() { destroy(value); }
    PluginResourceHandle(const PluginResourceHandle&) = delete;
    PluginResourceHandle& operator=(const PluginResourceHandle&) = delete;

    void* const value;

private:
    const mln_plugin_destroy_resource_fn destroy;
};

// The bytes of a URL that a layout needs before it builds its buckets, shared by the tiles that use the URL.
// Each layer type makes its handle from the bytes once, through handle(). The handles live as long as the
// resource, which lives until the last tile that uses it lets it go.
class LayoutResource {
public:
    explicit LayoutResource(std::shared_ptr<const std::string> data_)
        : data(std::move(data_)) {}

    // Null when the URL could not be loaded.
    const std::shared_ptr<const std::string> data;

    // The handle that the layer type's create_resource makes from the bytes at url: made by the first call, on any
    // thread, and returned by every later call. Null when the URL could not be loaded or create_resource failed. A
    // null result is kept too, so create_resource runs at most once per layer type.
    std::shared_ptr<const PluginResourceHandle> handle(const plugin::RegisteredLayer&, const std::string& url) const;

private:
    mutable std::mutex mutex;
    mutable std::map<const plugin::RegisteredLayer*, std::shared_ptr<const PluginResourceHandle>> handles;
};

// Whether a resource handed to a tile has no data, because its URL could not be loaded. The tile asks for it again on
// its next parse, and gets it once the manager's retry time has passed.
inline bool isMissingLayoutResource(const std::shared_ptr<const LayoutResource>& resource) {
    return !resource || !resource->data;
}

// Loads layout resources through the file source and hands them to the tiles that asked for them. Runs on the
// render thread, except removeRequestor, which a tile's destructor can call on a worker thread. A URL is requested
// once while a tile uses its resource. A failed load is handed out as a resource without data. Until its retry time,
// which follows the file source's own retry rules, tiles that ask get the failure again without a new request.
class LayoutResourceManager {
public:
    LayoutResourceManager();
    ~LayoutResourceManager();

    void getResources(LayoutResourceRequestor&, const LayoutResourceDependencies&, FileSource*);
    void removeRequestor(LayoutResourceRequestor&);

private:
    struct Entry {
        // The tiles hold the resource; the entry only finds it while one of them does.
        std::weak_ptr<const LayoutResource> resource;
        std::unique_ptr<AsyncRequest> request;
        std::set<LayoutResourceRequestor*> requestors;
        bool loaded = false;
        bool failed = false;
        // Failed loads in a row, and when the URL may be requested again after the last one.
        uint32_t failures = 0;
        Timestamp retryAt;
    };

    void onResponse(const std::string& url, const Response&);
    // Drops the entries that no tile waits for or uses.
    void prune();

    // Requestors are called with the lock held, so that a tile destroyed on another thread is never called after
    // it removed itself. Recursive, because a file source can answer inside request().
    std::recursive_mutex mutex;
    std::map<std::string, Entry> entries;
};

#else

// Without plugins no layout has resource dependencies, so no tile asks for a resource.
inline bool isMissingLayoutResource(const std::shared_ptr<const LayoutResource>&) {
    return true;
}

class LayoutResourceManager {
public:
    void getResources(LayoutResourceRequestor&, const LayoutResourceDependencies&, FileSource*) {}
    void removeRequestor(LayoutResourceRequestor&) {}
};

#endif

} // namespace mln
