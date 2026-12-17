#include <mln/map/transform_state.hpp>
#include <mln/math/log2.hpp>
#include <mln/renderer/buckets/raster_bucket.hpp>
#include <mln/renderer/paint_parameters.hpp>
#include <mln/renderer/render_tile.hpp>
#include <mln/renderer/sources/render_image_source.hpp>
#include <mln/renderer/tile_parameters.hpp>
#include <mln/renderer/render_static_data.hpp>
#include <mln/gfx/cull_face_mode.hpp>
#include <mln/util/constants.hpp>
#include <mln/util/instrumentation.hpp>
#include <mln/util/logging.hpp>
#include <mln/util/tile_coordinate.hpp>
#include <mln/util/tile_cover.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace mln {

using namespace style;

namespace {

// Cells per side of the mesh that an image is drawn with when its warp is blended towards the
// bilinear one. Two triangles take a purely projective warp exactly, because the shaders divide by
// its denominator per fragment, and an affine one, but not the bilinear one. Matches maplibre-gl-js.
constexpr uint16_t imageMeshCells = 16;

// How much a warp may foreshorten the image, as the ratio between the largest and the smallest
// homogeneous denominator over the quad, while staying purely projective, and the ratio at which
// it is taken to be purely bilinear. These match maplibre-gl-js.
constexpr double projectiveForeshortening = 4.0;
constexpr double bilinearForeshortening = 512.0;

/// How the image is warped onto its corners: the perspective terms of the projective mapping from
/// the unit square onto the corners, with the denominator normalized to one at the top left, and how
/// far that mapping is blended towards the bilinear one.
struct ImageWarp {
    double perspectiveX = 0.0;
    double perspectiveY = 0.0;
    double bilinear = 1.0;
};

bool isParallelogram(const GeometryCoordinates& corners) {
    return corners[0].x + corners[2].x == corners[1].x + corners[3].x &&
           corners[0].y + corners[2].y == corners[1].y + corners[3].y;
}

// The projective warp is the perspective view of a plane, so it is the one a photograph wants. It
// blends towards the bilinear warp as a corner approaches the diagonal between its neighbours, and
// a concave, self-crossing or collinear quad, which no perspective view produces, is bilinear.
// See Paul S. Heckbert, "Fundamentals of Texture Mapping and Image Warping", 1989, section 2.2.3.
ImageWarp calculateImageWarp(const GeometryCoordinates& corners) {
    if (isParallelogram(corners)) {
        return {};
    }
    const auto& topLeft = corners[0];
    const auto& topRight = corners[1];
    const auto& bottomRight = corners[2];
    const auto& bottomLeft = corners[3];
    const double sumX = topLeft.x - topRight.x + bottomRight.x - bottomLeft.x;
    const double sumY = topLeft.y - topRight.y + bottomRight.y - bottomLeft.y;
    const double rightX = topRight.x - bottomRight.x;
    const double rightY = topRight.y - bottomRight.y;
    const double downX = bottomLeft.x - bottomRight.x;
    const double downY = bottomLeft.y - bottomRight.y;
    const double determinant = rightX * downY - rightY * downX;
    const double perspectiveX = (sumX * downY - downX * sumY) / determinant;
    const double perspectiveY = (rightX * sumY - sumX * rightY) / determinant;
    if (!std::isfinite(perspectiveX) || !std::isfinite(perspectiveY)) {
        return {};
    }

    // The denominator at the four corners. It stays positive over the whole quad exactly while the
    // quad is a perspective view of the image, and its spread is how much the image foreshortens.
    const std::array<double, 4> denominators = {
        1.0, 1.0 + perspectiveX, 1.0 + perspectiveX + perspectiveY, 1.0 + perspectiveY};
    const auto [minimum, maximum] = std::minmax_element(denominators.begin(), denominators.end());
    const double foreshortening = *maximum / *minimum;
    if (std::isnan(foreshortening) || foreshortening < 1.0 || foreshortening > bilinearForeshortening) {
        return {};
    }
    const double blend = std::max(
        0.0,
        (1.0 - projectiveForeshortening / foreshortening) / (1.0 - projectiveForeshortening / bilinearForeshortening));
    if (blend >= 1.0) {
        return {};
    }
    return {.perspectiveX = perspectiveX, .perspectiveY = perspectiveY, .bilinear = blend};
}

// Where the point (u, v) of the image lands between the corners.
Point<double> warpPoint(const GeometryCoordinates& corners, const ImageWarp& warp, double u, double v) {
    const Point<double> topLeft{static_cast<double>(corners[0].x), static_cast<double>(corners[0].y)};
    const Point<double> topRight{static_cast<double>(corners[1].x), static_cast<double>(corners[1].y)};
    const Point<double> bottomRight{static_cast<double>(corners[2].x), static_cast<double>(corners[2].y)};
    const Point<double> bottomLeft{static_cast<double>(corners[3].x), static_cast<double>(corners[3].y)};

    const Point<double> bilinear = (topLeft * (1.0 - u) + topRight * u) * (1.0 - v) +
                                   (bottomLeft * (1.0 - u) + bottomRight * u) * v;
    const double denominator = warp.perspectiveX * u + warp.perspectiveY * v + 1.0;
    const Point<double> acrossTop = topRight - topLeft + topRight * warp.perspectiveX;
    const Point<double> downLeft = bottomLeft - topLeft + bottomLeft * warp.perspectiveY;
    const Point<double> projective = (acrossTop * u + downLeft * v + topLeft) / denominator;
    return projective * (1.0 - warp.bilinear) + bilinear * warp.bilinear;
}

int16_t toVertexCoordinate(double value) {
    return static_cast<int16_t>(
        std::clamp<long>(std::lround(value), std::numeric_limits<int16_t>::min(), std::numeric_limits<int16_t>::max()));
}

} // namespace

