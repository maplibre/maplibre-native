#include <mln/test/util.hpp>
#include <mln/test/fake_file_source.hpp>
#include <mln/tile/raster_tile.hpp>
#include <mln/tile/tile_loader_impl.hpp>

#include <mln/style/style.hpp>
#include <mln/util/run_loop.hpp>
#include <mln/map/transform.hpp>
#include <mln/annotation/annotation_manager.hpp>
#include <mln/renderer/tile_parameters.hpp>
#include <mln/renderer/buckets/raster_bucket.hpp>
#include <mln/renderer/image_manager.hpp>
#include <mln/text/glyph_manager.hpp>
#include <mln/gfx/dynamic_texture_atlas.hpp>

using namespace mln;

class RasterTileTest {
public:
    util::SimpleIdentity uniqueID;
    std::shared_ptr<FileSource> fileSource = std::make_shared<FakeFileSource>();
    TransformState transformState;
    util::RunLoop loop;
    AnnotationManager annotationManager{style};
    std::shared_ptr<ImageManager> imageManager = ImageManager::create();
    std::shared_ptr<GlyphManager> glyphManager = std::make_shared<GlyphManager>();
    gfx::DynamicTextureAtlasPtr dynamicTextureAtlas;

    Tileset tileset{{"https://example.com"}, {0, 22}, "none"};
    TileParameters tileParameters;
    style::Style style;

    RasterTileTest()
        : tileParameters{.pixelRatio = 1.0,
                         .debugOptions = MapDebugOptions(),
                         .transformState = transformState,
                         .fileSource = fileSource,
                         .mode = MapMode::Continuous,
                         .annotationManager = annotationManager.makeWeakPtr(),
                         .imageManager = imageManager,
                         .glyphManager = glyphManager,
                         .prefetchZoomDelta = 0,
                         .threadPool = {Scheduler::GetBackground(), uniqueID},
                         .dynamicTextureAtlas = dynamicTextureAtlas},
          style{fileSource, 1, tileParameters.threadPool} {}
};

TEST(RasterTile, setError) {
    RasterTileTest test;
    RasterTile tile(OverscaledTileID(0, 0, 0), "testSource", test.tileParameters, test.tileset);
    tile.setError(std::make_exception_ptr(std::runtime_error("test")));
    EXPECT_FALSE(tile.isRenderable());
    EXPECT_TRUE(tile.isLoaded());
    EXPECT_TRUE(tile.isComplete());
}

TEST(RasterTile, onError) {
    RasterTileTest test;
    RasterTile tile(OverscaledTileID(0, 0, 0), "testSource", test.tileParameters, test.tileset);
    tile.onError(std::make_exception_ptr(std::runtime_error("test")), 0);
    EXPECT_FALSE(tile.isRenderable());
    EXPECT_TRUE(tile.isLoaded());
    EXPECT_TRUE(tile.isComplete());
}

TEST(RasterTile, onParsed) {
    RasterTileTest test;
    RasterTile tile(OverscaledTileID(0, 0, 0), "testSource", test.tileParameters, test.tileset);
    tile.onParsed(std::make_unique<RasterBucket>(PremultipliedImage{}), 0);
    EXPECT_TRUE(tile.isRenderable());
    EXPECT_TRUE(tile.isLoaded());
    EXPECT_TRUE(tile.isComplete());

    // Make sure that once we've had a renderable tile and then receive
    // erroneous data, we retain the previously rendered data and keep the tile
    // renderable.
    tile.setError(std::make_exception_ptr(std::runtime_error("Connection offline")));
    EXPECT_TRUE(tile.isRenderable());
    EXPECT_TRUE(tile.isLoaded());
    EXPECT_TRUE(tile.isComplete());

    // Then simulate a parsing failure and make sure that we keep it renderable
    // in this situation as well.
    tile.onError(std::make_exception_ptr(std::runtime_error("Parse error")), 0);
    ASSERT_TRUE(tile.isRenderable());
    EXPECT_TRUE(tile.isLoaded());
    EXPECT_TRUE(tile.isComplete());
}

TEST(RasterTile, onParsedEmpty) {
    RasterTileTest test;
    RasterTile tile(OverscaledTileID(0, 0, 0), "testSource", test.tileParameters, test.tileset);
    tile.onParsed(nullptr, 0);
    EXPECT_FALSE(tile.isRenderable());
    EXPECT_TRUE(tile.isLoaded());
    EXPECT_TRUE(tile.isComplete());
}

namespace {
class CacheOnlyFakeFileSource : public FakeFileSource {
public:
    bool supportsCacheOnlyRequests() const override { return true; }
};

struct LoadingTile {
    unsigned dataUpdates = 0;
    std::shared_ptr<const std::string> data;
    void setData(std::shared_ptr<const std::string> value) {
        ++dataUpdates;
        data = std::move(value);
    }
    void setError(std::exception_ptr) { ADD_FAILURE() << "Unexpected tile error"; }
    void setTriedCache() {}
    void onTileAction(TileOperation) {}
    void setMetadata(std::optional<Timestamp>, std::optional<Timestamp>) {}
};
} // namespace

