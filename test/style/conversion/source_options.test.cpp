#include <mln/test/util.hpp>

#include <mln/style/conversion/json.hpp>
#include <mln/style/conversion/source.hpp>
#include <mln/style/conversion/source_options.hpp>
#include <mln/style/sources/raster_dem_source.hpp>
#include <mln/util/tileset.hpp>

#include <mln/util/logging.hpp>

using namespace mln;
using namespace mln::style;
using namespace mln::style::conversion;

TEST(SourceOptions, Basic) {
    Error error;
    auto converted = convertJSON<SourceOptions>("{}", error);
    ASSERT_FALSE(converted);
}

TEST(SourceOptions, ErrorHandling) {
    Error error;
    auto converted = convertJSON<SourceOptions>(
        R"JSON({
        "encoding": "this isn't a valid encoding"
    })JSON",
        error);
    ASSERT_FALSE(converted);
    ASSERT_EQ(0, error.message.find("invalid encoding"));
}

TEST(SourceOptions, TerrariumEncodingParsed) {
    Error error;
    auto converted = convertJSON<SourceOptions>(
        R"JSON({
        "encoding": "terrarium"
    })JSON",
        error);
    ASSERT_EQ(converted.value().rasterEncoding, Tileset::RasterEncoding::Terrarium);
    ASSERT_FALSE(converted.value().vectorEncoding);
}

TEST(SourceOptions, MapboxEncodingParsed) {
    Error error;
    auto converted = convertJSON<SourceOptions>(
        R"JSON({
        "encoding": "mapbox"
    })JSON",
        error);
    ASSERT_EQ(converted.value().rasterEncoding, Tileset::RasterEncoding::Mapbox);
    ASSERT_FALSE(converted.value().vectorEncoding);
}

TEST(SourceOptions, MVTEncodingParsed) {
    Error error;
    auto converted = convertJSON<SourceOptions>(
        R"JSON({
        "encoding": "mvt"
    })JSON",
        error);
    ASSERT_EQ(converted.value().vectorEncoding, Tileset::VectorEncoding::Mapbox);
    ASSERT_FALSE(converted.value().rasterEncoding);
}

TEST(SourceOptions, MLTEncodingParsed) {
    Error error;
    auto converted = convertJSON<SourceOptions>(
        R"JSON({
        "encoding": "mlt"
    })JSON",
        error);
    ASSERT_EQ(converted.value().vectorEncoding, Tileset::VectorEncoding::MLT);
    ASSERT_FALSE(converted.value().rasterEncoding);
}

TEST(SourceOptions, ZoomRangeParsed) {
    Error error;
    auto converted = convertJSON<SourceOptions>(
        R"JSON({
        "minzoom": 5,
        "maxzoom": 14
    })JSON",
        error);
    ASSERT_TRUE(converted);
    ASSERT_EQ(converted->minzoom, 5);
    ASSERT_EQ(converted->maxzoom, 14);
    ASSERT_FALSE(converted->rasterEncoding);
    ASSERT_FALSE(converted->vectorEncoding);
}

TEST(SourceOptions, ZoomRangeAlongsideEncoding) {
    Error error;
    auto converted = convertJSON<SourceOptions>(
        R"JSON({
        "encoding": "terrarium",
        "maxzoom": 15
    })JSON",
        error);
    ASSERT_TRUE(converted);
    ASSERT_EQ(converted->rasterEncoding, Tileset::RasterEncoding::Terrarium);
    ASSERT_FALSE(converted->minzoom);
    ASSERT_EQ(converted->maxzoom, 15);
}

TEST(SourceOptions, InvalidMaxzoomType) {
    Error error;
    auto converted = convertJSON<SourceOptions>(
        R"JSON({
        "maxzoom": "high"
    })JSON",
        error);
    ASSERT_FALSE(converted);
    ASSERT_EQ(0, error.message.find("invalid maxzoom"));
}

TEST(SourceOptions, ZoomOutOfRange) {
    Error error;
    ASSERT_FALSE(convertJSON<SourceOptions>(R"JSON({ "minzoom": -1 })JSON", error));
    ASSERT_EQ(0, error.message.find("invalid minzoom"));
    ASSERT_FALSE(convertJSON<SourceOptions>(R"JSON({ "maxzoom": 300 })JSON", error));
    ASSERT_EQ(0, error.message.find("invalid maxzoom"));
}

