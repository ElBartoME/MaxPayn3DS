// The red flash when Max is hit. The PC game lays it over the picture; here it
// colours the lower screen. Times and strength follow DamageFlash* in its
// globalconfig.txt: from 1 to 50 health lost at once, opacity goes from 16 to
// 208 of 255 and the fade from .05 to 1 s, after .1 s at full strength.
#pragma once
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
enum { TINT_STEPS=32,TINT_STEP=4,TINT_MOST=28 };
typedef struct {float health,opacity,fade,time;bool known;} DamageFlash;
static inline unsigned damage_flash_level(const DamageFlash *f){
    if(f->opacity<=0)return 0;
    float left=f->time<.1f?1:1-(f->time-.1f)/f->fade;if(left<=0)return 0;
    // Twice the opacity: the eyes are on the other screen. In coarse steps, so
    // that a flash redraws the screen only a few times.
    float full=fminf(2*f->opacity*TINT_STEPS,TINT_MOST);
    return TINT_STEP*(unsigned)ceilf(full*left/TINT_STEP);
}
static inline unsigned damage_flash_tick(DamageFlash *f,float health,float dt){
    float lost=f->known?f->health-health:0;f->health=health;f->known=true;
    f->time+=dt;
    if(lost>=1){
        float t=(fminf(lost,50)-1)/49;
        DamageFlash hit=*f;hit.opacity=(16+192*t)/255;hit.fade=.05f+.95f*t;hit.time=0;
        // A scratch does not cut a heavy hit short.
        if(damage_flash_level(&hit)>=damage_flash_level(f))*f=hit;
    }
    unsigned level=damage_flash_level(f);if(!level)f->opacity=0;
    return level;
}
// Mixes RGB565 pixels, two at a time, with red. The mask takes red and blue of
// one pixel and green of the other, which leaves room to multiply all three.
static inline void damage_flash_tint(uint32_t *to,const uint32_t *from,unsigned words,unsigned level){
    const uint32_t mask=0x07e0f81f,red=(25u<<11)*level;
    unsigned keep=TINT_STEPS-level;
    for(unsigned i=0;i<words;i++){
        uint32_t w=from[i],a=w&mask,b=(w>>16|w<<16)&mask;
        a=((a*keep+red)>>5)&mask;b=((b*keep+red)>>5)&mask;
        to[i]=a|b>>16|b<<16;
    }
}
