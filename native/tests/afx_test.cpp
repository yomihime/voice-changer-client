// No recording, device I/O, or downloads. Optional SDK test uses only a
// synthetic waveform and is run explicitly, outside normal CTest.
#include "afx.hpp"
#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace {
void check(bool ok) {
    if(!ok) throw std::runtime_error("AFX test failed");
}
void run(int rate,bool room) {
    vc::AfxSettings cfg;
    cfg.enabled=true; cfg.rate=rate; cfg.dereverb=room;
    vc::AfxProcessor fx(cfg);
    std::vector<float> block(3840);
    for(int cycle=0;cycle<3;++cycle) {
        fx.flush();
        std::fill(block.begin(),block.end(),0.f);
        fx.process(block.data(),block.size(),75);
        for(float v:block) check(std::abs(v)<.001f);
        // At 1% strength the aligned dry path should dominate the response.
        std::vector<float> samples(128*90);
        samples[1300]=.5f;
        const int size=cycle==1?1152:3840;
        for(int i=0;i<int(samples.size());i+=size)
            fx.process(samples.data()+i,size,1);
        const auto peak=std::max_element(samples.begin(),samples.end());
        const int lag=(rate==16000?1980:3360)+(cycle==1?480:0);
        check(*peak>.45f && peak-samples.begin()==1300+lag);
        check(fx.delayMs()==lag/48.);
        for(int i=0;i<int(block.size());++i) block[i]=.5f*std::sin(.05f*i);
        fx.process(block.data(),block.size(),100);
    }
}
}
int main() try {
    for(int rate:{16000,48000}) for(bool room:{false,true}) {
        run(rate,room);
        std::cout<<rate<<" room="<<room<<" ok"<<std::endl;
    }
} catch(const std::exception& e) {
    std::cerr<<e.what()<<'\n';
    return 1;
}
