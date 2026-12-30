#include "language.h"
#include "campaign_file.h"
#include "audio_bank.h"
#include "director.h"
#include "campaign_world.h"
#include "ui.h"
#include <3ds.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "named_volumes.h"
#include "noise_ranges.h"
#include <string.h>
enum { FIRST_CHANNEL=4,VOICE_COUNT=12,SAMPLES=2048,BUFFERS=3 };
typedef struct {char key[80];uint32_t at,bytes;float gain;uint32_t flags;} Record;
typedef struct {unsigned owner,room;Point position;bool spatial,follow;uint8_t bone;bool carries;float full,end;} Emitter;
typedef struct {
    const Record *clip;Emitter emitter;
    double start;
    unsigned token,slot;
} SceneSound;
typedef struct {
    const Record *clip;
    uint32_t offset,next,read_start,read_bytes;
    uint8_t *read_ahead;
    int16_t *samples;
    ndspWaveBuf buffers[BUFFERS];
    Emitter emitter;
    uint64_t started;
    unsigned token;float strength;
} Voice;
static FILE *bank;
static Record *records;
typedef struct {uint8_t *data;unsigned bytes;bool owner;} CachedAudio;
static CachedAudio *prefixes;
enum { PREFIX_BYTES=2*SAMPLES*BUFFERS, PREFIX_LIMIT=1024*1024, SHORT_CLIP_BYTES=32*1024 };
static unsigned prefix_bytes;
static unsigned record_count;
enum { VOICE_RU=0x100, VOICE_EN=0x200, VOICE_MASK=0x300 };
static unsigned voice_languages;
unsigned bank_voice_languages(void){return voice_languages?voice_languages:MP_TEXT(1u,2u);}
FILE *bank_voice_file(const char *relative){
    char path[192];
    if(!relative || snprintf(path,sizeof path,"voice/%s/%s",ui_settings.voice?"en":"ru",relative)>=(int)sizeof path)return NULL;
    FILE *file=campaign_file(path);return file?file:campaign_file(relative);
}
static Voice voices[VOICE_COUNT];
enum { READ_AHEAD=16*1024 };
typedef struct {
    const Record *clip;unsigned start,bytes;
    uint8_t *data;bool pending,busy,ready,failed;
} StreamRead;
static StreamRead reads[VOICE_COUNT];
static Thread reader;
static LightLock read_lock;
static LightEvent read_event;
static bool read_stop;
// SD writes (notably autosaves) can hold the FS service for seconds. Only this
// worker touches streaming PCM; the game thread consumes completed RAM pages.
static void stream_reader(void *arg){
    (void)arg;FILE *stream=campaign_file("audio.bank");
    if(stream)setvbuf(stream,NULL,_IONBF,0);
    for(;;){
        LightEvent_Wait(&read_event);
        LightLock_Lock(&read_lock);bool stop=read_stop;LightLock_Unlock(&read_lock);
        if(stop)break;
        for(unsigned i=0;i<VOICE_COUNT;i++){
            StreamRead *r=reads+i;
            LightLock_Lock(&read_lock);
            bool pending=r->pending;const Record *clip=r->clip;unsigned start=r->start,bytes=r->bytes;
            if(pending){r->pending=false;r->busy=true;}
            LightLock_Unlock(&read_lock);
            if(!pending)continue;
            bool ok=stream && !fseek(stream,clip->at+start,SEEK_SET) && fread(r->data,1,bytes,stream)==bytes;
            if(!ok && stream)clearerr(stream);
            LightLock_Lock(&read_lock);r->busy=false;r->ready=ok;r->failed=!ok;LightLock_Unlock(&read_lock);
        }
    }
    if(stream)fclose(stream);
}
static void request_read(Voice *v,unsigned start){
    StreamRead *r=reads+(v-voices);
    if(start>=v->clip->bytes){if(v->clip->flags&1)start=0;else return;}
    LightLock_Lock(&read_lock);
    bool covered=r->clip==v->clip && start>=r->start && start-r->start<r->bytes;
    bool queue=!r->busy && !(covered && (r->pending || r->ready || r->failed));
    if(queue){
        r->clip=v->clip;r->start=start;r->bytes=v->clip->bytes-start;
        if(r->bytes>READ_AHEAD)r->bytes=READ_AHEAD;
        r->pending=true;r->ready=r->failed=false;
    }
    LightLock_Unlock(&read_lock);
    if(queue)LightEvent_Signal(&read_event);
}
static Point listener;
static unsigned listener_room,scene_count,scene_capacity,next_token;
static SceneSound *sounds;
static float music_level=1;
void bank_music_level(float level){music_level=level;}
static uint64_t last_tick;
static double sample_clock;
static float heading;
static bool ready,paused;
static float effect_rate=1;
_Static_assert(sizeof(Record)==96,"Audio bank record");
// The original turns a volume into a third of 10000 hundredths of a decibel for
// each factor of ten, and full volume is the limit. A half is heard as .31.
static float heard_volume(const Record *r){
    unsigned lo=0,hi=sizeof named_volumes/sizeof *named_volumes;float volume=r->gain;
    while(lo<hi){unsigned mid=(lo+hi)/2;if(strcmp(named_volumes[mid].key,r->key)<0)lo=mid+1;else hi=mid;}
    if(volume==1 && lo<sizeof named_volumes/sizeof *named_volumes && !strcmp(named_volumes[lo].key,r->key))volume=named_volumes[lo].volume;
    return volume>0?fminf(1,powf(volume,5/3.f)):0;
}
// Max's own hit recordings. No sound script mentions them, so they are in a small
// file of their own that a converted game can also get later. They stay in memory.
enum { RESIDENT=0x2000, HITS_LIMIT=512*1024, HITS_MAX=16 };
static uint8_t *hits;
static void add_hits(void){
    FILE *file=campaign_file("max_hits.bank");if(!file)return;
    long size=fseek(file,0,SEEK_END)?0:ftell(file);uint32_t count=0;
    if(size>8 && size<=HITS_LIMIT && !fseek(file,0,SEEK_SET) && (hits=malloc(size)) && fread(hits,1,size,file)==(size_t)size && !memcmp(hits,"MPA1",4))
        memcpy(&count,hits+4,4);
    fclose(file);
    bool fits=count && count<=HITS_MAX && 8+count*sizeof(Record)<=(size_t)size;
    Record *grown=fits?realloc(records,(record_count+count)*sizeof(Record)):NULL;
    if(!grown){free(hits);hits=NULL;return;}
    records=grown;
    for(unsigned i=0;i<count;i++){
        Record r;memcpy(&r,hits+8+i*sizeof r,sizeof r);
        if(!memchr(r.key,0,sizeof r.key) || !r.bytes || (r.bytes&1) || (r.at&1) || r.at>(uint32_t)size || r.bytes>(uint32_t)size-r.at)continue;
        r.gain=heard_volume(&r);r.flags=2|RESIDENT;
        unsigned at=record_count++;
        while(at && strcmp(records[at-1].key,r.key)>0){records[at]=records[at-1];at--;}
        records[at]=r;
    }
}
static void keep_hits(void){
    if(hits)for(unsigned i=0;i<record_count;i++)
        if(records[i].flags&RESIDENT)prefixes[i]=(CachedAudio){hits+records[i].at,records[i].bytes,false};
}
bool bank_open(void) {
    bank=campaign_file("audio.bank");if(!bank)return false;
    char magic[4];
    if(fread(magic,4,1,bank)!=1 || memcmp(magic,"MPA1",4) || fread(&record_count,4,1,bank)!=1 || !record_count || record_count>8192) goto fail;
    records=malloc(record_count*sizeof(Record));
    if(!records || fread(records,sizeof(Record),record_count,bank)!=record_count || fseek(bank,0,SEEK_END))goto fail;
    long size=ftell(bank);
    for(unsigned i=0;i<record_count;i++) {
        Record *r=records+i;
        if(!memchr(r->key,0,sizeof r->key) || !r->bytes || (r->bytes&1) || size<0 || r->at>(unsigned long)size ||
           r->bytes>(unsigned long)size-r->at || (i && strcmp(r[-1].key,r->key)>0)) goto fail;
        r->gain=heard_volume(r);
    }
    add_hits();
    voice_languages=0;
    for(unsigned i=0;i<record_count;i++){
        if(records[i].flags&VOICE_RU)voice_languages|=1;
        if(records[i].flags&VOICE_EN)voice_languages|=2;
    }
    if(!(bank_voice_languages()&(1u<<ui_settings.voice)))ui_settings.voice=bank_voice_languages()&1?0:1;
    if(R_FAILED(ndspInit()))goto fail;
    ready=true;
    prefixes=calloc(record_count,sizeof(*prefixes));
    if(!prefixes)goto fail;
    keep_hits();
    for(unsigned i=0;i<VOICE_COUNT;i++){
        voices[i].samples=linearAlloc(SAMPLES*BUFFERS*sizeof(int16_t));
        voices[i].read_ahead=malloc(READ_AHEAD);reads[i].data=malloc(READ_AHEAD);
        if(!voices[i].samples || !voices[i].read_ahead || !reads[i].data)goto fail;
    }
    LightLock_Init(&read_lock);LightEvent_Init(&read_event,RESET_ONESHOT);read_stop=false;
    reader=threadCreate(stream_reader,NULL,16*1024,0x31,-2,false);
    if(!reader)goto fail;
    ready=true;return true;
fail:bank_close();return false;
}
// What a save was playing. It starts with the first frame, not while loading.
static const Record *resumed;
static uint32_t resumed_at;
static void silence(unsigned slot) {
    Voice *v=voices+slot;
    if(ready) ndspChnWaveBufClear(FIRST_CHANNEL+slot);
    int16_t *samples=v->samples;uint8_t *read_ahead=v->read_ahead;
    *v=(Voice){.samples=samples,.read_ahead=read_ahead};
}
void bank_silence(void) {
    for(unsigned i=0;i<VOICE_COUNT;i++)silence(i);
    resumed=NULL;
    free(sounds);sounds=NULL;scene_count=scene_capacity=0;last_tick=0;sample_clock=0;
}
void bank_clear(void) {
    bank_silence();
    if(prefixes){
        for(unsigned i=0;i<record_count;i++)if(prefixes[i].owner)free(prefixes[i].data);
        memset(prefixes,0,record_count*sizeof(*prefixes));
        keep_hits();
    }
    prefix_bytes=0;
}
void bank_close(void) {
    if(reader){
        LightLock_Lock(&read_lock);read_stop=true;LightLock_Unlock(&read_lock);LightEvent_Signal(&read_event);
        threadJoin(reader,UINT64_MAX);threadFree(reader);reader=NULL;
    }
    bank_clear();
    for(unsigned i=0;i<VOICE_COUNT;i++){
        if(voices[i].samples)linearFree(voices[i].samples);
        free(voices[i].read_ahead);voices[i]=(Voice){0};
        free(reads[i].data);reads[i]=(StreamRead){0};
    }
    if(ready) ndspExit();
    if(bank) fclose(bank);
    free(prefixes);prefixes=NULL;free(hits);hits=NULL;free(records);bank=NULL;records=NULL;record_count=0;voice_languages=0;ready=paused=false;
}
static const Record *find_clip(const char *key) {
    unsigned lo=0,hi=record_count;
    while(lo<hi){unsigned mid=(lo+hi)/2;if(strcmp(records[mid].key,key)<0)lo=mid+1;else hi=mid;}
    if(lo==record_count || strcmp(records[lo].key,key))return NULL;
    unsigned limit=lo+1;while(limit<record_count && !strcmp(records[limit].key,key))limit++;
    unsigned preferred=ui_settings.voice?VOICE_EN:VOICE_RU,count=0;
    for(unsigned i=lo;i<limit;i++)if(!(records[i].flags&VOICE_MASK) || (records[i].flags&preferred))count++;
    if(!count)return records+lo+rand()%(limit-lo);
    unsigned choice=rand()%count;
    for(unsigned i=lo;i<limit;i++)if(!(records[i].flags&VOICE_MASK) || (records[i].flags&preferred)){
        if(!choice--)return records+i;
    }
    return records+lo;
}
static double sound_time(void){
    uint64_t now=svcGetSystemTick();
    if(last_tick && !paused)sample_clock+=(now-last_tick)*(22050.0/SYSCLOCK_ARM11)*effect_rate;
    last_tick=now;return sample_clock;
}
static unsigned token(void){if(!++next_token)++next_token;return next_token;}
static const char *const attachment_names[]={"","head","gun","pelvis"};
static unsigned sound_bone(const char *name){
    for(unsigned i=0;i<sizeof attachment_names/sizeof *attachment_names;i++)if(!strcmp(name,attachment_names[i]))return i;
    return sizeof attachment_names/sizeof *attachment_names;
}
// Levels call out from behind closed doors and from rooms further on, such as
// the scream upstairs in the prologue. The recordings are already muffled.
enum { SCRIPT_REACH=40 };
// The original hands both ranges to DirectSound: a noise fades with full/distance
// and is not heard beyond the end.
static void noise_range(Emitter *e,const Record *r){
    if(!(r->flags&1))return;
    unsigned lo=0,hi=sizeof noise_ranges/sizeof *noise_ranges;
    while(lo<hi){unsigned mid=(lo+hi)/2;if(strcmp(noise_ranges[mid].key,r->key)<0)lo=mid+1;else hi=mid;}
    if(lo==sizeof noise_ranges/sizeof *noise_ranges || strcmp(noise_ranges[lo].key,r->key))return;
    e->full=noise_ranges[lo].full;e->end=noise_ranges[lo].end;
}
static bool sound_levels(const Emitter *e,float *pan,float *attenuation){
    *pan=0;*attenuation=1;
    if(!e->spatial)return true;
    Point pos=e->position,apparent;unsigned room=e->room;
    if(e->follow){
        if(e->owner>=director.count)return false;
        room=director.state[e->owner].room;
        if(!e->owner || (director.def[e->owner].flags&4)){
            pos=director.state[e->owner].position;
            if(e->bone && e->bone<sizeof attachment_names/sizeof *attachment_names)
                campaign_bone_frame(e->owner,attachment_names[e->bone],&pos,NULL,NULL);
        }
        else director_pose(e->owner,&pos,NULL,NULL);
    }
    float distance;
    if(!campaign_sound_path(listener_room,listener,room,pos,director.exits,&apparent,&distance) &&
       (!e->carries || !campaign_sound_reach(listener_room,listener,room,pos,director.exits,SCRIPT_REACH,&apparent,&distance)))return false;
    float dx=apparent.x-listener.x,dz=apparent.z-listener.z;
    *pan=(cosf(heading)*dx-sinf(heading)*dz)/fmaxf(1,hypotf(dx,dz));
    if(e->end>0){
        *attenuation=distance>e->full?e->full/distance:1;
        return distance<=e->end;
    }
    *attenuation=1/(1+.13f*distance);return true;
}
// The original gives every sound a priority: rats and footsteps 5, voices 50,
// explosions 100. Here a sound the level asked for comes before whatever
// happens to be going on around it. A loop may give way, it resumes later.
static float importance(const Record *r,const Emitter *e,float attenuation){
    float level=r->gain*attenuation;
    return r->flags&1?.5f*level:e->carries?8*level:level;
}
static void mix(unsigned slot,float pan,float attenuation) {
    Voice *v=voices+slot;
    float gain=v->clip->gain*(slot?ui_settings.volume:ui_settings.music*music_level)*.25f*attenuation;
    v->strength=importance(v->clip,&v->emitter,attenuation);
    float levels[12]={gain*(1-pan*.65f),gain*(1+pan*.65f)};
    ndspChnSetMix(FIRST_CHANNEL+slot,levels);
}
void bank_preload(const char *group,const char *name){
    if(!prefixes)return;
    char key[80];if(snprintf(key,sizeof key,"%s/%s",group,name)>=(int)sizeof key)return;
    unsigned lo=0,hi=record_count;
    while(lo<hi){unsigned mid=(lo+hi)/2;if(strcmp(records[mid].key,key)<0)lo=mid+1;else hi=mid;}
    for(unsigned i=lo;i<record_count && !strcmp(records[i].key,key);i++){
        if(prefixes[i].data)continue;
        // Weapon tails recur during rapid fire. Keep the complete short effect,
        // within the same fixed stage cache, instead of reading its tail mid-shot.
        bool hot=(!strcmp(group,"weapons") && !strncmp(name,"shoot",5)) ||
                 (!strcmp(group,"projectiles") && !strncmp(name,"bullethit",9));
        // Small ambient loops must survive SD stalls for the entire cycle.
        // The washing-machine loop is just over 96 KiB and used to stream
        // every tail despite being authored as a resident Xbox sound.
        unsigned limit=(records[i].flags&1)?128*1024:hot?96*1024:SHORT_CLIP_BYTES;
        unsigned bytes=records[i].bytes<=limit?records[i].bytes:PREFIX_BYTES;
        if(bytes>PREFIX_LIMIT-prefix_bytes)return;
        uint8_t *data=malloc(bytes);if(!data)return;
        if(fseek(bank,records[i].at,SEEK_SET) || fread(data,1,bytes,bank)!=bytes){free(data);continue;}
        // Different materials and sound names can share one PCM range in the bank.
        for(unsigned j=0;j<record_count;j++)
            if(records[j].at==records[i].at && records[j].bytes==records[i].bytes)
                prefixes[j]=(CachedAudio){data,bytes,j==i};
        prefix_bytes+=bytes;
    }
}
// Return the bytes available now, 0 while reading or -1 on I/O failure.
// A spatial sound can resume mid-block when a door opens. Queue the cached
// part immediately and let the next DSP buffer start on the stream boundary.
static int read_voice(Voice *v,void *out,unsigned bytes){
    const CachedAudio *cached=prefixes?prefixes+(v->clip-records):NULL;
    if(cached && v->offset<cached->bytes){
        unsigned available=cached->bytes-v->offset;
        if(bytes>available)bytes=available;
        memcpy(out,cached->data+v->offset,bytes);
        if(cached->bytes<v->clip->bytes)request_read(v,cached->bytes);
        return (int)bytes;
    }
    // Keep consecutive samples from each independent stream across DSP refills.
    if(v->offset<v->read_start || v->offset>=v->read_start+v->read_bytes){
        StreamRead *r=reads+(v-voices);int result=0;
        LightLock_Lock(&read_lock);
        if(r->clip==v->clip && v->offset>=r->start && v->offset-r->start<r->bytes){
            if(r->ready){
                memcpy(v->read_ahead,r->data,r->bytes);v->read_start=r->start;v->read_bytes=r->bytes;
                r->ready=false;result=1;
            }else if(r->failed){
                // Nothing starts the level's music again, so it waits and retries.
                if(v==voices)r->failed=false;
                else result=-1;
            }
        }
        LightLock_Unlock(&read_lock);
        if(result<=0){if(!result)request_read(v,v->offset);return result;}
    }
    unsigned start=v->offset-v->read_start,available=v->read_bytes-start;
    if(bytes>available)bytes=available;
    memcpy(out,v->read_ahead+start,bytes);
    if(available-bytes<=2*SAMPLES)request_read(v,v->read_start+v->read_bytes);
    return (int)bytes;
}
static void fill(unsigned slot) {
    Voice *v=voices+slot;if(!v->clip) return;
    for(unsigned k=0;k<BUFFERS;k++) {
        ndspWaveBuf *b=v->buffers+v->next;
        if(b->status==NDSP_WBUF_PLAYING || b->status==NDSP_WBUF_QUEUED) return;
        if(v->offset==v->clip->bytes) {
            if(v->clip->flags&1) v->offset=0;
            else {
                for(unsigned j=0;j<BUFFERS;j++) if(v->buffers[j].status==NDSP_WBUF_PLAYING || v->buffers[j].status==NDSP_WBUF_QUEUED)return;
                silence(slot);return;
            }
        }
        unsigned n=(v->clip->bytes-v->offset)/2;if(n>SAMPLES)n=SAMPLES;
        int16_t *data=v->samples+v->next*SAMPLES;
        int result=read_voice(v,data,2*n);
        if(result<=0){if(result<0)silence(slot);return;}
        v->offset+=(unsigned)result;DSP_FlushDataCache(data,(unsigned)result);
        *b=(ndspWaveBuf){.data_pcm16=data,.nsamples=(unsigned)result/2};ndspChnWaveBufAdd(FIRST_CHANNEL+slot,b);
        v->next=(v->next+1)%BUFFERS;
    }
}
static void play(unsigned slot,const Record *record,Emitter emitter,float pan,float attenuation,uint32_t offset,unsigned serial) {
    silence(slot);Voice *v=voices+slot;
    if(!v->samples)return;
    v->clip=record;v->emitter=emitter;v->offset=offset;v->token=serial;v->started=svcGetSystemTick();
    ndspChnReset(FIRST_CHANNEL+slot);ndspChnSetFormat(FIRST_CHANNEL+slot,NDSP_FORMAT_MONO_PCM16);
    ndspChnSetRate(FIRST_CHANNEL+slot,22050*(slot?effect_rate:1));ndspChnSetInterp(FIRST_CHANNEL+slot,NDSP_INTERP_LINEAR);
    mix(slot,pan,attenuation);fill(slot);
}
bool bank_music_loops(const char *name){
    char key[80];if(!ready || snprintf(key,sizeof key,"music/%s",name)>=(int)sizeof key)return false;
    const Record *r=find_clip(key);return r && (r->flags&1);
}
void bank_music(const char *name) {
    if(!ready)return;
    resumed=NULL;
    char key[80];if(snprintf(key,sizeof key,"music/%s",name)>=(int)sizeof key)return;
    if(voices[0].clip && !strcmp(voices[0].clip->key,key))return;
    const Record *r=find_clip(key);
    if(r)play(0,r,(Emitter){0},0,1,0,0);
    else if(!name[0] || !strcmp(name,"none"))silence(0);
}
// The menu and the graphic novels have music of their own. What the level was
// playing, or was just told to play, goes on from the same place afterwards,
// and each of the two pieces carries on where it stopped last time.
static bool interlude;
static const Record *kept;
static uint32_t kept_at;
void bank_interlude(const char *name,float level){
    static const Record *piece[2];
    static uint32_t left_at[2];
    static unsigned which;
    if(!ready)return;
    if(interlude){
        interlude=false;
        left_at[which]=voices[0].clip==piece[which]?voices[0].offset:0;
        if(kept)play(0,kept,(Emitter){0},0,1,kept_at,0);
        else silence(0);
    }
    if(!name)return;
    char key[80];if(snprintf(key,sizeof key,"music/%s",name)>=(int)sizeof key)return;
    const Record *r=find_clip(key);if(!r)return;
    kept=voices[0].clip;kept_at=kept?voices[0].offset:0;
    which=piece[0]!=r && (piece[1]==r || piece[0]);
    if(piece[which]!=r){piece[which]=r;left_at[which]=0;}
    interlude=true;music_level=level;
    play(0,r,(Emitter){0},0,1,left_at[which],0);
}
// Returns 0, the music's own voice, when everything playing matters more.
static unsigned effect_slot(float strength,bool immediate){
    unsigned weakest=0;
    for(unsigned i=1;i<VOICE_COUNT;i++){
        const Voice *v=voices+i,*w=voices+weakest;
        if(!v->clip)return i;
        // Only a loop can be taken up again, so a waiting sound replaces nothing else.
        if(!immediate && !(v->token && (v->clip->flags&1)))continue;
        if(!weakest || v->strength<w->strength || (v->strength==w->strength && v->started<w->started))weakest=i;
    }
    if(!weakest)return 0;
    float held=voices[weakest].strength;
    return immediate?(strength>=held?weakest:0):(strength>1.2f*held?weakest:0);
}
// Keep time for inaudible emitters without reading PCM or holding a channel.
// Opening a door halfway through a line reveals the part currently being spoken.
static bool update_sound(SceneSound *s,double now,bool immediate){
    const Record *r=s->clip;
    bool active=s->slot && voices[s->slot].token==s->token;
    uint64_t frame=(uint64_t)(now-s->start);
    unsigned samples=r->bytes/2;
    if(!active && !(r->flags&1) && frame>=samples)return false;
    float pan,level;
    if(!sound_levels(&s->emitter,&pan,&level)){
        if(active)silence(s->slot);
        s->slot=0;return (r->flags&1) || frame<samples;
    }
    if(active){
        mix(s->slot,pan,level);fill(s->slot);
        return voices[s->slot].token==s->token || (r->flags&1);
    }
    unsigned slot=effect_slot(importance(r,&s->emitter,level),immediate && !(r->flags&1));
    if(slot){
        uint32_t offset=(r->flags&1?frame%samples:frame)*2;
        play(slot,r,s->emitter,pan,level,offset,s->token);s->slot=slot;
    }
    return true;
}
// The original's sound scripts give a few sounds a probability below 100%.
// The packed bank doesn't carry it.
static bool sound_happens(const char *key){
    static const struct {const char *key;unsigned percent;} rare[]={
        {"enemy/junkie_noise",40},{"debris/metal_plate_crash",20},{"projectiles/fraghit_generic",10}};
    for(unsigned i=0;i<sizeof rare/sizeof *rare;i++)if(!strcmp(rare[i].key,key))return rand()%100<(int)rare[i].percent;
    return true;
}
// The original lets Max groan with the mobsters' voices when he is hit.
static const char *hit_voice(const Emitter *e,const char *key){
    if(e->owner || !hits || strcmp(key,"enemy/mobster_gethit"))return key;
    const EntityState *max=director.state;
    const char *own=max->wounded || max->force_wounded?"characters/max_gethit_wounded":"characters/max_gethit";
    return find_clip(own)?own:key;
}
static void effect(Emitter e,const char *group,const char *name,bool force_spatial) {
    if(!ready)return;
    char key[80];if(snprintf(key,sizeof key,"%s/%s",group,name)>=(int)sizeof key)return;
    const Record *r=find_clip(hit_voice(&e,key));if(!r || !sound_happens(key))return;
    e.spatial=e.spatial && (force_spatial || (r->flags&2));
    e.carries=e.carries && !(r->flags&1);
    if(e.spatial){
        if(r->flags&1)for(unsigned i=0;i<scene_count;i++){
            if(sounds[i].emitter.owner==e.owner && sounds[i].emitter.bone==e.bone && !strcmp(sounds[i].clip->key,key))return;
        }
        if(scene_count==scene_capacity){
            unsigned capacity=scene_capacity?2*scene_capacity:8;
            SceneSound *grown=realloc(sounds,capacity*sizeof(*grown));if(!grown)return;
            sounds=grown;scene_capacity=capacity;
        }
        double now=sound_time();
        noise_range(&e,r);
        SceneSound *s=sounds+scene_count++;
        *s=(SceneSound){.clip=r,.emitter=e,.start=now,.token=token()};
        update_sound(s,now,true);
    }else{
        if(r->flags&1)for(unsigned i=1;i<VOICE_COUNT;i++){
            if(voices[i].clip && voices[i].emitter.owner==e.owner && !strcmp(voices[i].clip->key,key))return;
        }
        unsigned slot=effect_slot(importance(r,&e,1),true);
        if(slot)play(slot,r,e,0,1,0,0);
    }
}
void bank_sound(unsigned owner,const char *group,const char *name){
    // Max's own rapid fire must not push out a line someone is speaking.
    effect((Emitter){.owner=owner,.carries=strcmp(group,"weapons")!=0},group,name,false);
}
void bank_impact_sound(unsigned owner,unsigned room,Point point,const char *key,const char *material){
    if(!ready)return;
    char sound[80];snprintf(sound,sizeof sound,"%s/%s",key,material);
    if(!strcmp(material,"default") || !find_clip(sound))snprintf(sound,sizeof sound,"%s",key);
    char *name=strchr(sound,'/');if(!name)return;
    *name++=0;effect((Emitter){owner,room,point,true,false,0,false,0,0},sound,name,true);
}
void bank_scene_sound(unsigned owner,const char *group,const char *name,Point pos,bool follow,bool force_spatial){
    bank_attached_sound(owner,group,name,pos,follow,force_spatial,"");
}
void bank_attached_sound(unsigned owner,const char *group,const char *name,Point pos,bool follow,bool force_spatial,const char *bone){
    if(owner>=director.count)return;
    effect((Emitter){owner,director.state[owner].room,pos,true,follow,sound_bone(bone),false,0,0},group,name,force_spatial);
}
void bank_script_sound(unsigned owner,const char *group,const char *name,Point pos,bool follow,bool force_spatial,const char *bone){
    if(owner>=director.count)return;
    effect((Emitter){owner,director.state[owner].room,pos,true,follow,sound_bone(bone),true,0,0},group,name,force_spatial);
}
// A loop with a place in the level, one without, or the level's music. The music
// always has an entry, with an empty name for silence and its sample in pos.x.
enum { SAVED_PLACED,SAVED_PLAIN,SAVED_MUSIC };
typedef struct {char key[80];Point pos;uint16_t owner,room;uint8_t follow,bone,kind,padding;} SavedAmbient;
_Static_assert(sizeof(SavedAmbient)==100,"Ambient checkpoint layout");
static bool plain_loop(const Voice *v){return v->clip && !v->token && (v->clip->flags&1);}
size_t bank_ambient_size(void){
    unsigned n=1;for(unsigned i=0;i<scene_count;i++)if(sounds[i].clip->flags&1)n++;
    for(unsigned i=1;i<VOICE_COUNT;i++)n+=plain_loop(voices+i);
    return n*sizeof(SavedAmbient);
}
void bank_store_ambient(void *data){
    uint8_t *out=data;
    for(unsigned i=0;i<scene_count;i++){
        const SceneSound *a=sounds+i;if(!(a->clip->flags&1))continue;
        SavedAmbient saved={.pos=a->emitter.position,.owner=a->emitter.owner,.room=a->emitter.room,.follow=a->emitter.follow,.bone=a->emitter.bone,.kind=a->emitter.spatial?SAVED_PLACED:SAVED_PLAIN};
        memcpy(saved.key,a->clip->key,sizeof saved.key);
        memcpy(out,&saved,sizeof saved);out+=sizeof saved;
    }
    for(unsigned i=1;i<VOICE_COUNT;i++)if(plain_loop(voices+i)){
        SavedAmbient saved={.owner=voices[i].emitter.owner,.kind=SAVED_PLAIN};
        memcpy(saved.key,voices[i].clip->key,sizeof saved.key);
        memcpy(out,&saved,sizeof saved);out+=sizeof saved;
    }
    const Record *track=resumed?resumed:interlude?kept:voices[0].clip;
    uint32_t at=resumed?resumed_at:interlude?kept_at:voices[0].offset;
    SavedAmbient saved={.pos={track?at/2:0,0,0},.kind=SAVED_MUSIC};
    if(track)memcpy(saved.key,track->key,sizeof saved.key);
    memcpy(out,&saved,sizeof saved);
}
bool bank_restore_ambient(const void *data,size_t bytes,bool *knows_music){
    *knows_music=false;
    if(bytes%sizeof(SavedAmbient))return false;
    unsigned count=bytes/sizeof(SavedAmbient);
    SceneSound *restored=count && ready?malloc(count*sizeof(*restored)):NULL;
    if(count && ready && !restored)return false;
    const uint8_t *in=data;unsigned used=0;double now=sound_time();
    for(unsigned i=0;i<count;i++,in+=sizeof(SavedAmbient)){
        SavedAmbient s;memcpy(&s,in,sizeof s);
        if(!memchr(s.key,0,sizeof s.key) || s.owner>=director.count || s.follow>1 ||
           !isfinite(s.pos.x) || !isfinite(s.pos.y) || !isfinite(s.pos.z)){free(restored);return false;}
        const Record *r=restored?find_clip(s.key):NULL;
        if(s.kind==SAVED_MUSIC){
            *knows_music=true;resumed=r;
            resumed_at=r && s.pos.x>=0 && s.pos.x<r->bytes/2?2*(uint32_t)s.pos.x:0;
            continue;
        }
        if(r && (r->flags&1)){
            Emitter e={s.owner,s.room,s.pos,s.kind==SAVED_PLACED,s.follow!=0,s.bone,false,0,0};
            if(e.spatial)noise_range(&e,r);
            restored[used++]=(SceneSound){.clip=r,.emitter=e,.start=now,.token=token()};
        }
    }
    for(unsigned i=1;i<VOICE_COUNT;i++)if(voices[i].clip && voices[i].emitter.spatial)silence(i);
    free(sounds);sounds=restored;scene_count=used;scene_capacity=restored?count:0;
    return true;
}
static bool stopped_source(const Emitter *e,unsigned owner,unsigned bone){
    return e->spatial && e->owner==owner && (!bone || e->bone==bone);
}
void bank_stop_spatial(unsigned owner,const char *name) {
    if(!ready)return;
    unsigned bone=sound_bone(name);
    if(bone>=sizeof attachment_names/sizeof *attachment_names)return;
    for(unsigned i=1;i<VOICE_COUNT;i++)
        if(voices[i].clip && stopped_source(&voices[i].emitter,owner,bone))silence(i);
    for(unsigned i=scene_count;i>0;i--)
        if(stopped_source(&sounds[i-1].emitter,owner,bone))sounds[i-1]=sounds[--scene_count];
}
void bank_time_scale(float scale) {
    if(scale==effect_rate)return;
    sound_time();effect_rate=scale;
    if(ready)for(unsigned i=1;i<VOICE_COUNT;i++)if(voices[i].clip)ndspChnSetRate(FIRST_CHANNEL+i,22050*scale);
}
void bank_tick(void) {
    if(ready && paused && interlude && voices[0].clip){mix(0,0,1);fill(0);}
    if(!ready || paused)return;
    if(resumed){const Record *r=resumed;resumed=NULL;play(0,r,(Emitter){0},0,1,resumed_at,0);}
    double now=sound_time();
    for(unsigned i=0;i<VOICE_COUNT;i++)if(voices[i].clip && !voices[i].token){mix(i,0,1);fill(i);}
    for(unsigned i=0;i<scene_count;){
        if(update_sound(sounds+i,now,false))i++;
        else sounds[i]=sounds[--scene_count];
    }
}
void bank_listener(unsigned room,Point pos,float yaw){listener_room=room;listener=pos;heading=yaw;}
void bank_pause(bool pause) {
    sound_time();paused=pause;if(!ready)return;
    for(unsigned i=0;i<VOICE_COUNT;i++)if(voices[i].clip)ndspChnSetPaused(FIRST_CHANNEL+i,pause);
}
