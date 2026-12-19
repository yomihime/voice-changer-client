#include "afx_soft.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>

namespace vc {
namespace {
#include "afx_mask.inc"

constexpr int edges[] = {0,3,6,10,15,22,32,45,62,82,112,155,257};
constexpr int hop = 240;
constexpr int future = 5;
constexpr int lookback = SoftVoiceFilter::delaySamples - hop*future;
static_assert(lookback == 780, "The dry mask must stay aligned with the SDK");
float db(float p) { return 10.f*std::log10(std::max(p,1e-12f)); }
float unit(float x) { return std::clamp(x,0.f,1.f); }

template<size_t In, size_t Out>
std::array<float,Out> dense(const std::array<float,In>& x,
                            const float (&weights)[In*Out], const float (&bias)[Out]) {
    std::array<float,Out> result;
    std::copy_n(bias,Out,result.begin());
    for(size_t i=0;i<In;++i)
        for(size_t j=0;j<Out;++j)
            result[j]+=x[i]*weights[i*Out+j];
    if constexpr(Out!=12) for(auto& v:result) v=std::max(v,0.f);
    return result;
}
}

SoftVoiceFilter::SoftVoiceFilter() {
    constexpr float pi=3.141592654f;
    for(unsigned i=0;i<512;++i) reverse_[i]=(reverse_[i/2]>>1)|((i&1)<<8);
    for(int i=0;i<256;++i) twiddle_[i]=std::polar(1.f,-pi*i/256);
    for(int i=0;i<480;++i) window_[i]=std::sin(pi*(i+.5f)/480);
    reset();
}

void SoftVoiceFilter::reset() {
    samples_.fill(0);
    tail_.fill(0);
    weight_=0;
    feature_=spectrum_=0;
    for(auto& s:spectra_) s.fill({});
    for(auto& h:history_) {
        h={};
        h.values[12]=-3.25f; // normalized -120 dB silence
    }
}

void SoftVoiceFilter::transform(Spectrum& data,bool inverse) const {
    for(unsigned i=0;i<512;++i)
        if(i<reverse_[i]) std::swap(data[i],data[reverse_[i]]);
    for(int n=1;n<512;n*=2) {
        for(int base=0;base<512;base+=2*n) {
            for(int i=0;i<n;++i) {
                auto w=twiddle_[i*256/n];
                auto& lo=data[base+i];
                auto& hi=data[base+i+n];
                const auto product=hi*(inverse?std::conj(w):w);
                hi=lo-product;
                lo+=product;
            }
        }
    }
}

void SoftVoiceFilter::analyze(const float* input) {
    auto& bins=spectra_[spectrum_];
    float peak=0,sub=0,subPeak=0,energy=0;
    for(int i=0;i<480;++i) {
        float x=input[i];
        if(!std::isfinite(x)) throw std::runtime_error("AFX invalid input");
        bins[i]=x*window_[i];
        peak=std::max(peak,x*x);
        sub+=x*x;
        if(i%48==47) {
            energy+=sub;
            subPeak=std::max(subPeak,sub);
            sub=0;
        }
    }
    std::fill(bins.begin()+480,bins.end(),0.f);
    transform(bins,false);
    auto& h=history_[feature_];
    // Peak 1 ms energy relative to the average within this 10 ms window.
    h.transient=unit((db(10*subPeak)-db(energy)-3)/4);
    float total=0;
    for(int j=0;j<12;++j) {
        float p=0;
        for(int i=edges[j];i<edges[j+1];++i) p+=std::norm(bins[i]);
        h.energy[j]=p/(512*120);
        total+=h.energy[j];
    }
    const float level=db(total);
    for(int j=0;j<12;++j) h.values[j]=std::clamp(db(h.energy[j])-level,-65.f,5.f)/22;
    h.values[12]=(level+55)/20;
    h.values[13]=std::clamp(db(peak)-level,0.f,25.f)/12;
    h.values[14]=std::clamp(db(subPeak/48)-level,0.f,16.f)/8;
}

const SoftVoiceFilter::Features& SoftVoiceFilter::at(int offset) const {
    return history_[(int(feature_)+32-future+offset)%32];
}

SoftVoiceFilter::Bands SoftVoiceFilter::predict() const {
    std::array<float,135> features;
    auto next=features.begin();
    for(int t:{-25,-12,-6,-3,-1,0,1,3,5}) {
        const auto& v=at(t).values;
        next=std::copy(v.begin(),v.end(),next);
    }
    auto result=dense(dense(dense(features,w1,b1),w2,b2),w3,b3);
    for(float& p:result) p=1.f/(1.f+std::exp(-std::clamp(p,-18.f,18.f)));
    return result;
}

SoftVoiceFilter::Bands SoftVoiceFilter::clickSuppression(float before,float after) const {
    // A click must rise above both flanks (15-25 ms away) in several bands.
    // Use the existing lookahead. Leave the two bass bands untouched.
    Bands novelty{}, cut{};
    float count=0, strength=0;
    for(int b=1;b<12;++b) {
        const float left=(at(-5).energy[b]+at(-4).energy[b]+at(-3).energy[b])/3;
        const float right=(at(3).energy[b]+at(4).energy[b]+at(5).energy[b])/3;
        const float peak=std::max({at(-1).energy[b]*.5f,at(0).energy[b],at(1).energy[b]*.5f});
        const float peakDb=db(peak);
        const float rise=peakDb-db(std::max(left,right)+1e-11f);
        novelty[b]=unit((rise-3)/10)*unit((peakDb+83)/18);
        if(b>=2) {
            count+=novelty[b];
            strength=std::max(strength,novelty[b]);
        }
    }
    const float impact=unit((count-.85f)/2.9f)*strength;
    if(impact==0) return cut;

    // A sustained rise after a quiet gap may be a breath or initial consonant.
    // Only relax the protection for a short, clearly decaying spike.
    float history=0;
    for(int t=-24;t<=-5;++t) history+=unit((at(t).values[12]+.60f)*2);
    const float quiet=unit((14-history)/10);
    const float growing=unit((after-before-.22f)*1.4f);
    const float ongoing=unit((after+.60f)*2.6f);
    const float transient=std::max({at(-1).transient,at(0).transient,at(1).transient});
    const float confidence=std::max(transient,unit((count-1.4f)/3.8f));
    const float protect=std::max(quiet,growing*(1-.45f*transient))*ongoing;
    const float decay=unit((at(0).values[12]-after-.36f)*1.55f)*transient;
    for(int b=2;b<12;++b) {
        const float shape=std::max(novelty[b],.48f*std::max(novelty[b-1],novelty[std::min(11,b+1)]));
        cut[b]=.99f*impact*shape*(.57f+.43f*confidence)*(1-protect*(1-.65f*decay));
    }
    return cut;
}

void SoftVoiceFilter::synthesize(float* wet) {
    const auto mask=predict();
    const auto& power=at(0).energy;
    Bands flank;
    float total=1e-14f, surrounding=0;
    for(int j=0;j<12;++j) {
        float left=at(-4).energy[j]+at(-6).energy[j]+at(-8).energy[j];
        float right=at(3).energy[j]+at(4).energy[j]+at(5).energy[j];
        flank[j]=std::max(left,right)/3;
        total+=power[j];
        surrounding+=flank[j];
    }
    // A sustained rise is more likely to be an onset than a single click.
    auto level=[this](int i){return at(i).values[12];};
    const float before=(level(-9)+level(-15)+level(-21))/3;
    const float after=(level(3)+level(4)+level(5))/3;
    const auto cut=clickSuppression(before,after);
    const float onset=unit((after-before-.30f)*1.8f);
    const float sustain=unit(2*(level(4)-level(0))+1.2f);
    const float floor=.17f+.34f*sustain+.22f*onset;
    const float pulse=unit(std::sqrt((2.9f*surrounding+1e-10f)/total));
    auto& bins=spectra_[(spectrum_+1)%spectra_.size()];
    float mass=0;
    for(int j=0;j<12;++j) {
        float local=unit(std::sqrt((2.6f*flank[j]+1e-11f)/(power[j]+1e-14f)));
        const float base=std::max(floor,.12f+.88f*std::sqrt(mask[j]))*(.1f+.9f*pulse)*(.4f+.6f*local);
        const float gain=base*(1-cut[j]);
        // Compensate only part of the local cut with the full-band AFX signal.
        mass+=power[j]*(base-(base-gain)*.22f);
        for(int i=edges[j];i<edges[j+1];++i) {
            bins[i]*=gain;
            if(i>0 && i<256) bins[512-i]=std::conj(bins[i]);
        }
    }
    transform(bins,true);
    mass/=total;
    // Sine windows overlap by half. Interpolate wet attenuation on the same grid.
    for(int i=0;i<hop;++i) {
        float a=window_[i],b=window_[i+hop];
        float dry=tail_[i]+bins[i].real()*a/512;
        tail_[i]=bins[i+hop].real()*b/512;
        float v=wet[i]+.5f*(dry-(mass*a*a+weight_*b*b)*wet[i]);
        if(!std::isfinite(v)) throw std::runtime_error("AFX invalid soft voice output");
        wet[i]=std::clamp(v,-1.f,1.f);
    }
    weight_=mass;
}

void SoftVoiceFilter::process(const Frame& input,Frame& wet) {
    std::copy(input.begin(),input.end(),samples_.begin()+lookback);
    for(int i=0;i<480;i+=hop) {
        analyze(samples_.data()+i);
        synthesize(wet.data()+i);
        feature_=(feature_+1)%history_.size();
        spectrum_=(spectrum_+1)%spectra_.size();
    }
    std::memmove(samples_.data(),samples_.data()+480,lookback*sizeof(float));
}
} // namespace vc
