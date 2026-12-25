// Use of this source code is governed by the BSD-style license in LICENSE.
#include "pattern.h"
#include <cstdio>

using namespace cutefish::hdrpreview;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr,"Failed at line %d: %s\n",__LINE__,#x); return 1; } } while (0)
int main()
{
    constexpr std::array<double,5> levels{0,1,100,1000,10000};
    constexpr std::array<uint32_t,5> expected{0,153,520,769,1023};
    for (size_t i=0;i<levels.size();++i) CHECK(quantize(pq(levels[i]),1023)==expected[i]);
    CHECK(rgb(1,0,0,true)==0xfff00000u);
    CHECK(rgb(0,1,0,true)==0xc00ffc00u);
    CHECK(rgb(0,0,1,false)==0xff0000ffu);
    CHECK(validSize(3840,2160)); CHECK(!validSize(0,2160)); CHECK(!validSize(8192,8192));
    Options o{"DP-1",1200,203};
    uint32_t maximum=0;
    int aboveWhite=0, chromatic=0;
    for (int y=0;y<240;++y) for (int x=0;x<320;++x) {
        const uint32_t p=hdrPixel(x,y,320,240,o), b=p&1023u, g=(p>>10)&1023u, r=(p>>20)&1023u;
        const uint32_t code=std::max({r,g,b});
        CHECK(p>>30==3u);
        if (r!=g || g!=b) { ++chromatic; CHECK(code<=quantize(pq(100),1023)); }
        maximum=std::max(maximum,code);
        aboveWhite += code>quantize(pq(o.white),1023);
    }
    CHECK(maximum==quantize(pq(1000),1023));
    CHECK(aboveWhite>0 && aboveWhite<320*240/20);
    CHECK(chromatic>0 && chromatic<320*240/20);
    CHECK(sdrPixel(319,320)==0xffffffffu);
    Control c;
    CHECK(c.feed("GO",true)==Command::Continue);
    CHECK(c.feed(" 1\n",true)==Command::Go);
    CHECK(c.feed("GO 1\n",true)==Command::Invalid);
    Control premature;
    CHECK(premature.feed("GO 1\n",false)==Command::Invalid);
    Control stop;
    CHECK(stop.feed("GO 1\nSTOP 1\n",true)==Command::Stop);
    Control bad;
    CHECK(bad.feed("not a command",true)==Command::Invalid);
    char name[]="helper", output[]="--output", connector[]="DP-1", peak[]="--peak",
         nits[]="1000", white[]="--sdr-white", ref[]="203", outOfRange[]="10001", invalid[]="203x";
    char *argv[]{name,output,connector,peak,nits,white,ref};
    CHECK(parse(7,argv)->peak==1000);
    argv[4]=outOfRange; CHECK(!parse(7,argv));
    argv[4]=nits; argv[6]=invalid; CHECK(!parse(7,argv));
    std::puts("PQ, XR30, size bounds, small highlights, SDR reference, CLI and handshake: PASS");
}
