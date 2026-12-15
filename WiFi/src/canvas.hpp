#pragma once
#include "menu.hpp"
#ifdef GG_CORE_UPDATES
#include "../fonts/font.hpp"
#else
#include "../build/font.hpp"
#endif
#include <cmath>

namespace wifi {

// Straight-alpha BGRA on little-endian arm64. The owner clears the frame.
class Canvas final : public Surface {
    static constexpr int W=1920, H=1080;
    uint32_t* pixels;

    static const font::Glyph& glyph(int size,unsigned char c) {
        int face=size<=26?0:size<=34?1:size<=36?2:3;
        if (c<32 || c>126) c='?';
        return font::glyphs[face*95+c-32];
    }
    void over(int x,int y,uint32_t color,unsigned coverage) {
        if (unsigned(x)>=W || unsigned(y)>=H || !coverage) return;
        uint32_t& dst=pixels[y*W+x];
        unsigned a=((color>>24)*coverage+127)/255;
        unsigned b=((dst>>24)*(255-a)+127)/255;
        if (!b) { dst=(a<<24)|(color&0xffffff); return; }
        unsigned alpha=a+b;
        auto mix=[&](int shift) {
            unsigned channel=a*((color>>shift)&255)+b*((dst>>shift)&255);
            return ((channel+alpha/2)/alpha)<<shift;
        };
        dst=(alpha<<24)|mix(16)|mix(8)|mix(0);
    }

public:
    explicit Canvas(uint32_t* data) : pixels(data) {}

    void rect(int x,int y,int w,int h,uint32_t color) override {
        int x0=std::max(x,0), x1=std::min(x+w,W);
        if (x0>=x1) return;
        for (int i=std::max(y,0);i<std::min(y+h,H);++i)
            std::fill(pixels+i*W+x0,pixels+i*W+x1,color);
    }
    void rounded(int x,int y,int w,int h,int r,uint32_t color) override {
        r=std::clamp(r,0,std::min(w,h)/2);
        rect(x,y+r,w,h-2*r,color);
        for (int row=0;row<r;++row) {
            float dy=r-row-0.5f;
            float inset=r-std::sqrt(r*r-dy*dy);
            int side=int(std::ceil(inset));
            unsigned coverage=unsigned((side-inset)*255+0.5f);
            for (int py : {y+row,y+h-1-row}) {
                rect(x+side,py,w-2*side,1,color);
                over(x+side-1,py,color,coverage);
                over(x+w-side,py,color,coverage);
            }
        }
    }
    int width(int size,const std::string& str) override {
        int total=0;
        for (unsigned char c : str) total+=glyph(size,c).advance;
        return total;
    }
    void text(int x,int y,int size,uint32_t color,const std::string& str) override {
        for (unsigned char c : str) {
            const auto& g=glyph(size,c);
            const unsigned char* p=font::runs+g.offset;
            for (int pixel=0;pixel<g.w*g.h;) {
                unsigned run=*p++;
                int stop=pixel+int(run>>4)+1;
                unsigned coverage=(run&15)*17;
                if (!coverage) { pixel=stop; continue; }
                for (;pixel<stop;++pixel)
                    over(x+g.x+pixel%g.w,y+g.y+pixel/g.w,color,coverage);
            }
            x+=g.advance;
        }
    }
};
} // namespace wifi
