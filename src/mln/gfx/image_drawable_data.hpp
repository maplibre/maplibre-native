#pragma once

#include <mln/gfx/drawable_data.hpp>

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

namespace mln {

namespace gfx {

class ImageDrawableData : public DrawableData {
public:
    ImageDrawableData(std::vector<UnwrappedTileID> cover_,
                      std::uint32_t revision_,
                      std::array<float, 3> imageWarp_ = {0.0f, 0.0f, 1.0f})
        : cover(std::move(cover_)),
          revision(revision_),
          imageWarp(imageWarp_) {}

    std::span<const UnwrappedTileID> drapeCover() const override { return cover; }

    std::uint32_t contentRevision() const override { return revision; }

    /// The tiles the image covers at the zoom of the drawable's own tile
    std::vector<UnwrappedTileID> cover;
    std::uint32_t revision = 0;
    /// How the image is warped onto its corners, see `RasterBucket::imageWarp`
    std::array<float, 3> imageWarp = {0.0f, 0.0f, 1.0f};
};

using UniqueImageDrawableData = std::unique_ptr<ImageDrawableData>;

} // namespace gfx
} // namespace mln
