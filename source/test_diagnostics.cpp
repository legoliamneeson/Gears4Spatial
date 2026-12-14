// Standalone test: generate statistics from synthetic inputs without playing sound.
#include "diagnostics.h"
#include <cstdlib>
#include <limits>
#include <memory>
#include <string>
#include <vector>

int main(){
    auto d=std::make_unique<AudioDiagnostics>();
    std::vector<float> pcm(480*12);
    for(unsigned i=0;i<480;i++){
        auto p=pcm.data()+12*i;
        p[0]=i%2?.25f:-.25f;
        p[1]=(i/2)%2?.125f:-.125f;
        p[8]=p[0];p[9]=-p[0];p[10]=p[1];
    }
    auto dump=[&](){
        char json[49152]{};
        d->Append(json,sizeof(json));
        std::printf("{\"status\":{\"test\":true%s}\n",json);
    };
    for(int i=0;i<25;i++)d->Observe(nullptr,480,0,0,0);
    for(int i=0;i<25;i++)d->Observe(pcm.data(),480,480,960,0);
    dump();
    d->Observe(pcm.data(),480,240,240,12);
    for(int i=0;i<24;i++)d->Observe(pcm.data(),480,480,480,12);
    std::fill(pcm.begin(),pcm.end(),0.f);
    pcm[4]=std::numeric_limits<float>::quiet_NaN();
    d->Observe(pcm.data(),480,480,480,12);
    pcm[4]=0;
    for(int i=0;i<24;i++)d->Observe(pcm.data(),480,480,480,12);
    dump();
    // Unaligned block, ring saturation, missing callback split across a boundary.
    for(int i=0;i<24;i++)d->Observe(pcm.data(),480,480,480,12);
    d->Observe(nullptr,800,0,0,12);
    for(int i=0;i<65*25;i++)d->Observe(pcm.data(),480,480,480,12);
    dump();
    dump();
}
