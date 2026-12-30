/* Language selection must not replace records held by active/queued voices. */
#include <assert.h>
#include "../source/native/audio_bank.c"
Director director;
UiSettings ui_settings={.volume=4,.music=3};
static FILE *own_hits; // Never the real file of the game folder this runs in.
FILE *campaign_file(const char *name){return strcmp(name,"max_hits.bank")?fopen(name,"rb"):own_hits;}
void director_pose(unsigned id,Point *p,Point *forward,Point *up){(void)id;(void)forward;(void)up;if(p)*p=(Point){0};}
bool campaign_bone_frame(unsigned id,const char *bone,Point *p,Point *direction,Point *vertical){
    (void)direction;(void)vertical;
    if(id || strcmp(bone,"head"))return false;
    *p=(Point){1,2,3};return true;
}
bool campaign_sound_reach(unsigned room,Point ear,unsigned source_room,Point source,const bool *enabled,float limit,Point *apparent,float *distance){
 (void)room;(void)ear;(void)source_room;(void)source;(void)enabled;(void)limit;(void)apparent;(void)distance;return false;
}
bool campaign_sound_path(unsigned room,Point ear,unsigned source_room,Point source,const bool *enabled,Point *apparent,float *distance){
    (void)room;(void)ear;(void)source_room;(void)enabled;*apparent=source;*distance=0;return true;
}
static void verify_resident_loop(void){
    static Record ambient[2]={
        {.key="dynamic/loop",.at=0,.bytes=99072,.gain=1,.flags=1},
        {.key="dynamic/loop",.at=0,.bytes=99072,.gain=1,.flags=1}
    };
    bank=tmpfile();assert(bank);
    for(unsigned i=0;i<ambient[0].bytes;i++)assert(fputc(i&255,bank)!=EOF);
    assert(fflush(bank)==0);
    records=ambient;record_count=2;prefixes=calloc(2,sizeof(*prefixes));assert(prefixes);
    bank_preload("dynamic","loop");
    assert(prefix_bytes==ambient[0].bytes);
    assert(prefixes[0].data==prefixes[1].data && prefixes[0].bytes==ambient[0].bytes);
    Voice voice={.clip=ambient,.offset=ambient[0].bytes-4096};
    unsigned char tail[4096];
    assert(read_voice(&voice,tail,sizeof tail)==sizeof tail);
    for(unsigned i=0;i<sizeof tail;i++)assert(tail[i]==((voice.offset+i)&255));
    // Wrap to the first samples using RAM, even while the SD reader is unavailable.
    voice.offset=0;assert(read_voice(&voice,tail,sizeof tail)==sizeof tail);
    bank_clear();free(prefixes);prefixes=NULL;records=NULL;record_count=0;
    fclose(bank);bank=NULL;
}

static void verify_spatial_stops(void){
    static Record loop={.key="actor/loop",.bytes=4096,.flags=3,.gain=1};
    EntityState entities[2]={0};
    EntityDef defs[2]={0};
    director.state=entities;director.def=defs;director.count=2;
    records=&loop;record_count=1;ready=true;
    bank_attached_sound(0,"actor","loop",(Point){0},true,true,"head");
    bank_attached_sound(0,"actor","loop",(Point){0},true,true,"gun");
    bank_attached_sound(1,"actor","loop",(Point){0},true,true,"head");
    assert(scene_count==3);
    float pan,level;
    assert(sound_levels(&sounds[0].emitter,&pan,&level) && pan>0);
    // The music always has an entry, also when there is none.
    uint8_t saved[4*sizeof(SavedAmbient)];bool knows_music=false;
    assert(bank_ambient_size()==sizeof saved);
    bank_store_ambient(saved);
    assert(bank_restore_ambient(saved,sizeof saved,&knows_music) && knows_music && scene_count==3 && !resumed);
    // Saves from before the music was stored end with the last placed loop.
    assert(bank_restore_ambient(saved,3*sizeof(SavedAmbient),&knows_music) && !knows_music && scene_count==3);
    voices[1]=(Voice){.clip=&loop,.emitter=sounds[0].emitter};
    voices[2]=(Voice){.clip=&loop,.emitter=sounds[1].emitter};
    voices[3]=(Voice){.clip=&loop,.emitter={.owner=0}};
    bank_stop_spatial(0,"head");
    assert(scene_count==2 && !voices[1].clip && voices[2].clip && voices[3].clip);
    bank_stop_spatial(0,"");
    assert(scene_count==1 && sounds[0].emitter.owner==1 && !voices[2].clip && voices[3].clip);
    bank_clear();ready=false;
}

