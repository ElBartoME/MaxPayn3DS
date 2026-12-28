#ifndef DEATH_MOTION_H
#define DEATH_MOTION_H
#include "scene.h"
#include <math.h>
#include <string.h>
/* Where the original moves a body during its death clip: metres to the right
   and forwards after one third, two thirds and all of the clip. The skin's own
   distance sets the scale. */
typedef struct {const char *clip;float path[3][2];} DeathTravel;
static const DeathTravel death_travels[]={
    {"death_shotgun_a",{{0,-2.57104f},{0,-3.28023f},{0,-3.63855f}}},
    {"death_shotgun_b",{{0,-2.57104f},{0,-3.28023f},{0,-3.63855f}}},
    {"death_flybackward",{{0,-1.5f},{0,-1.75f},{0,-2}}},
    {"death_explosion_b",{{0,-1.15703f},{0,-2.05285f},{0,-2.48856f}}},
    {"death_staggerbackwards",{{.07f,-.59f},{.31f,-1.87f},{.38f,-2.26f}}},
    {"death_headshot",{{-.12f,0},{-1.21f,0},{-1.43f,0}}},
    {"death_woospin",{{.176f,.113f},{1.129f,.733f},{1.33f,.866f}}},
    {"death_backward",{{0,-.4f},{0,-.8f},{0,-1.2f}}},
    {"death_stomach",{{0,-.35f},{0,-.7f},{0,-1.05f}}},
    {"death_flip",{{-.13433f,-.09233f},{-.26867f,-.18467f},{-.403f,-.277f}}},
    {"death_fire",{{-.10f,.114f},{.4165f,.93415f},{-.05987f,1.199f}}},
    {"death_fire_b",{{0,.282f},{0,1.212f},{0,1.545f}}},
    {"death_falling",{{0,.3275f},{0,.655f},{0,.9825f}}},
};
static inline Point death_offset(const DeathTravel *t,float phase){
    float at=3*fminf(1,fmaxf(0,phase));
    unsigned part=at>=2?2:at>=1?1:0;
    const float origin[2]={0,0},*from=part?t->path[part-1]:origin,*to=t->path[part];
    at-=part;
    return (Point){from[0]+(to[0]-from[0])*at,0,from[1]+(to[1]-from[1])*at};
}
static inline Point death_travel(const char *name,float seconds,float distance,float yaw,float start,float end){
    if(!name || seconds<=0 || distance<=0 || start>=seconds || end<=start)return (Point){0};
    for(unsigned i=0;i<sizeof death_travels/sizeof *death_travels;i++){
        const DeathTravel *t=death_travels+i;
        if(strcmp(t->clip,name))continue;
        float scale=distance/hypotf(t->path[2][0],t->path[2][1]);
        Point a=death_offset(t,start/seconds),b=death_offset(t,end/seconds);
        float side=(b.x-a.x)*scale,front=(b.z-a.z)*scale,sn=sinf(yaw),cs=cosf(yaw);
        return (Point){side*cs+front*sn,0,front*cs-side*sn};
    }
    return (Point){0};
}
/* A body on stairs or a slope. The original traces the floor below the neck and
   the lower legs of the dead and turns the whole body until its length follows
   both points. All values are in the frame of the body. */
typedef struct {bool on;float x,z,way_x,way_z,angle,lift;} CorpseTilt;
static inline CorpseTilt corpse_tilt(Point neck,Point feet,float neck_ground,float feet_ground){
    CorpseTilt t={.x=feet.x,.z=feet.z};
    float x=neck.x-feet.x,z=neck.z-feet.z,length=hypotf(x,z);
    // Upright until the upper body comes down. No turn is too steep to lie on.
    float lying=fminf(1,fmaxf(0,(1.1f-neck.y)/.8f));
    if(length<.3f || lying<=0 || fabsf(neck_ground-feet_ground)>length)return t;
    t.angle=atan2f(neck_ground-feet_ground,length)*lying;t.lift=feet_ground*lying;
    t.way_x=x/length;t.way_z=z/length;
    t.on=fabsf(t.angle)>.01f || fabsf(t.lift)>.01f;
    return t;
}
static inline void corpse_tilt_rows(const CorpseTilt *t,float m[3][4]){
    float c=cosf(t->angle),s=sinf(t->angle),x=t->way_x,z=t->way_z;
    const float r[3][3]={{c*x*x+z*z,-s*x,(c-1)*x*z},{s*x,c,s*z},{(c-1)*x*z,-s*z,c*z*z+x*x}};
    const float to[3]={t->x,t->lift,t->z};
    for(unsigned i=0;i<3;i++){
        for(unsigned k=0;k<3;k++)m[i][k]=r[i][k];
        m[i][3]=to[i]-r[i][0]*t->x-r[i][2]*t->z;
    }
}
#endif
