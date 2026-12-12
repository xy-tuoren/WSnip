#pragma once
#include "core/scroll_stitcher.hpp"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <string>

namespace wsnip::fixture_probe {
inline Image source;
inline int baseline{}, selected_top{}, comparisons{}, inputs{}, outputs{}, previous_offset{-1};
inline int clip_l{}, clip_r{};
inline bool horizontal{};
inline std::string steps;
struct Session {
    Session(Image reference, int initial, int selected, bool across, bool panels = false) {
        source = std::move(reference);
        horizontal = across;
        clip_l = panels ? 63 : 0;
        clip_r = source.width() - (panels ? 56 : 0);
        baseline = initial;
        selected_top = selected;
        previous_offset = -1;
        comparisons = inputs = outputs = 0;
        steps.clear();
    }
    ~Session() {
        std::fprintf(stderr, "Fixture axis=%d baseline=%d top=%d comparisons=%d inputMiss=%d outputMiss=%d\n",
                     int(horizontal),baseline,selected_top,comparisons,inputs,outputs);
        if (comparisons || inputs || outputs || std::uncaught_exceptions())
            std::fprintf(stderr, "Path raw/status/aligned %s\n",steps.c_str());
        source = {};
    }
};
inline bool same_line(const Image& frame, int y, int offset) {
    if (offset+y<0 || offset+y>=source.height()) return false;
    return std::memcmp(frame.row(y)+clip_l,source.row(y+offset)+clip_l,size_t(clip_r-clip_l)*4)==0;
}
inline int best_offset(const Image& image, int predicted) {
    int best = predicted, score = -1;
    const int last = source.height()-image.height();
    const int step = std::max(1,image.height()/24);
    for (int offset = 0; offset <= last; ++offset) {
        int hit = 0;
        for (int y=1; y<image.height(); y+=step) hit += same_line(image,y,offset);
        if (hit > score || (hit == score && std::abs(predicted-offset) < std::abs(predicted-best))) {
            score = hit; best = offset;
        }
    }
    return std::clamp(best,0,std::max(last,0));
}
inline void compare(const Image& pixels,int offset,int expected,int pos,bool gdi,bool canvas,const ScrollStitcher& stitch) {
    int& misses = canvas ? outputs : inputs;
    if (pixels.width()!=source.width() || misses>=10) return;
    int n=0,paper=0,ink=0,other=0,rows=0,prior=0,mixed=0;
    int x0=pixels.width(),y0=pixels.height(),x1=0,y1=0;
    for(int y=0;y<pixels.height();++y) {
        if(y+offset<0 || y+offset>=source.height() || same_line(pixels,y,offset)) continue;
        ++rows;
        if(previous_offset>=0 && same_line(pixels,y,previous_offset)) ++prior;
        bool partial=false;
        for(int x=clip_l;x<clip_r;++x){
            const auto pixel = pixels.row(y)[x];
            if(pixel==source.row(y+offset)[x]) { partial=true; continue; }
            ++n;
            if(pixel==0xfff7f4e8u) ++paper;
            else if(pixel>=0xff373a40u&&pixel<=0xff373a5fu) ++ink;
            else ++other;
            x0=std::min(x0,x); x1=std::max(x1,x+1); y0=std::min(y0,y); y1=std::max(y1,y+1);
        }
        mixed+=partial;
    }
    if (!n) return;
    ++misses;
    std::fprintf(stderr,"Mismatch %s seq=%d pos=%d best=%d expected=%d prior=%d size=%dx%d xy=%d:%d/%d:%d diff=%d rows=%d earlier=%d mixed=%d paper=%d ink=%d foreign=%d gdi=%d ",
        canvas?"output":"input",comparisons,pos,offset,expected,previous_offset,pixels.width(),pixels.height(),
        x0,x1,y0,y1,n,rows,prior,mixed,paper,ink,other,int(gdi));
    stitch.probe_report();
}
inline void sample(const ScrollStitcher& stitch, Image snap, Rect selection, int status, bool gdi, bool active) {
    if(horizontal) snap=transpose(snap);
    if(snap.width()!=source.width()) return;
    ++comparisons;
    const int pos=stitch.position();
    const int base=baseline+selected_top-scroll_axes(selection,horizontal?ScrollAxis::Horizontal:ScrollAxis::Vertical).top;
    const int expected=base+pos;
    const int raw=best_offset(snap,expected);
    if((status!=0 || raw!=previous_offset) && steps.size()<2500) {
        steps += " " +std::to_string(raw-base)+"/"+std::to_string(status)+"/"+std::to_string(pos)+(active?"":"i");
    }
    compare(snap,raw,expected,pos,gdi,false,stitch);
    previous_offset=raw;
    if(status<=0 || status>=4) return;
    auto output=stitch.finish();
    if(horizontal) output=transpose(output);
    const int start=baseline+selected_top+stitch.probe_first();
    compare(output,start,start,pos,gdi,true,stitch);
}
} // namespace wsnip::fixture_probe
