#pragma once

#include <mln/gfx/index_buffer.hpp>
#include <mln/gfx/vertex_buffer.hpp>
#include <mln/renderer/bucket.hpp>
#include <mln/renderer/paint_property_binder.hpp>
#include <mln/renderer/tile_mask.hpp>
#include <mln/shaders/segment.hpp>
#include <mln/style/layers/raster_layer_properties.hpp>
#include <mln/util/image.hpp>
#include <mln/util/mat4.hpp>

#include <array>
#include <memory>

namespace mln {

namespace gfx {
class Texture2D;
using Texture2DPtr = std::shared_ptr<Texture2D>;
} // namespace gfx

using RasterBinders = PaintPropertyBinders<style::RasterPaintProperties::DataDrivenProperties>;
using RasterLayoutVertex = gfx::Vertex<TypeList<attributes::pos, attributes::texture_pos>>;

class RasterBucket final : public Bucket {
public:
    RasterBucket(PremultipliedImage&&);
    RasterBucket(std::shared_ptr<PremultipliedImage>);
    ~RasterBucket() override;

    void upload(gfx::UploadPass&) override;
    bool hasData() const override;

    void clear();
    void setImage(std::shared_ptr<PremultipliedImage>);

    /// Drops the CPU copy of the pixels once a texture owns them. `hasData()` stays true.
    void releaseImage();
    void setMask(TileMask&&);

    /// Total size of the decoded images that all live raster buckets hold (for tests and diagnostics).
    static std::size_t getHeldImageBytes();

    static RasterLayoutVertex layoutVertex(Point<int16_t> p, Point<uint16_t> t) {
        return RasterLayoutVertex{.a1 = {{p.x, p.y}}, .a2 = {{t.x, t.y}}};
    }

    // The decoded pixels, until the layer hands them to `texture2d` and calls `releaseImage()`.
    // Image source buckets keep them, because the source compares against them to detect a new image.
    std::shared_ptr<PremultipliedImage> image;
    gfx::Texture2DPtr texture2d;
    TileMask mask{{0, 0, 0}};

    // Bucket specific vertices are used for Image Sources only
    // Raster Tile Sources use the default buffers from Painter
    using VertexVector = gfx::VertexVector<RasterLayoutVertex>;
    const std::shared_ptr<VertexVector> sharedVertices = std::make_shared<VertexVector>();
    VertexVector& vertices = *sharedVertices;

    using TriangleIndexVector = gfx::IndexVector<gfx::Triangles>;
    const std::shared_ptr<TriangleIndexVector> sharedTriangles = std::make_shared<TriangleIndexVector>();
    TriangleIndexVector& indices = *sharedTriangles;

    SegmentVector segments;

    /// For image sources: the perspective terms of the projective mapping of the image onto its
    /// corners, and how far that mapping is blended towards the bilinear one. The raster shaders
    /// divide by the mapping's denominator per fragment. (0, 0, 1) maps the image affinely.
    std::array<float, 3> imageWarp = {0.0f, 0.0f, 1.0f};
};

} // namespace mln
