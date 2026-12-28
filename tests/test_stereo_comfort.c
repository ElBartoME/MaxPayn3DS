#include "stereo_comfort.h"
#include <assert.h>
#include <stdio.h>

int main(void){
    // Shots that fit already keep the depth of play.
    StereoDepth s=stereo_fit(1.62f,8.9f);assert(s.eyes==1 && s.screen==STEREO_SCREEN);
    // Every other one stays inside the limits, from a telephone to a skyline.
    for(float n=.02f;n<80;n*=1.1f)for(float f=n;f<200;f*=1.2f){
        s=stereo_fit(n,f);
        assert(s.eyes>0 && s.eyes<=1 && s.screen>0);
        assert(stereo_pixels(s,n)>=-STEREO_OUT-.01f && stereo_pixels(s,f)<=STEREO_IN+.01f);
        // The eyes come together only when moving the screen is not enough.
        assert(s.eyes==1 || stereo_pixels(s,f)-stereo_pixels(s,n)>STEREO_OUT+STEREO_IN-.05f);
    }
    float z[STEREO_SAMPLES],n,f;
    for(unsigned i=0;i<STEREO_SAMPLES;i++)z[i]=2+i*.01f;
    z[7]=.05f;assert(stereo_range(z,STEREO_SAMPLES,&n,&f) && n>1.9f && f<3.6f); // a sliver at the edge
    assert(!stereo_range(z,5,&n,&f));
    puts("cutscene depth stays easy on the eyes");return 0;
}