// A level's own track, and a loop without a place, go on after loading.
static void verify_saved_music(void){
    static Record loops[3]={
        {.key="ambient/hum",.bytes=8192,.flags=1,.gain=1},
        {.key="music/house",.bytes=1<<20,.flags=1,.gain=1},
        {.key="music/max_payne",.bytes=1<<20,.flags=1,.gain=1}
    };
    static int16_t samples[2][SAMPLES*BUFFERS];
    static EntityState entity[1];director.state=entity;director.count=1;
    records=loops;record_count=3;ready=true;
    voices[0]=(Voice){.clip=loops+1,.offset=123456,.samples=samples[0]};
    voices[1]=(Voice){.clip=loops,.samples=samples[1]};
    uint8_t saved[2*sizeof(SavedAmbient)];bool knows_music;
    for(unsigned menu=0;menu<2;menu++){
        if(menu)bank_interlude("max_payne",1); // The level's track, not the menu's.
        memset(saved,0,sizeof saved);
        assert(bank_ambient_size()==sizeof saved);bank_store_ambient(saved);
        if(menu)bank_interlude(NULL,1);
        bank_clear();assert(!voices[0].clip && !voices[1].clip);
        assert(bank_restore_ambient(saved,sizeof saved,&knows_music) && knows_music);
        assert(!voices[0].clip && scene_count==1 && !sounds[0].emitter.spatial);
        // Saving again before the first frame keeps the same track.
        uint8_t again[sizeof saved];assert(bank_ambient_size()==sizeof again);
        bank_store_ambient(again);assert(!memcmp(saved,again,sizeof saved));
        bank_tick();
        assert(voices[0].clip==loops+1 && voices[0].offset==123456 && voices[1].clip==loops && !resumed);
    }
    // Another track ordered in the meantime wins.
    assert(bank_restore_ambient(saved,sizeof saved,&knows_music));bank_music("max_payne");bank_tick();
    assert(voices[0].clip==loops+2);
    bank_clear();voices[0].samples=voices[1].samples=NULL;records=NULL;record_count=0;ready=false;
}

static void verify_interludes(void){
    static Record music[3]={
        {.key="music/graphic_novel",.bytes=1<<20,.flags=1,.gain=1},
        {.key="music/house",.bytes=1<<20,.flags=1,.gain=1},
        {.key="music/max_payne",.bytes=1<<20,.flags=1,.gain=1}
    };
    static int16_t samples[SAMPLES*BUFFERS];
    records=music;record_count=3;ready=true;
    voices[0]=(Voice){.clip=music+1,.offset=4096,.samples=samples};
    bank_interlude("graphic_novel",.5f);
    assert(voices[0].clip==music && !voices[0].offset && music_level==.5f);
    voices[0].offset=8192;
    bank_interlude(NULL,1);assert(voices[0].clip==music+1 && voices[0].offset==4096);
    bank_interlude(NULL,1);assert(voices[0].clip==music+1);
    // The menu has its own place, and so does the level each time.
    voices[0].offset=6000;
    bank_pause(true);bank_interlude("max_payne",1);
    assert(voices[0].clip==music+2 && !voices[0].offset);
    voices[0].offset=2048;
    bank_interlude(NULL,1);bank_pause(false);
    assert(voices[0].clip==music+1 && voices[0].offset==6000);
    // Silence stays silence, and an unknown piece changes nothing.
    bank_interlude("missing",1);assert(voices[0].clip==music+1 && !interlude);
    bank_music("none");assert(!voices[0].clip);
    bank_interlude("graphic_novel",.5f);assert(voices[0].clip==music && voices[0].offset==8192);
    bank_interlude(NULL,1);assert(!voices[0].clip);
    bank_interlude("max_payne",1);assert(voices[0].offset==2048);
    // A level that plays the same piece keeps its own place too.
    bank_interlude(NULL,1);voices[0].clip=music+2;voices[0].offset=512;
    bank_interlude("max_payne",1);bank_interlude(NULL,1);
    assert(voices[0].clip==music+2 && voices[0].offset==512);
    silence(0);voices[0].samples=NULL;records=NULL;record_count=0;ready=false;music_level=1;
}

