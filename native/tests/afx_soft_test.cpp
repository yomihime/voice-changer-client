#include "afx_soft.hpp"
#include <algorithm>
#include <cmath>
#include <stdexcept>

int main() {
    using Filter=vc::SoftVoiceFilter;
    Filter filter;
    Filter::Frame first{},x{},wet{};
    for(int pass=0;pass<2;++pass) {
        filter.reset();
        for(int i=0;i<18;++i) {
            x.fill(0); wet.fill(0);
            if(i==2) x[450]=.6f;
            filter.process(x,wet);
            for(float v:wet)
                if(!std::isfinite(v) || std::abs(v)>1) throw std::runtime_error("Invalid sample");
            if(i==7) {
                // 2 * 480 + 450 + 1980 = 7 * 480 + 30
                if(std::max_element(wet.begin(),wet.end())!=wet.begin()+30)
                    throw std::runtime_error("Dry/wet delay mismatch");
                if(pass && first!=wet) throw std::runtime_error("Non-repeatable reset");
                first=wet;
            }
        }
        x.fill(.1f);
        for(int i=0;i<30;++i) filter.process(x,wet);
        filter.reset();
        x.fill(0);wet.fill(0);
        for(int i=0;i<10;++i) {
            filter.process(x,wet);
            if(wet!=Filter::Frame{}) throw std::runtime_error("Stale voice after reset");
        }
    }

    // Simulate AFX removing both a quiet sustained high band and a click.
    // Dry recovery should retain the onset, without bringing the click back.
    filter.reset();
    double onsetEnergy=0;
    float clickPeak=0;
    for(int i=0;i<60;++i) {
        for(int j=0;j<480;++j) {
            const int t=i*480+j;
            x[j]=t>=14400 ? .02f*std::sin((t%16)*.392699082f) : 0;
            if(t==21600) x[j]+=.6f;
        }
        wet.fill(0);
        filter.process(x,wet);
        for(int j=0;j<480;++j) {
            const int t=i*480+j-Filter::delaySamples;
            if(t>=14400 && t<15360) onsetEnergy+=wet[j]*wet[j];
            if(std::abs(t-21600)<240) clickPeak=std::max(clickPeak,std::abs(wet[j]));
        }
    }
    if(std::sqrt(onsetEnergy/960)<.004)
        throw std::runtime_error("Lost soft onset");
    if(clickPeak>.012f)
        throw std::runtime_error("Click leaked into dry recovery");
}