ImageSourceRenderData::~ImageSourceRenderData() = default;

void ImageSourceRenderData::upload(gfx::UploadPass& uploadPass) const {
    if (bucket && bucket->needsUpload()) {
        bucket->upload(uploadPass);
    }
}

RenderImageSource::RenderImageSource(Immutable<style::ImageSource::Impl> impl_)
    : RenderSource(std::move(impl_)) {}

RenderImageSource::~RenderImageSource() = default;

const style::ImageSource::Impl& RenderImageSource::impl() const {
    return static_cast<const style::ImageSource::Impl&>(*baseImpl);
}

bool RenderImageSource::isLoaded() const {
    return !!bucket;
}

std::unique_ptr<RenderItem> RenderImageSource::createRenderItem() {
    assert(renderData);
    return std::move(renderData);
}

void RenderImageSource::prepare(const SourcePrepareParameters&) {
    MLN_TRACE_FUNC();
    assert(!renderData);
    if (!isLoaded()) {
        renderData = std::make_unique<ImageSourceRenderData>(
            bucket, std::vector<UnwrappedTileID>{}, std::vector<UnwrappedTileID>{}, baseImpl->id);
        return;
    }

    renderData = std::make_unique<ImageSourceRenderData>(bucket, tileIds, cover, baseImpl->id);
}

std::unordered_map<std::string, std::vector<Feature>> RenderImageSource::queryRenderedFeatures(
    const ScreenLineString&,
    const TransformState&,
    const std::unordered_map<std::string, const RenderLayer*>&,
    const RenderedQueryOptions&,
    const GlobalStateMap*,
    const mat4&) const {
    return std::unordered_map<std::string, std::vector<Feature>>{};
}

std::vector<Feature> RenderImageSource::querySourceFeatures(const SourceQueryOptions&, const GlobalStateMap*) const {
    return {};
}

