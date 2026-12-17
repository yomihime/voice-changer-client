#include "cover.hpp"
#include <cassert>

int main() {
    assert(!vc::stream({}));
    assert(!vc::stream(std::make_shared<const core::render::ImageFrame>()));
    const auto image=vc::brandArtwork();
    assert(image && image->valid() && image->width==128 && image->height==128);
    assert(image->stride==4*image->width);

    // One consumer can drain its stream without losing the thumbnail or
    // forcing a second decode when the original control is recreated.
    const auto thumbnail=vc::stream(image);
    assert(thumbnail && thumbnail->hasPendingFrame());
    for (int i=0;i<16;++i) {
        const auto preview=vc::stream(image);
        assert(preview && preview!=thumbnail && preview->capacity()==1);
        const auto rendered=preview->consumeLatest();
        assert(rendered && rendered->valid() && rendered->pixels==image->pixels);
        assert(!preview->hasPendingFrame() && !preview->consumeLatest());
    }
    const auto rendered=thumbnail->consumeLatest();
    assert(rendered && rendered->pixels==image->pixels);
}
