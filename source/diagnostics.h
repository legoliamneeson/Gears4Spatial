#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <mutex>

// One render-thread producer. Only summary statistics cross to the status
// reader. A full queue drops telemetry, never delays the audio callback.
struct AudioDiagnostics {
    static constexpr unsigned Window=12000, Capacity=64;
    static constexpr unsigned Lower[]={0,1,2,4,5,6,7};
    struct Summary {
        uint64_t index=0, queueSum=0, overflow=0;
        unsigned received=0, startup=0, misses=0, maxQueue=0, invalid=0;
        double peak[12]{}, power[12]{}, sum[12]{}, cross[4][7]{};
    };
    Summary current{}, pending[Capacity]{};
    unsigned fill=0;
    uint64_t previousOverflow=0;
    bool started=false;
    std::atomic<uint64_t> written{0},read{0},dropped{0};
    std::mutex readers;

    void Observe(const float* pcm,unsigned requested,unsigned got,unsigned queued,uint64_t overflow) noexcept {
        current.overflow+=overflow-previousOverflow;
        previousOverflow=overflow;
        for(unsigned f=0;f<requested;f++){
            unsigned depth=queued>f?queued-f:0;
            current.queueSum+=depth;
            current.maxQueue=std::max(current.maxQueue,depth);
            if(f<got){
                started=true;
                current.received++;
                double v[12];
                for(unsigned c=0;c<12;c++){
                    v[c]=pcm[f*12+c];
                    if(!std::isfinite(v[c])){v[c]=0;current.invalid++;}
                    current.peak[c]=std::max(current.peak[c],std::abs(v[c]));
                    current.power[c]+=v[c]*v[c];
                    current.sum[c]+=v[c];
                }
                for(unsigned h=0;h<4;h++)for(unsigned b=0;b<7;b++)
                    current.cross[h][b]+=v[8+h]*v[Lower[b]];
            }else if(!started)current.startup++;
            else if(f==got)current.misses++;
            if(++fill==Window){
                auto w=written.load(std::memory_order_relaxed);
                if(w-read.load(std::memory_order_acquire)<Capacity){
                    pending[w%Capacity]=current;
                    written.store(w+1,std::memory_order_release);
                }else dropped.fetch_add(1,std::memory_order_relaxed);
                auto next=current.index+1;
                current={};current.index=next;fill=0;
            }
        }
    }

    // Runs on the status reader, outside the audio thread. Compact integers
    // keep the JSON locale independent. Each row is under 600 bytes.
    void Append(char* dst,size_t size){
        std::lock_guard lock(readers);
        auto r=read.load(std::memory_order_relaxed);
        auto w=written.load(std::memory_order_acquire);
        size_t used=0;
        auto put=[&](const char* format,auto... values){
            int n=std::snprintf(dst+used,size-used,format,values...);
            if(n>0)used+=static_cast<size_t>(n);
        };
        if(size<1024)return;
        put(",\"diagnostic_drops\":%llu,\"audio_windows\":[",static_cast<unsigned long long>(dropped.load()));
        bool first=true;
        while(r<w&&size-used>=1024){
            const auto& a=pending[r%Capacity];
            put("%s[%llu,%u,%u,%u,%llu,%u,%u,%u",first?"":",",static_cast<unsigned long long>(a.index),
                a.received,a.startup,a.misses,static_cast<unsigned long long>(a.overflow),
                static_cast<unsigned>((a.queueSum+Window/2)/Window),a.maxQueue,a.invalid);
            first=false;
            auto db=[](double x){return std::lround(200*std::log10(std::max(x,1e-6)));};
            for(double p:a.power)put(",%ld",db(std::sqrt(p/std::max(1u,a.received))));
            for(double p:a.peak)put(",%ld",db(p));
            for(unsigned h=0;h<4;h++)for(unsigned b=0;b<7;b++){
                unsigned i=h+8,j=Lower[b];
                double n=a.received;
                double x=n*a.power[i]-a.sum[i]*a.sum[i],y=n*a.power[j]-a.sum[j]*a.sum[j];
                if(n<480||x<=1e-9*n*n||y<=1e-9*n*n)put(",null");
                else put(",%ld",std::lround(1000*std::clamp((n*a.cross[h][b]-a.sum[i]*a.sum[j])/std::sqrt(x*y),-1.,1.)));
            }
            put("]");++r;
        }
        put("]}");
        read.store(r,std::memory_order_release);
    }
};