void RenderImageSource::update(Immutable<style::Source::Impl> baseImpl_,
                               const std::vector<Immutable<LayerProperties>>&,
                               const bool needsRendering,
                               const bool,
                               const TileParameters& parameters) {
    enabled = needsRendering;
    if (!needsRendering) {
        return;
    }

    auto transformState = parameters.transformState;
    std::swap(baseImpl, baseImpl_);

    auto coords = impl().getCoordinates();
    std::shared_ptr<PremultipliedImage> image = impl().getImage();

    if (!image || !image->valid()) {
        enabled = false;
        return;
    }

    // Compute the z0 tile coordinates for the given LatLngs
    TileCoordinatePoint nePoint = {-INFINITY, -INFINITY};
    TileCoordinatePoint swPoint = {INFINITY, INFINITY};
    std::vector<TileCoordinatePoint> tileCoordinates;
    for (LatLng latLng : coords) {
        auto point = TileCoordinate::fromLatLng(0, latLng).p;
        tileCoordinates.push_back(point);
        swPoint.x = std::min(swPoint.x, point.x);
        nePoint.x = std::max(nePoint.x, point.x);
        swPoint.y = std::min(swPoint.y, point.y);
        nePoint.y = std::max(nePoint.y, point.y);
    }

    // Calculate the optimum zoom level to determine the tile ids to use for transforms
    const auto dx = nePoint.x - swPoint.x;
    const auto dy = nePoint.y - swPoint.y;
    const auto dMax = std::max(dx, dy);
    const auto zoom = static_cast<uint8_t>(std::max(0.0, std::floor(-util::log2(dMax))));

    // Only enable if the long side of the image is > 2 pixels. Resulting in a
    // display of at least 2 x 1 px image
    // A tile coordinate unit represents the length of one tile (tileSize) at a given zoom.
    // To convert a tile coordinate to pixels, multiply by tileSize.
    // Here dMax is in z0 tile units, so we also scale by 2^z to match current zoom.
    enabled = dMax * std::pow(2.0, transformState.getZoom()) * util::tileSize_D > 2.0;
    if (!enabled) {
        return;
    }

    auto imageBounds = LatLngBounds::hull(coords[0], coords[1]);
    imageBounds.extend(coords[2]);
    imageBounds.extend(coords[3]);
    auto tileCover = util::tileCover(imageBounds, zoom);
    tileIds.clear();
    // The cover is empty, for example, when the image lies wholly outside the
    // latitudes a Web Mercator map can show (beyond about ±85.05°).
    if (tileCover.empty()) {
        enabled = false;
        return;
    }
    cover = tileCover;
    tileIds.push_back(tileCover[0]);

    bool hasVisibleTile = false;
    // Add additional wrapped tile ids if necessary
    Range<uint8_t> zoomRange(0, zoom);
    auto idealTiles = util::tileCover({.transformState = transformState,
                                       .tileLodMinRadius = parameters.tileLodMinRadius,
                                       .tileLodScale = parameters.tileLodScale,
                                       .tileLodPitchThreshold = parameters.tileLodPitchThreshold,
                                       .tileLodMode = parameters.tileLodMode},
                                      static_cast<uint8_t>(transformState.getZoom()),
                                      zoomRange);
    for (auto tile : idealTiles) {
        for (auto coveringTile : tileCover) {
            if (coveringTile.canonical == tile.canonical || coveringTile.canonical.isChildOf(tile.canonical) ||
                tile.canonical.isChildOf(coveringTile.canonical)) {
                hasVisibleTile = true;
                const UnwrappedTileID wrappedTileID(tile.wrap, tileCover[0].canonical);
                if (tile.wrap != 0 && std::find(tileIds.cbegin(), tileIds.cend(), wrappedTileID) == tileIds.cend()) {
                    tileIds.push_back(wrappedTileID);
                }
                break;
            }
        }
    }

    enabled = hasVisibleTile;
    if (!enabled) {
        return;
    }

    // The corners in the first tile's coordinates, rounded to the nearest unit. Truncating them
    // moved every corner up to a unit towards the tile's origin.
    GeometryCoordinates geomCoords;
    const double tilesAtZoom = std::pow(2.0, tileIds[0].canonical.z);
    for (auto tileCoords : tileCoordinates) {
        geomCoords.emplace_back(
            toVertexCoordinate((tileCoords.x * tilesAtZoom - tileIds[0].canonical.x - tileIds[0].wrap * tilesAtZoom) *
                               util::EXTENT),
            toVertexCoordinate((tileCoords.y * tilesAtZoom - tileIds[0].canonical.y) * util::EXTENT));
    }
    if (!bucket) {
        bucket = std::make_shared<RasterBucket>(image);
    } else {
        bucket->clear();
        // The bucket keeps its ID when only the corners move, so say that what it draws changed.
        if (geomCoords != lastGeometry) {
            bucket->markContentChanged();
        }
        if (image != bucket->image) {
            bucket->setImage(image);
        }
    }

    lastGeometry = geomCoords;

    // A parallelogram is mapped affinely and any other quad projectively, which two triangles do
    // exactly. Close to a triangle the warp blends towards the bilinear one, which needs a grid of
    // cells whose vertices sit where the warp puts them.
    const ImageWarp warp = calculateImageWarp(geomCoords);
    bucket->imageWarp = {static_cast<float>(warp.perspectiveX),
                         static_cast<float>(warp.perspectiveY),
                         static_cast<float>(warp.bilinear)};
    const uint16_t cells = warp.bilinear > 0.0 && !isParallelogram(geomCoords) ? imageMeshCells : 1;
    for (uint16_t row = 0; row <= cells; ++row) {
        const double v = static_cast<double>(row) / cells;
        for (uint16_t column = 0; column <= cells; ++column) {
            const double u = static_cast<double>(column) / cells;
            const Point<double> position = warpPoint(geomCoords, warp, u, v);
            bucket->vertices.emplace_back(
                RasterBucket::layoutVertex({toVertexCoordinate(position.x), toVertexCoordinate(position.y)},
                                           {static_cast<uint16_t>(column * util::EXTENT / cells),
                                            static_cast<uint16_t>(row * util::EXTENT / cells)}));
        }
    }
    for (uint16_t row = 0; row < cells; ++row) {
        for (uint16_t column = 0; column < cells; ++column) {
            const auto topLeft = static_cast<uint16_t>(row * (cells + 1) + column);
            const auto topRight = static_cast<uint16_t>(topLeft + 1);
            const auto bottomLeft = static_cast<uint16_t>(topLeft + cells + 1);
            const auto bottomRight = static_cast<uint16_t>(bottomLeft + 1);
            bucket->indices.emplace_back(topLeft, topRight, bottomLeft);
            bucket->indices.emplace_back(topRight, bottomLeft, bottomRight);
        }
    }

    bucket->segments.emplace_back(0, 0, bucket->vertices.elements(), bucket->indices.elements());
}

void RenderImageSource::dumpDebugLogs() const {
    Log::Info(Event::General, "RenderImageSource::id: " + impl().id);
    Log::Info(Event::General, "RenderImageSource::loaded: " + std::string(isLoaded() ? "yes" : "no"));
}

} // namespace mln