TEST(TileLoader, RevalidateExpiredNoContent) {
    RasterTileTest test;
    auto source = std::make_shared<CacheOnlyFakeFileSource>();
    test.tileParameters.fileSource = source;
    LoadingTile tile;
    TileLoader<LoadingTile> loader(tile, OverscaledTileID(0, 0, 0), test.tileParameters, test.tileset);
    loader.setNecessity(TileNecessity::Required);

    ASSERT_EQ(source->requests.size(), 1u);
    EXPECT_EQ(source->requests.front()->resource.loadingMethod, Resource::LoadingMethod::CacheOnly);

    Response cached;
    cached.noContent = true;
    cached.mustRevalidate = true;
    cached.expires = util::now() - Seconds(1);
    cached.etag = "empty";
    cached.error = std::make_unique<Response::Error>(Response::Error::Reason::NotFound,
                                                     "Cached resource is unusable");
    ASSERT_TRUE(source->respond(Resource::Kind::Tile, cached));
    EXPECT_EQ(tile.dataUpdates, 0u);

    ASSERT_EQ(source->requests.size(), 1u);
    EXPECT_EQ(source->requests.front()->resource.loadingMethod, Resource::LoadingMethod::NetworkOnly);
    EXPECT_EQ(source->requests.front()->resource.priorEtag, cached.etag);

    Response revalidated;
    revalidated.notModified = true;
    revalidated.expires = util::now() + Seconds(60);
    ASSERT_TRUE(source->respond(Resource::Kind::Tile, revalidated));
    EXPECT_EQ(tile.dataUpdates, 1u);
    EXPECT_FALSE(tile.data);

    loader.setNecessity(TileNecessity::Optional);
    loader.setNecessity(TileNecessity::Required);
    ASSERT_TRUE(source->respond(Resource::Kind::Tile, revalidated));
    EXPECT_EQ(tile.dataUpdates, 1u);
}

TEST(TileLoader, ColdNotModifiedDoesNotInstallEmptyTile) {
    RasterTileTest test;
    auto source = std::make_shared<CacheOnlyFakeFileSource>();
    test.tileParameters.fileSource = source;
    LoadingTile tile;
    TileLoader<LoadingTile> loader(tile, OverscaledTileID(0, 0, 0), test.tileParameters, test.tileset);
    loader.setNecessity(TileNecessity::Required);

    Response missing;
    missing.noContent = true;
    missing.error = std::make_unique<Response::Error>(Response::Error::Reason::NotFound,
                                                      "Not found in offline database");
    ASSERT_TRUE(source->respond(Resource::Kind::Tile, missing));

    Response revalidated;
    revalidated.notModified = true;
    ASSERT_TRUE(source->respond(Resource::Kind::Tile, revalidated));
    EXPECT_EQ(tile.dataUpdates, 0u);
}

TEST(TileLoader, RevalidateAlreadyUsableNoContent) {
    RasterTileTest test;
    auto source = std::make_shared<CacheOnlyFakeFileSource>();
    test.tileParameters.fileSource = source;
    LoadingTile tile;
    TileLoader<LoadingTile> loader(tile, OverscaledTileID(0, 0, 0), test.tileParameters, test.tileset);
    loader.setNecessity(TileNecessity::Required);

    Response cached;
    cached.noContent = true;
    cached.etag = "empty";
    ASSERT_TRUE(source->respond(Resource::Kind::Tile, cached));
    EXPECT_EQ(tile.dataUpdates, 1u);
    EXPECT_FALSE(tile.data);

    Response revalidated;
    revalidated.notModified = true;
    ASSERT_TRUE(source->respond(Resource::Kind::Tile, revalidated));
    EXPECT_EQ(tile.dataUpdates, 1u);
}

TEST(TileLoader, RevalidationWithNewDataClearsPriorNoContent) {
    RasterTileTest test;
    auto source = std::make_shared<CacheOnlyFakeFileSource>();
    test.tileParameters.fileSource = source;
    LoadingTile tile;
    TileLoader<LoadingTile> loader(tile, OverscaledTileID(0, 0, 0), test.tileParameters, test.tileset);
    loader.setNecessity(TileNecessity::Required);

    Response cached;
    cached.noContent = true;
    cached.mustRevalidate = true;
    cached.expires = util::now() - Seconds(1);
    cached.etag = "empty";
    cached.error = std::make_unique<Response::Error>(Response::Error::Reason::NotFound,
                                                     "Cached resource is unusable");
    ASSERT_TRUE(source->respond(Resource::Kind::Tile, cached));

    Response newData;
    newData.data = std::make_shared<std::string>("new");
    newData.etag = "new";
    ASSERT_TRUE(source->respond(Resource::Kind::Tile, newData));
    EXPECT_EQ(tile.dataUpdates, 1u);
    EXPECT_EQ(tile.data, newData.data);

    loader.setNecessity(TileNecessity::Optional);
    loader.setNecessity(TileNecessity::Required);
    Response revalidated;
    revalidated.notModified = true;
    ASSERT_TRUE(source->respond(Resource::Kind::Tile, revalidated));
    EXPECT_EQ(tile.dataUpdates, 1u);
    EXPECT_EQ(tile.data, newData.data);
}
