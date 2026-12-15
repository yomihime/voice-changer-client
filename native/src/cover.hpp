#pragma once
#include "backend.hpp"
#include "core/render/image_stream.h"

namespace vc {
std::shared_ptr<core::render::ImageStream> brand();
std::shared_ptr<core::render::ImageStream> cover(unsigned short port,const ModelSlot&,
                                               const LanTarget& target={},bool hybrid=false);
}