static unsigned happens(const char *key){
    unsigned n=0;for(unsigned i=0;i<20000;i++)n+=sound_happens(key);
    return (n+100)/200;
}
static void verify_noise_ranges(void){
    for(unsigned i=1;i<sizeof noise_ranges/sizeof *noise_ranges;i++)assert(strcmp(noise_ranges[i-1].key,noise_ranges[i].key)<0);
    Record washer={.key="dynamic/washing_machine_running",.gain=1,.flags=3},cola={.key="dynamic/coke_machine_hum_loop",.gain=.5f,.flags=3};
    Record shot={.key="dynamic/washing_machine_running",.gain=1,.flags=2},other={.key="dynamic/unknown_loop",.gain=1,.flags=3};
    for(unsigned i=1;i<sizeof named_volumes/sizeof *named_volumes;i++)assert(strcmp(named_volumes[i-1].key,named_volumes[i].key)<0);
    // A bank that already knows the volume keeps it, and nothing is above full.
    Record gun={.key="weapons/shoot_beretta",.gain=1},known={.key="weapons/shoot_beretta",.gain=.5f},loud={.key="ambient/ac_hum_loop",.gain=1.5f},tune={.key="music/action",.gain=1};
    assert(fabsf(heard_volume(&gun)-.427f)<.001f && fabsf(heard_volume(&known)-.315f)<.001f && heard_volume(&loud)==1 && heard_volume(&tune)==1);
    Emitter e={0};noise_range(&e,&washer);assert(fabsf(e.full-.7f)<1e-6f && e.end==15);
    e=(Emitter){0};noise_range(&e,&cola);assert(e.end==20 && fabsf(heard_volume(&cola)-.315f)<.001f);
    e=(Emitter){0};noise_range(&e,&shot);assert(!e.end);noise_range(&e,&other);assert(!e.end);
}
static void verify_rare_sounds(void){
    assert(abs((int)happens("enemy/junkie_noise")-40)<=2);
    assert(abs((int)happens("debris/metal_plate_crash")-20)<=2);
    assert(happens("enemy/junkie_alert")==100 && happens("enemy/mobster_noise")==100);
}
// Max groans with his own voice, others keep the mobsters', and without the extra
// file nothing changes. Leaving a level must not lose the clips.
static void verify_own_hits(void){
    static Record known[2]={{.key="characters/zz",.at=9000,.bytes=4,.gain=1},{.key="enemy/mobster_gethit",.at=9004,.bytes=4,.gain=1}};
    EntityState entities[2]={0};director.state=entities;director.count=2;
    Emitter max={.owner=0},goon={.owner=1};
    records=malloc(sizeof known);assert(records);memcpy(records,known,sizeof known);record_count=2;
    add_hits();
    assert(record_count==2 && !strcmp(hit_voice(&max,"enemy/mobster_gethit"),"enemy/mobster_gethit"));
    Record own[2]={{.key="characters/max_gethit",.at=8+192,.bytes=4,.gain=.5f,.flags=2},
                   {.key="characters/max_gethit_wounded",.at=8+196,.bytes=4,.gain=.5f,.flags=2}};
    FILE *file=own_hits=tmpfile();assert(file);uint32_t count=2;
    fwrite("MPA1",4,1,file);fwrite(&count,4,1,file);fwrite(own,sizeof own,1,file);fwrite("abcdefgh",8,1,file);
    add_hits();own_hits=NULL;assert(record_count==4);
    for(unsigned i=1;i<record_count;i++)assert(strcmp(records[i-1].key,records[i].key)<0);
    prefixes=calloc(record_count,sizeof *prefixes);assert(prefixes);keep_hits();
    for(unsigned pass=0;pass<2;pass++,bank_clear()){
        const Record *r=find_clip(hit_voice(&max,"enemy/mobster_gethit"));
        assert(r && !strcmp(r->key,"characters/max_gethit"));
        Voice voice={.clip=r};char pcm[4];assert(read_voice(&voice,pcm,4)==4 && !memcmp(pcm,"abcd",4));
    }
    entities[0].wounded=true;assert(!strcmp(hit_voice(&max,"enemy/mobster_gethit"),"characters/max_gethit_wounded"));
    assert(!strcmp(hit_voice(&goon,"enemy/mobster_gethit"),"enemy/mobster_gethit"));
    assert(!strcmp(hit_voice(&max,"enemy/merc_gethit"),"enemy/merc_gethit"));
    free(prefixes);prefixes=NULL;free(records);records=NULL;record_count=0;free(hits);hits=NULL;
    director=(Director){0};
}
int main(void){
    verify_own_hits();
    verify_rare_sounds();
    verify_noise_ranges();
    verify_resident_loop();
    verify_spatial_stops();
    verify_interludes();
    verify_saved_music();
    static Record clips[]={
        {.key="dialog/line",.at=100,.bytes=32,.gain=1,.flags=VOICE_EN},
        {.key="dialog/line",.at=200,.bytes=32,.gain=1,.flags=VOICE_RU},
        {.key="dialog/only_ru",.at=300,.bytes=32,.gain=1,.flags=VOICE_RU},
        {.key="weapons/fire",.at=400,.bytes=32,.gain=1,.flags=2}
    };
    records=clips;record_count=4;voice_languages=3;
    assert(bank_voice_languages()==3);
    ui_settings.voice=0;
    for(unsigned i=0;i<32;i++)assert(find_clip("dialog/line")==clips+1);
    voices[1].clip=clips+1;sounds=NULL;
    ui_settings.voice=1;
    for(unsigned i=0;i<32;i++)assert(find_clip("dialog/line")==clips);
    assert(voices[1].clip==clips+1); // An active Russian line keeps its original storage.
    assert(find_clip("dialog/only_ru")==clips+2); // Missing alternate is safe.
    assert(find_clip("weapons/fire")==clips+3); // Legacy/common sounds are independent.
    assert(!find_clip("missing/line"));
    puts("Voice selection, active-clip stability, legacy sound and missing-alternate fallback passed");
    return 0;
}
