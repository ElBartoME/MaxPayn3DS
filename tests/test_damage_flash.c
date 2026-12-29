#include "../source/native/damage_flash.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

static unsigned redraws(float lost,float *seconds){
    DamageFlash f={0};assert(!damage_flash_tick(&f,100,0));
    unsigned level=damage_flash_tick(&f,100-lost,1.f/60),last=0,n=0;*seconds=0;
    while(level){if(level!=last)n++;last=level;*seconds+=1.f/60;level=damage_flash_tick(&f,100-lost,1.f/60);}
    return n;
}
int main(void){
    DamageFlash f={0};float s;
    assert(!damage_flash_tick(&f,60,0)); // The first look at a level or a save is no hit.
    assert(!damage_flash_tick(&f,80,.1f) && !damage_flash_tick(&f,79.5f,.1f)); // Nor is healing, or a drain.
    unsigned light=damage_flash_tick(&f,69.5f,.016f);assert(light);
    unsigned heavy=damage_flash_tick(&f,29.5f,.016f);assert(heavy>light);
    assert(damage_flash_tick(&f,27.5f,.016f)==heavy); // A scratch leaves it alone.
    assert(damage_flash_tick(&f,27.5f,.05f)==heavy);
    assert(damage_flash_tick(&f,27.5f,.5f)<heavy && !damage_flash_tick(&f,27.5f,1));
    for(int lost=1;lost<=100;lost+=9){unsigned n=redraws(lost,&s);assert(n && n<=7 && s>.09f && s<1.2f);}
    assert(redraws(1,&s)<=2);
    // Both halves of a word like one pixel worked out by hand.
    for(unsigned i=0;i<200000;i++){
        uint32_t w=(uint32_t)rand()<<16^(uint32_t)rand()*7u,out;unsigned level=rand()%33;
        damage_flash_tint(&out,&w,1,level);
        for(int k=0;k<2;k++){
            unsigned p=w>>16*k&0xffff,q=out>>16*k&0xffff,keep=32-level;
            assert(q>>11==((p>>11)*keep+25*level)>>5 && (q>>5&63)==((p>>5&63)*keep)>>5 && (q&31)==((p&31)*keep)>>5);
        }
    }
    puts("Damage flash strength, length and colours passed");
}
