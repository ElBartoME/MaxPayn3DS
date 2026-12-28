#include "stereo_comfort.h"
#include <assert.h>
#include <stdio.h>

int main(void){
    // Shots that fit already keep the depth of play.
    StereoDepth s=stereo_fit(1.62f,8.9f,0);assert(s.eyes==1 && s.screen==STEREO_SCREEN);
    // Every other one stays inside the limits, from a telephone to a skyline.
    for(float n=.02f;n<80;n*=1.1f)for(float f=n;f<200;f*=1.2f){
        s=stereo_fit(n,f,0);
        assert(s.eyes>0 && s.eyes<=1 && s.screen>0);
        assert(stereo_pixels(s,n)>=-STEREO_OUT-.01f && stereo_pixels(s,f)<=STEREO_IN+.01f);
        // The eyes come together only when moving the screen is not enough.
        assert(s.eyes==1 || stereo_pixels(s,f)-stereo_pixels(s,n)>STEREO_OUT+STEREO_IN-.05f);
    }
    // A face to look at stays near the screen, whatever is in front of or behind it.
    for(float n=.2f;n<4;n*=1.1f)for(float h=n;h<6;h*=1.1f)for(float f=h;f<200;f*=1.4f){
        s=stereo_fit(n,f,h);StereoDepth o=stereo_fit(n,f,0);
        assert(stereo_pixels(s,n)>=-STEREO_OUT-.01f && stereo_pixels(s,f)<=STEREO_IN+.01f && stereo_pixels(s,h)>=-STEREO_FACE-.01f);
        if(stereo_pixels(o,h)>=-STEREO_FACE)assert(fabsf(s.eyes-o.eyes)<1e-6f && fabsf(s.screen-o.screen)<1e-6f);
    }
    float z[STEREO_SAMPLES],n,f;
    for(unsigned i=0;i<STEREO_SAMPLES;i++)z[i]=2+i*.01f;
    z[7]=.05f;assert(stereo_range(z,STEREO_SAMPLES,&n,&f) && n>1.9f && f<3.6f); // a sliver at the edge
    assert(!stereo_range(z,5,&n,&f));
    puts("cutscene depth stays easy on the eyes");return 0;
}
