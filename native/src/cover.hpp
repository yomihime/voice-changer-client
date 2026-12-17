#pragma once
#include "backend.hpp"
#include "core/render/image_stream.h"

namespace vc {
// A stream is drained by the first renderer. Cache the immutable frame and
// create a fresh stream for each new binding, including after a page change.
using Artwork = std::shared_ptr<const core::render::ImageFrame>;
Artwork cover(unsigned short port,const ModelSlot&,const LanTarget& target={},bool hybrid=false);
Artwork brandArtwork();
std::shared_ptr<core::render::ImageStream> stream(const Artwork&);
std::shared_ptr<core::render::ImageStream> brand();
}
