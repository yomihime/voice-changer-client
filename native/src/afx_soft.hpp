#pragma once
#include <array>
#include <complex>
#include <cstddef>

namespace vc {
// 48 kHz mono frames. The wet signal comes from AFX's 16 kHz input path.
class SoftVoiceFilter {
public:
    using Frame = std::array<float,480>;
    static constexpr int delaySamples = 1980;
    SoftVoiceFilter();
    void reset();
    void process(const Frame& input, Frame& wet);
private:
    using Spectrum = std::array<std::complex<float>,512>;
    using Bands = std::array<float,12>;
    struct Features {
        Bands energy{};
        std::array<float,15> values{};
        float transient=0;
    };
    void transform(Spectrum&, bool inverse) const;
    void analyze(const float* input);
    void synthesize(float* wet);
    const Features& at(int offset) const;
    Bands predict() const;
    Bands clickSuppression(float before,float after) const;

    Frame window_{};
    std::array<std::complex<float>,256> twiddle_{};
    std::array<unsigned,512> reverse_{};
    std::array<Features,32> history_{};
    std::array<Spectrum,6> spectra_{};
    std::array<float,240> tail_{};
    std::array<float,1260> samples_{};
    float weight_=0;
    unsigned feature_=0, spectrum_=0;
};
} // namespace vc