// Through the style's source conversion: an invalid inline zoom rejects a raster-dem source instead
// of building it without its options, which decoded a terrarium DEM as Mapbox with nothing logged.
TEST(SourceOptions, RasterDEMSourceWithAnInvalidZoomIsRejected) {
    Error error;
    const auto source = convertJSON<std::unique_ptr<Source>>(
        R"JSON({ "type": "raster-dem", "url": "mbtiles://dem", "encoding": "terrarium", "maxzoom": "16" })JSON",
        error,
        "dem");
    ASSERT_FALSE(source);
    ASSERT_EQ(0, error.message.find("invalid maxzoom"));
}

// An unknown encoding rejected the options the same way, and the source silently fell back to Mapbox.
TEST(SourceOptions, RasterDEMSourceWithAnInvalidEncodingIsRejected) {
    Error error;
    const auto source = convertJSON<std::unique_ptr<Source>>(
        R"JSON({ "type": "raster-dem", "url": "mbtiles://dem", "encoding": "terarium" })JSON", error, "dem");
    ASSERT_FALSE(source);
    ASSERT_EQ(0, error.message.find("invalid encoding"));
}

// Valid options, or none at all, still build the source.
TEST(SourceOptions, RasterDEMSourceWithValidOrNoOptions) {
    Error error;
    ASSERT_TRUE(convertJSON<std::unique_ptr<Source>>(
        R"JSON({ "type": "raster-dem", "url": "mbtiles://dem", "encoding": "terrarium", "maxzoom": 16 })JSON",
        error,
        "dem"));
    ASSERT_TRUE(convertJSON<std::unique_ptr<Source>>(
        R"JSON({ "type": "raster-dem", "url": "mbtiles://dem" })JSON", error, "dem"));
}

// A raster source takes inline zooms too, and rejects an invalid one, as vector sources do.
TEST(SourceOptions, RasterSourceZooms) {
    Error error;
    ASSERT_TRUE(convertJSON<std::unique_ptr<Source>>(
        R"JSON({ "type": "raster", "url": "mbtiles://imagery", "minzoom": 2, "maxzoom": 18 })JSON", error, "imagery"));
    ASSERT_FALSE(convertJSON<std::unique_ptr<Source>>(
        R"JSON({ "type": "raster", "url": "mbtiles://imagery", "minzoom": "low" })JSON", error, "imagery"));
    ASSERT_EQ(0, error.message.find("invalid minzoom"));
}

TEST(SourceOptions, TileSourceVolatileEnabled) {
    for (const auto* json : {
             R"JSON({ "type": "vector", "url": "https://example.test/tiles.json", "volatile": true })JSON",
             R"JSON({ "type": "vector", "tiles": ["https://example.test/{z}/{x}/{y}.pbf"], "volatile": true })JSON",
             R"JSON({ "type": "raster", "url": "https://example.test/tiles.json", "volatile": true })JSON",
             R"JSON({ "type": "raster-dem", "url": "https://example.test/tiles.json", "volatile": true })JSON",
         }) {
        SCOPED_TRACE(json);
        Error error;
        const auto source = convertJSON<std::unique_ptr<Source>>(json, error, "tiles");
        ASSERT_TRUE(source) << error.message;
        EXPECT_TRUE((*source)->isVolatile());
    }
}

TEST(SourceOptions, TileSourceVolatileDefaultsToFalse) {
    for (const auto* json : {
             R"JSON({ "type": "vector", "url": "https://example.test/tiles.json" })JSON",
             R"JSON({ "type": "vector", "url": "https://example.test/tiles.json", "volatile": false })JSON",
         }) {
        SCOPED_TRACE(json);
        Error error;
        const auto source = convertJSON<std::unique_ptr<Source>>(json, error, "tiles");
        ASSERT_TRUE(source) << error.message;
        EXPECT_FALSE((*source)->isVolatile());
    }
}

// A non-boolean value rejects the source, as an invalid zoom or encoding does.
TEST(SourceOptions, TileSourceWithAnInvalidVolatileIsRejected) {
    for (const auto* json : {
             R"JSON({ "type": "vector", "url": "https://example.test/tiles.json", "volatile": "true" })JSON",
             R"JSON({ "type": "raster", "url": "https://example.test/tiles.json", "volatile": 1 })JSON",
             R"JSON({ "type": "raster-dem", "url": "https://example.test/tiles.json", "volatile": null })JSON",
         }) {
        SCOPED_TRACE(json);
        Error error;
        EXPECT_FALSE(convertJSON<std::unique_ptr<Source>>(json, error, "tiles"));
        EXPECT_EQ("source volatile must be a boolean", error.message);
    }
}
