// Hardware test hooks: lets ctr-hwtest drive and measure the game on a real console. Built only with MP_HWLINK set
// (scripts/build_native.py), never in a release. The game's own sources stay untouched: everything here sits behind the
// linker's --wrap, so a test build runs the same code as a release.
//
// A test build is the code-only "Mini" engine started as a 3dsx: it reads the resources of the installed game
// (below sdmc:/3ds/maxpayne/) and writes saves, settings and its log only below sdmc:/3ds/hwtest/maxpayne/.
#undef osGet3DSliderState
#include "hwtarget.c"

#include <citro3d.h>
#include <math.h>
#include <sys/stat.h>
#include "../../source/native/campaign.h"
#include "../../source/native/campaign_world.h"
#include "../../source/native/director.h"
#include "../../source/native/game_rules.h"
#include "../../source/native/pose_bank.h"
#include "../../source/native/render.h"
#include "../../source/native/ui.h"

#define GAME_DIR "sdmc:/3ds/maxpayne"
#define TEST_DIR HWTEST_DIR "maxpayne"
#define WAIT_FRAMES 7200

enum Step { IDLE_STEP, HOLD, WAIT_CONTROLS, WAIT_STAGE };
typedef struct { double sum, worst; } Sum;

static struct {
	enum Step step;
	int left;
	u32 keys, down, before;
	circlePosition pad, stick;
	touchPosition touch;
	bool has_pad, has_stick;
	// "stage" / "load": leave whatever runs, then start this from the title menu
	bool pending, started;
	char stage[64], now[64];
	int slot;
	bool in_menu, in_campaign, movies, comics, god;
	float hp, slider;
	bool turn, move; float yaw; Point to; int room; // "yaw" / "place", applied where the game takes over its player for a frame
	bool linked, drew;
	u64 last;
	// "mark" ... "report"
	unsigned frames, over17, over34, over51, gpu_late, cpu_late; // late: more than one screen refresh (16.7 ms) by itself
	Sum ms, gpu, busy, skin, effects, commands, read, still; // read / still: skinning in frames with / without animation reads from the SD card
	unsigned read_frames, reads, slow_logged;
	u64 last_reads;
} t = {.slider = -1, .room = -1};

float hwtest_slider(void) { return t.slider >= 0 ? t.slider : osGet3DSliderState(); }

static unsigned experiment;
static bool playing(void) { return t.in_campaign && !t.pending && director.state && director.count; }

static void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void say(const char *fmt, ...) {
	char s[320];
	va_list ap; va_start(ap, fmt); vsnprintf(s, sizeof s, fmt, ap); va_end(ap);
	hwtLog(s);
}

static void fields(char *out, size_t n) {
	const EntityState *p = playing() ? director.state : NULL;
	snprintf(out, n, "stage=%s\nroom=%u\ncontrols=%d\nhp=%.0f\npos=%.2f %.2f %.2f\nyaw=%.2f\nvram_free_kb=%lu\n", t.in_campaign ? t.now : "-",
	         p ? p->room : 0, p ? director.controls : 0, p ? p->hp : 0, p ? p->position.x : 0, p ? p->position.y : 0, p ? p->position.z : 0,
	         p ? p->yaw : 0, (unsigned long)(vramSpaceFree() >> 10));
}

// ---------------------------------------------------------------- files: reads and writes of the player's folder go to the test folder
FILE *__real_fopen(const char *path, const char *mode);
int __real_rename(const char *from, const char *to);
int __real_remove(const char *path);
static const char *redirect(const char *path, char buf[160]) {
	const size_t n = strlen(GAME_DIR);
	if (strncmp(path, GAME_DIR "/", n + 1) || !strncmp(path + n, "/campaign/", 10) || !strncmp(path + n, "/pc/campaign/", 13) || !strncmp(path + n, "/xbox/campaign/", 15)) return path;
	snprintf(buf, 160, TEST_DIR "%s", path + n);
	return buf;
}
// "pc 0|1": campaign files converted from the PC version, where the test folder has them, in place of the installed game's.
// All of the game's campaign reads try romfs:/campaign/ first (campaign_file.c), so one place is enough. Takes effect with the next map.
#define PC_DIR TEST_DIR "/pc/campaign/"
static bool pc_files = true;
static FILE *open_pc(const char *path, const char *mode) {
	static const char root[] = "romfs:/campaign/";
	const size_t n = sizeof root - 1;
	char b[256];
	if (!pc_files || mode[0] != 'r' || strchr(mode, '+') || strncmp(path, root, n)) return NULL;
	if (snprintf(b, sizeof b, PC_DIR "%s", path + n) >= (int)sizeof b) return NULL;
	FILE *f = __real_fopen(b, mode);
	if (f) say("PC file %s", path + n);
	return f;
}
FILE *__wrap_fopen(const char *path, const char *mode) {
	FILE *f = open_pc(path, mode);
	char b[160];
	return f ? f : __real_fopen(redirect(path, b), mode);
}
int __wrap_rename(const char *from, const char *to) { char a[160], b[160]; return __real_rename(redirect(from, a), redirect(to, b)); }
int __wrap_remove(const char *path) { char b[160]; return __real_remove(redirect(path, b)); }

static void copy_missing(const char *name) { // the player's saves and settings, once; the originals are only read
	char from[160], to[160];
	snprintf(from, sizeof from, GAME_DIR "/%s", name); snprintf(to, sizeof to, TEST_DIR "/%s", name);
	FILE *f = __real_fopen(to, "rb");
	if (f) { fclose(f); return; }
	FILE *in = __real_fopen(from, "rb");
	if (!in) return;
	FILE *out = __real_fopen(to, "wb");
	char *chunk = malloc(32768);
	bool ok = out && chunk;
	for (size_t n; ok && (n = fread(chunk, 1, 32768, in)) > 0;) ok = fwrite(chunk, 1, n, out) == n;
	free(chunk); fclose(in);
	if (out && fclose(out)) ok = false;
	if (!ok) __real_remove(to);
}
static void copy_saves(void) {
	char name[32];
	for (int slot = 0; slot < 32; slot++) for (int bank = 'a'; bank <= 'b'; bank++) { snprintf(name, sizeof name, "save%02d%c.dat", slot, bank); copy_missing(name); }
	for (int i = 0; i < 4; i++) { snprintf(name, sizeof name, "mode%d.dat", i); copy_missing(name); }
	copy_missing("completed.dat"); copy_missing("racea.dat"); copy_missing("raceb.dat"); copy_missing("settings.bin"); copy_missing("settings-v2.bin");
}

// ---------------------------------------------------------------- timing
static void add(Sum *s, double v) { s->sum += v; if (v > s->worst) s->worst = v; }
static void measure(void) { // once per loop pass that drew a frame
	const double ms = 1000. / SYSCLOCK_ARM11;
	const u64 now = svcGetSystemTick();
	const RoomDrawTiming d = room_draw_timing();
	const double frame = t.last ? (now - t.last) * ms : 0, wait = d.wait * ms, gpu = C3D_GetDrawingTime();
	t.last = now;
	const u64 total_reads = pose_bank_cache_stats().reads;
	const unsigned reads = total_reads >= t.last_reads ? (unsigned)(total_reads - t.last_reads) : 0;
	t.last_reads = total_reads;
	if (!frame) return;
	hwtMetric("gpu_ms", gpu); hwtMetric("cpu_ms", frame - wait); hwtMetric("skin_ms", d.skin * ms);
	hwtMetric("effects_ms", d.effects * ms); hwtMetric("commands_ms", d.commands * ms); hwtMetric("wait_ms", wait);
	t.frames++; t.over17 += frame > 17.5; t.over34 += frame > 34.; t.over51 += frame > 51.; t.gpu_late += gpu > 16.6; t.cpu_late += frame - wait > 16.6;
	if (reads) { t.read_frames++; t.reads += reads; add(&t.read, d.skin * ms); } else add(&t.still, d.skin * ms);
	if (frame > 34. && t.slow_logged < 12) {
		t.slow_logged++;
		say("SLOW %.1f gpu=%.1f wait=%.1f skin=%.1f effects=%.1f commands=%.1f rest=%.1f reads=%u room=%u", frame, gpu, wait, d.skin * ms, d.effects * ms, d.commands * ms,
		    frame - wait - (d.skin + d.effects + d.commands) * ms, reads, playing() ? campaign_room_id() : 0);
	}
	add(&t.ms, frame); add(&t.gpu, gpu); add(&t.busy, frame - wait); add(&t.skin, d.skin * ms); add(&t.effects, d.effects * ms); add(&t.commands, d.commands * ms);
}
static void mark(void) {
	t.gpu_late = t.cpu_late = t.frames = t.over17 = t.over34 = t.over51 = t.read_frames = t.reads = t.slow_logged = 0;
	t.ms = t.gpu = t.busy = t.skin = t.effects = t.commands = t.read = t.still = (Sum){0};
}
static void report(const char *label) {
	const double n = t.frames ? t.frames : 1;
	say("REPORT %s stage=%s room=%u frames=%u fps=%.1f ms=%.2f/%.1f over17=%u over34=%u over51=%u gpu=%.2f/%.1f cpu=%.2f/%.1f", label, t.now,
	    playing() ? campaign_room_id() : 0, t.frames, t.ms.sum ? 1000. * n / t.ms.sum : 0, t.ms.sum / n, t.ms.worst, t.over17, t.over34, t.over51,
	    t.gpu.sum / n, t.gpu.worst, t.busy.sum / n, t.busy.worst);
	say("REPORT %s skin=%.2f/%.1f effects=%.2f/%.1f commands=%.2f/%.1f linear_kb=%lu vram_kb=%lu gpu_late=%u cpu_late=%u", label, t.skin.sum / n, t.skin.worst,
	    t.effects.sum / n, t.effects.worst, t.commands.sum / n, t.commands.worst, (unsigned long)(linearSpaceFree() >> 10), (unsigned long)(vramSpaceFree() >> 10), t.gpu_late, t.cpu_late);
}
static void report_reads(const char *label) {
	const unsigned still = t.frames - t.read_frames;
	say("REPORT %s sd_reads=%u in %u frames, skin with reads=%.2f/%.1f without=%.2f/%.1f", label, t.reads, t.read_frames,
	    t.read.sum / (t.read_frames ? t.read_frames : 1), t.read.worst, t.still.sum / (still ? still : 1), t.still.worst);
}
static void where(void) {
	if (!playing()) { hwtLog("WHERE no map"); return; }
	const EntityState *p = director.state;
	unsigned near = 0, hostile = 0;
	for (unsigned i = 1; i < director.count; i++) if ((director.def[i].flags & 4) && director.state[i].enabled && !director.state[i].dead) { near += director.state[i].room == p->room; hostile += director.state[i].hostile; }
	say("WHERE stage=%s room=%u %s pos=%.2f %.2f %.2f yaw=%.4f gyro=%u hp=%.0f controls=%d characters_here=%u hostile=%u", t.now, p->room, campaign_room_name(),
	    p->position.x, p->position.y, p->position.z, p->yaw, ui_settings.gyro, p->hp, director.controls, near, hostile);
}

// "crowd <n>": stand beside a character in the room with the n-th most living characters (0: the fullest)
static void crowd(int n) {
	unsigned count[256] = {0}, first[256];
	if (!playing()) return;
	for (unsigned i = 1; i < director.count; i++) {
		const EntityState *e = director.state + i;
		if (!(director.def[i].flags & 4) || !e->enabled || e->dead || e->room >= 256) continue;
		if (!count[e->room]++) first[e->room] = i;
	}
	for (;; n--) {
		unsigned best = 256;
		for (unsigned i = 0; i < 256; i++) if (count[i] && (best == 256 || count[i] > count[best])) best = i;
		if (best == 256) { hwtLog("CROWD none"); return; }
		if (n > 0) { count[best] = 0; continue; }
		const EntityState *e = director.state + first[best];
		EntityState *p = director.state;
		p->room = e->room; p->position = e->position; p->position.x -= 1.2f * sinf(e->yaw); p->position.z -= 1.2f * cosf(e->yaw); p->yaw = e->yaw;
		say("CROWD room=%u characters=%u beside=%s", best, count[best], director_text(director.def[first[best]].model));
		return;
	}
}

// "fight <n>": bring up to n armed characters to Max, in an arc in front of him, and make them attack.
// They get plenty of health, so that the fight lasts through a measurement.
static void fight(int n) {
	if (!playing()) return;
	const EntityState *p = director.state;
	int brought = 0;
	for (unsigned i = 1; i < director.count && brought < n; i++) {
		EntityState *e = director.state + i;
		const char *gun = director_text(e->weapon);
		if (!(director.def[i].flags & 4) || !e->enabled || e->dead || !gun || !gun[0] || !strcmp(gun, "none")) continue;
		const float a = p->yaw + .35f * (brought - (n - 1) * .5f), far = 2.6f + .5f * (brought & 1);
		e->room = p->room; e->position = p->position;
		e->position.x += far * sinf(a); e->position.z += far * cosf(a); e->yaw = a + 3.14159f;
		e->activated = e->hostile = true; e->target = DIRECTOR_NONE; e->aim = 0; e->hp = 1000;
		say("FIGHT %s with %s", director_text(director.def[i].model), gun);
		brought++;
	}
	say("FIGHT brought=%d", brought);
}

#include "../../source/native/campaign_combat.h"
// Towards the farthest wall, so that nothing stands in the way.
static float open_way(const EntityState *p, float *yaw) {
	float open = 0;
	for (int k = 0; k < 32; k++) {
		const Point from = {p->position.x, p->position.y + 1.18f, p->position.z}, to = {sinf(k * .19635f), 0, cosf(k * .19635f)};
		Hit wall; int prop; float free = 60;
		if (campaign_ray_projectile(p->room, from, to, 60, false, &wall, &prop)) free = hypotf(wall.point.x - from.x, wall.point.z - from.z);
		const Point low = {from.x, p->position.y + .35f, from.z}; // and past the furniture
		if (campaign_ray_wall(p->room, low, to, 60, &wall, &prop)) free = fminf(free, wall.distance);
		if (free > open) { open = free; *yaw = k * .19635f; }
	}
	return open;
}
// "throw <gun round>": shoot the next living enemy in front of Max. "corpse": how far that body has travelled since.
static struct { unsigned id; Point from; } thrown;
static void throw_body(const char *round) {
	if (!playing()) return;
	const EntityState *p = director.state;
	for (unsigned i = 1; i < director.count; i++) {
		EntityState *e = director.state + i;
		const char *gun = director_text(e->weapon);
		if (!(director.def[i].flags & 4) || !e->enabled || e->dead || !gun || !gun[0] || !strcmp(gun, "none")) continue;
		float yaw = p->yaw;
		const float open = open_way(p, &yaw);
		t.yaw = yaw; t.turn = true;
		const Point way = {sinf(yaw), 0, cosf(yaw)};
		e->room = p->room; e->position = p->position; e->position.x += 2 * way.x; e->position.z += 2 * way.z; e->yaw = yaw + 1.2f;
		e->invulnerable = e->immortal = false;
		Camera cam = {.eye = p->position, .forward = way, .right = {way.z, 0, -way.x}, .up = {0, 1, 0}};
		cam.eye.y += 1.3f;
		Point muzzle = {cam.eye.x + .3f * way.x, cam.eye.y, cam.eye.z + .3f * way.z};
		static Effects fx;
		const float slow = director.speed;
		for (int n = 0; n < 100 && !e->dead; n++) { e->hp = 1; combat_hitscan(0, p->room, &cam, cam.eye, muzzle, 1, 50, 100, round, &fx); }
		director.speed = slow;
		thrown.id = i; thrown.from = e->position;
		say("THROW %s with %s: dead=%d death=%u, wall at %.1f m", director_text(director.def[i].model), round, e->dead, director_death(e), open);
		return;
	}
	say("THROW nobody left");
}
static void corpse(void) {
	const EntityState *e = playing() && thrown.id ? director.state + thrown.id : NULL;
	if (e) say("CORPSE %.2f m away, height %+.2f, room %u", hypotf(e->position.x - thrown.from.x, e->position.z - thrown.from.z), e->position.y - thrown.from.y, e->room);
}

// "duel <gun round> <metres>": put a living enemy of this level in front of Max and fire 500 rounds at the chest.
static void duel(const char *round, float far) {
	static Effects fx;
	if (!playing()) return;
	const EntityState *p = director.state;
	for (unsigned i = 1; i < director.count; i++) {
		EntityState *e = director.state + i;
		if (!(director.def[i].flags & 4) || !e->enabled || e->dead || e->room != p->room) continue;
		const EntityState was = *e;
		float yaw = 0;
		const float open = open_way(p, &yaw); // nothing but the spread decides
		const float s = sinf(yaw), c = cosf(yaw);
		Camera cam = {.eye = p->position, .forward = {s, 0, c}, .right = {c, 0, -s}, .up = {0, 1, 0}};
		cam.eye.y += 1.18f;
		Point muzzle = cam.eye; muzzle.x += .5f * s; muzzle.z += .5f * c;
		e->position = p->position; e->position.x += far * s; e->position.z += far * c; e->pass_projectiles = false;
		unsigned hits = 0, head = 0, legs = 0; float taken = 0;
		const float scale = game_tuning()->enemy_health;
		static bool passed[4096];
		for (unsigned k = 1; k < director.count && k < 4096; k++) if (k != i) { passed[k] = director.state[k].pass_projectiles; director.state[k].pass_projectiles = true; }
		combat_slow_rounds(false); // rounds that fly are counted by nobody here; the game sets this every frame
		for (unsigned k = 0; k < 500; k++) {
			e->hp = 1000; combat_hitscan(0, p->room, &cam, cam.eye, muzzle, 1, 5, 100, round, &fx);
			const float d = (1000 - e->hp) * scale;
			if (d > .1f) { hits++; taken += d; head += d > 20; legs += d < 4; }
		}
		*e = was;
		for (unsigned k = 1; k < director.count && k < 4096; k++) if (k != i) director.state[k].pass_projectiles = passed[k];
		say("DUEL %s %.0f m: %u of 500 hit, head %u, legs %u, damage per round %.2f, tier %ld enemy health x%.2f, wall at %.1f m, speed %.2f", round, far, hits, head, legs, taken / 500, (long)game_run.tier, scale, open, director.speed);
		return;
	}
	say("DUEL nobody here");
}

// "give <weapon>", then "range <metres>": an enemy of this level that far from Max, who looks a little past it. Fire with
// the game's own button; "tally" says how many of Max's rounds took health from that enemy.
static DirectorAction act;
static struct { unsigned foe, rounds, hits, crouched; float damage, off; } tally;
static void give(const char *weapon) {
	const char *const gun[] = {weapon, "1"}, *const rounds[] = {weapon, "150"};
	if (playing() && act) { act(0, "c_pickupweapon", gun, 2); act(0, "c_pickupammo", rounds, 2); }
}
static void range(float far) {
	if (!playing()) return;
	const EntityState *p = director.state;
	memset(&tally, 0, sizeof tally);
	float open = 0, yaw = 0;
	for (int k = 0; k < 32; k++) {
		const Point from = {p->position.x, p->position.y + 1.18f, p->position.z}, to = {sinf(k * .19635f), 0, cosf(k * .19635f)};
		Hit wall; int prop; float free = 60;
		if (campaign_ray_projectile(p->room, from, to, 60, true, &wall, &prop)) free = hypotf(wall.point.x - from.x, wall.point.z - from.z);
		if (free > open) { open = free; yaw = k * .19635f; }
	}
	for (unsigned i = 1; i < director.count; i++) {
		EntityState *e = director.state + i;
		if (!(director.def[i].flags & 4) || !e->enabled || e->dead || e->room != p->room) continue;
		if (tally.foe) { e->pass_projectiles = true; continue; }
		tally.foe = i;
		e->position = p->position; e->position.x += far * sinf(yaw); e->position.z += far * cosf(yaw); e->yaw = yaw + 3.14159f;
		e->pass_projectiles = false; e->activated = e->hostile = true; e->target = DIRECTOR_NONE; e->aim = 0; e->hp = 1000;
	}
	t.yaw = yaw + .08f; t.turn = true;
	say("RANGE %.0f m, wall at %.1f m, foe %u %s with %s", far, open, tally.foe, director_text(director.def[tally.foe].model), director_text(director.state[tally.foe].weapon));
}
void __real_combat_hitscan(unsigned owner, unsigned room, const Camera *camera, Point shoulder, Point muzzle, unsigned pellets, float damage, float range, const char *round, Effects *effects);
void __wrap_combat_hitscan(unsigned owner, unsigned room, const Camera *camera, Point shoulder, Point muzzle, unsigned pellets, float damage, float range, const char *round, Effects *effects) {
	EntityState *e = !owner && tally.foe ? director.state + tally.foe : NULL;
	const float before = e ? e->hp : 0;
	__real_combat_hitscan(owner, room, camera, shoulder, muzzle, pellets, damage, range, round, effects);
	if (!e) return;
	const bool low = campaign_actor_crouched(tally.foe);
	const Point to = {e->position.x - camera->eye.x, e->position.y + (low ? .8f : 1.18f) - camera->eye.y, e->position.z - camera->eye.z};
	const float n = sqrtf(to.x * to.x + to.y * to.y + to.z * to.z), d = (to.x * camera->forward.x + to.y * camera->forward.y + to.z * camera->forward.z) / n;
	const float off = n * sqrtf(fmaxf(0, 1 - d * d));
	tally.rounds++; tally.hits += e->hp < before; tally.damage += (before - e->hp) * game_tuning()->enemy_health; tally.off += off; tally.crouched += low;
	if (tally.rounds <= 24) say("ROUND %u %s off=%.2f m at %.1f m%s", tally.rounds, e->hp < before ? "hit" : "miss", off, n, low ? " crouched" : "");
}
static void tell(void) {
	say("TALLY rounds=%u hits=%u damage=%.1f aim off by %.2f m on average, crouched %u, foe health %.0f, speed %.2f", tally.rounds, tally.hits, tally.damage, tally.off / (tally.rounds ? tally.rounds : 1), tally.crouched, tally.foe ? director.state[tally.foe].hp : 0, director.speed);
}

// "audio": what is heard. "goto <object>": put Max where an object of the level is.
unsigned hwtest_playing(unsigned slot, char *out, size_t n);
static void audio(void) {
	char s[160]; unsigned n = 0;
	for (unsigned i = 0; i < 8; i++) if (hwtest_playing(i, s, sizeof s)) { say("AUDIO %s", s); n++; }
	say("AUDIO voices=%u narration=%s", n, ndspChnIsPlaying(3) ? "playing" : "silent");
}
static void go_to(const char *name) {
	const unsigned id = playing() ? director_find(name) : DIRECTOR_NONE;
	if (id >= director.count) { say("hwtest: goto %s: no such object", name); return; }
	t.room = director.state[id].room; t.to = director.state[id].position; t.move = true;
	say("hwtest: going to %s, room %d", name, t.room);
}

#include "../../source/native/world_depth.h"
// "depth": how the picture stands before and behind the screen, in pixels of parallax. "shot <camera>": look through it.
#include "../../source/native/stereo_comfort.h"
const StereoDepth *room_stereo_depth(float *nearest, float *farthest, float *face);
static void depth(void) {
	float n, f, h; const StereoDepth *s = room_stereo_depth(&n, &f, &h);
	if (!s) { say("DEPTH play or not known"); return; }
	const StereoDepth old = {1, STEREO_SCREEN};
	say("DEPTH face=%.2f at %.1f camera=%s near=%.2f far=%.1f before=%.1f/%.1f now=%.1f/%.1f eyes=%.2f screen=%.2f", h, h > 0 ? stereo_pixels(*s, h) : 0, director.camera < director.count ? director_text(director.def[director.camera].name) : "-",
	    n, f, stereo_pixels(old, n), stereo_pixels(old, f), stereo_pixels(*s, n), stereo_pixels(*s, f), s->eyes, 1 / s->screen);
}
static void look(const char *name) {
	const unsigned id = playing() ? director_find(name) : DIRECTOR_NONE;
	if (id >= director.count) { say("hwtest: look %s: no such object", name); return; }
	director.camera = id; director.controls = false;
}

typedef struct { const void *indices; int first, count; } Drawn;
static Drawn drawn[2][2000], shown[2][2000]; static unsigned drawn_count[2], shown_count[2]; // being recorded, and on the GPU before that
static void drawn_add(const void *indices, int first, int count);
static int resend_from, resend_to;
// "eyes <frames>": compare the finished pictures of both eyes, every frame, and log what only one of them shows.
// The two worst pictures of a run go to eyes<n>-<side>.raw in the test folder (240 by 400, RGBA8, in tiles).
static struct { C3D_RenderTarget *side[2]; unsigned seen; int left; unsigned worst, dumps, frame, odd; bool flash; unsigned flashes; } eyes;
static void eyes_dump(void) {
	for (int s = 0; s < 2; s++) { char f[96]; snprintf(f, sizeof f, TEST_DIR "/eyes%u-%d.raw", eyes.dumps, s); FILE *o = __real_fopen(f, "wb");
		void *m = malloc(240 * 400 * 4); // the file service cannot read video memory
		if (o && m) { memcpy(m, eyes.side[s]->frameBuf.colorBuf, 240 * 400 * 4); fwrite(m, 4, 240 * 400, o); }
		free(m); if (o) fclose(o); }
	eyes.dumps++;
}
static void eyes_check(void) { // the GPU is idle
	enum { W = 30, H = 50 };
	static short mean[2][H][W][3]; static bool close[2][H + 2][W + 2]; // close: within a metre, where the eyes may well differ
	if (eyes.left <= 0 || !eyes.side[0] || !eyes.side[1] || eyes.seen < 2) return;
	eyes.left--; eyes.frame++;
	for (int s = 0; s < 2; s++) {
		const u32 *px = eyes.side[s]->frameBuf.colorBuf;
		const u32 *dz = eyes.side[s]->frameBuf.depthBuf;
		GSPGPU_InvalidateDataCache(px, 240 * 400 * 4); GSPGPU_InvalidateDataCache(dz, 240 * 400 * 4);
		memset(close[s], 0, sizeof close[s]);
		for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
			int c[3] = {0};
			for (int i = 0; i < 64; i += 9) if (fog_distance((dz[(y * W + x) * 64 + i] & 0xffffff) / 16777215.f, world_depth.near_clip, world_depth.far_clip, world_depth.linear_fog != NULL) < 1.f)
				for (int j = 0; j < 9; j++) close[s][y + j / 3][x + j % 3] = true;
			for (int i = 0; i < 64; i += 4) { const u32 v = px[(y * W + x) * 64 + i]; c[0] += v >> 24; c[1] += v >> 16 & 255; c[2] += v >> 8 & 255; }
			for (int i = 0; i < 3; i++) mean[s][y][x][i] = (short)(c[i] / 16);
		}
	}
	if (eyes.flash) { // "flash <frames>": parts that were lit in the last frame and are black now
		static short last[2][H][W];
		for (int s = 0; s < 2; s++) {
			unsigned black = 0, bright = 0; int fx0 = 99, fx1 = -1, fy0 = 99, fy1 = -1;
			for (int y = 0; y < H; y++) for (int x = 4; x < W - 4; x++) {
				const int v = mean[s][y][x][0] + mean[s][y][x][1] + mean[s][y][x][2];
				if (eyes.frame > 1 && v < 9 && last[s][y][x] > 36) { black++; if (x < fx0) fx0 = x; if (x > fx1) fx1 = x; if (y < fy0) fy0 = y; if (y > fy1) fy1 = y; }
				if (eyes.frame > 1 && v > 36 && last[s][y][x] < 9) bright++;
				last[s][y][x] = (short)v;
			}
			if (black >= 4) { eyes.flashes++; if (eyes.flashes < 40) say("FLASH frame=%u eye=%d black=%u back=%u column %d-%d row %d-%d room=%d", eyes.frame, s, black, bright, fy0, fy1, 29 - fx1, 29 - fx0, (int)campaign_room_id()); if (eyes.dumps < 8) eyes_dump(); }
		}
		if (!eyes.left) say("FLASH done %u in %u frames", eyes.flashes, eyes.frame);
		return;
	}
	unsigned odd = 0; int x0 = 99, x1 = -1, y0 = 99, y1 = -1;
	for (int y = 1; y < H - 1; y++) for (int x = 0; x < W; x++) {
		int best = 999;
		if (close[0][y + 1][x + 1] || close[1][y + 1][x + 1]) continue;
		for (int d = -1; d <= 1; d++) { int e = 0; for (int i = 0; i < 3; i++) e += abs(mean[1][y][x][i] - mean[0][y + d][x][i]); if (e < best) best = e; }
		if (best > 30) { odd++; if (x < x0) x0 = x; if (x > x1) x1 = x; if (y < y0) y0 = y; if (y > y1) y1 = y; }
	}
	static unsigned odd_logged; if (eyes.frame == 1) odd_logged = 0;
	if (odd >= 25) eyes.odd++;
	if (odd >= 25 && odd_logged++ < 1) say("EYES odd frame=%u tiles=%u column %d-%d row %d-%d lists %u/%u", eyes.frame, odd, y0, y1, 29 - x1, 29 - x0, shown_count[0], shown_count[1]);
	if (odd > eyes.worst + 3) {
		eyes.worst = odd;
		const EntityState *p = playing() ? director.state : NULL;
		say("EYES frame=%u tiles=%u column %d-%d row %d-%d pos=%.2f %.2f %.2f yaw=%.2f", eyes.frame, odd, y0, y1, 29 - x1, 29 - x0, p ? p->position.x : 0, p ? p->position.y : 0, p ? p->position.z : 0, p ? p->yaw : 0);
		if (odd >= 10 && eyes.dumps < 8) {
			for (int s = 0; s < 2; s++) { char f[96]; snprintf(f, sizeof f, TEST_DIR "/eyes%u-%d.raw", eyes.dumps, s); FILE *o = __real_fopen(f, "wb"); 
				void *m = malloc(240 * 400 * 4); // the file service cannot read video memory
				if (o && m) { memcpy(m, eyes.side[s]->frameBuf.colorBuf, 240 * 400 * 4); fwrite(m, 4, 240 * 400, o); }
				free(m); if (o) fclose(o); }
			eyes.dumps++;
			for (int s = 0; s < 2; s++) for (unsigned i = 0; i < shown_count[s]; i++) {
				bool both = false;
				for (unsigned j = 0; j < shown_count[!s] && !both; j++) both = !memcmp(&shown[s][i], &shown[!s][j], sizeof(Drawn));
				if (!both) say("ONLY %s #%u of %u: %s %p first=%d count=%d", s ? "right" : "left", i, shown_count[s], shown[s][i].indices ? "elements" : "arrays", shown[s][i].indices, shown[s][i].first, shown[s][i].count);
			}
		}
	}
	if (!eyes.left && resend_from == 9 && resend_to == 9) for (unsigned i = 0; i < shown_count[1]; i++) say("LIST %u %s %x first=%d count=%d", i, shown[1][i].indices ? "elements" : "arrays", (unsigned)shown[1][i].indices, shown[1][i].first, shown[1][i].count);
	if (!eyes.left) say("EYES done resend %d-%d odd=%u of %u worst=%u dumps=%u", resend_from, resend_to, eyes.odd, eyes.frame, eyes.worst, eyes.dumps);
}

// ---------------------------------------------------------------- script
static void begin(const char *stage, int slot) {
	snprintf(t.stage, sizeof t.stage, "%s", stage);
	t.slot = slot; t.pending = true; t.started = false; t.step = WAIT_STAGE; t.left = WAIT_FRAMES;
}
static void command(const char *line) { // sets t.step when it takes time
	char a[64] = "", key[32] = ""; int f = 0, x = 0, y = 0; float u, v, w;
	t.keys = 0; t.has_pad = t.has_stick = false;
	if (sscanf(line, "touch %d %d %d", &f, &x, &y) == 3) { t.touch.px = (u16)x; t.touch.py = (u16)y; t.keys = KEY_TOUCH; }
	else if (sscanf(line, "cpad %d %d %d %63s", &f, &x, &y, a) >= 3) { t.pad.dx = (s16)x; t.pad.dy = (s16)y; t.has_pad = true; if (a[0]) t.keys = hwtKeys(a); }
	else if (sscanf(line, "cstick %d %d %d %63s", &f, &x, &y, a) >= 3) { t.stick.dx = (s16)x; t.stick.dy = (s16)y; t.has_stick = true; if (a[0]) t.keys = hwtKeys(a); }
	else if (sscanf(line, "stage %63s", a) == 1) { begin(a, -1); return; }
	else if (sscanf(line, "load %d", &x) == 1) { begin("(save)", x); return; }
	else if (!strncmp(line, "waitctl", 7)) { t.left = WAIT_FRAMES; sscanf(line, "waitctl %d", &t.left); t.step = WAIT_CONTROLS; return; }
	else if (sscanf(line, "god %d", &x) == 1) { t.god = x; t.hp = playing() ? director.state[0].hp : 0; return; }
	else if (sscanf(line, "place %f %f %f", &u, &v, &w) == 3) { t.to = (Point){u, v, w}; t.move = true; return; }
	else if (sscanf(line, "yaw %f", &u) == 1) { t.yaw = u; t.turn = true; return; }
	else if (sscanf(line, "seed %d", &x) == 1) { srand((unsigned)x); return; }
	else if (sscanf(line, "slider %d", &x) == 1) { t.slider = x < 0 ? -1.f : x / 100.f; return; }
	else if (sscanf(line, "pc %d", &x) == 1) { pc_files = x; say("hwtest: PC files %s", x ? "on" : "off"); return; }
	else if (sscanf(line, "arrive %63s %31s", a, key) == 2) {
		const unsigned id = playing() ? director_find(a) : DIRECTOR_NONE;
		if (id < director.count) director_event(id, EV_ARRIVE, key);
		say("hwtest: arrive %s %s%s", a, key, id < director.count ? "" : ": no such object");
		return;
	}
	else if (sscanf(line, "movies %d", &x) == 1) { t.movies = x; return; }
	else if (sscanf(line, "comics %d", &x) == 1) { t.comics = x; return; }
	else if (!strcmp(line, "mark")) { mark(); return; }
	else if (sscanf(line, "report %63s", a) == 1) { report(a); report_reads(a); return; }
	else if (sscanf(line, "crowd %d", &x) == 1) { crowd(x); return; }
	else if (sscanf(line, "fight %d", &x) == 1) { fight(x); return; }
	else if (sscanf(line, "duel %31s %f", key, &u) == 2) { duel(key, u); return; }
	else if (sscanf(line, "give %31s", key) == 1) { give(key); return; }
	else if (sscanf(line, "throw %31s", key) == 1) { throw_body(key); return; }
	else if (!strcmp(line, "corpse")) { corpse(); return; }
	else if (sscanf(line, "range %f", &u) == 1) { range(u); return; }
	else if (!strcmp(line, "tally")) { tell(); return; }
	else if (sscanf(line, "exp %d", &x) == 1) {
		// 512: wait for the GPU before skinning, as if some vertices had one page only
		extern unsigned single_vertex_pages;
		if ((x ^ (int)experiment) & 512) single_vertex_pages += x & 512 ? 1 : -1;
		experiment = (unsigned)x; return;
	}
	else if (!strcmp(line, "depth")) { depth(); return; }
	else if (sscanf(line, "resend %d %d", &x, &y) == 2) { resend_from = x; resend_to = y; return; }
	else if (sscanf(line, "flash %d", &x) == 1) { eyes.flash = true; eyes.flashes = 0; eyes.left = x; eyes.frame = 0; eyes.dumps = 0; return; }
	else if (sscanf(line, "eyes %d", &x) == 1) { eyes.flash = false; eyes.odd = 0; eyes.left = x; eyes.worst = 0; eyes.frame = 0; return; }
	else if (sscanf(line, "look %63s", a) == 1) { look(a); return; }
	else if (!strcmp(line, "audio")) { audio(); return; }
	else if (sscanf(line, "goto %63s", a) == 1) { go_to(a); return; }
	else if (sscanf(line, "kill %63s", a) == 1) {
		unsigned id = director_find(a);
		if (id && id < director.count) director_hit(id, 99999); else say("kill: %s not found", a);
		return;
	}
	else if (!strcmp(line, "where")) { where(); return; }
	else if (sscanf(line, "%d %63s", &f, a) == 2) t.keys = hwtKeys(a);
	else { say("hwtest: script line not understood: %s", line); return; }
	t.step = f > 0 ? HOLD : IDLE_STEP; t.left = f;
}
static void script(void) { // once per input scan
	if (hwtAborted()) { t.step = IDLE_STEP; t.keys = 0; t.has_pad = t.has_stick = false; }
	if (t.step == WAIT_STAGE && t.started && playing()) { t.step = IDLE_STEP; say("hwtest: in %s", t.now); }
	if (t.step == WAIT_CONTROLS && playing() && director.controls) t.step = IDLE_STEP;
	if (t.step != IDLE_STEP && t.left-- <= 0) {
		if (t.step != HOLD) say("hwtest: gave up waiting (%s)", t.step == WAIT_STAGE ? "stage" : "controls");
		t.step = IDLE_STEP;
	}
	char line[HWT_LINE];
	while (t.step == IDLE_STEP && hwtLine(line, sizeof line)) { command(line); if (t.step == HOLD) t.left--; }
	if (t.step != HOLD) { t.keys = 0; t.has_pad = t.has_stick = false; }
	t.down = t.keys & ~t.before; t.before = t.keys;
	hwtBusy(t.step != IDLE_STEP);
}

// ---------------------------------------------------------------- the frame loop and its input
bool __real_aptMainLoop(void);
bool __wrap_aptMainLoop(void) {
	if (!t.linked) { t.linked = true; hwtStart(); }
	if (t.drew) { t.drew = false; measure(); }
	ui_settings.gyro = 0; // always off in a test build: a console lying around drifts, and scripts must repeat
	hwtFrameDone();
	if (!hwtFrame()) return false;
	if (t.god && playing() && !director.state[0].dead) { if (director.state[0].hp > t.hp) t.hp = director.state[0].hp; director.state[0].hp = t.hp; }
	if (playing() && t.turn) { director.state[0].yaw = t.yaw; t.turn = false; }
	if (playing() && t.move) { director.state[0].position = t.to; if (t.room >= 0) director.state[0].room = (u16)t.room; t.room = -1; t.move = false; }
	if (!__real_aptMainLoop()) return false;
	return !(t.pending && (t.in_menu || t.in_campaign)); // unwinds to the title menu, which starts the asked stage
}
void __real_hidScanInput(void);
u32 __real_hidKeysDown(void);
u32 __real_hidKeysHeld(void);
void __real_hidTouchRead(touchPosition *p);
void __real_hidCircleRead(circlePosition *p);
void __real_irrstCstickRead(circlePosition *p);
void __wrap_hidScanInput(void) { __real_hidScanInput(); script(); }
u32 __wrap_hidKeysDown(void) { return __real_hidKeysDown() | t.down; }
u32 __wrap_hidKeysHeld(void) { return __real_hidKeysHeld() | t.keys; }
void __wrap_hidTouchRead(touchPosition *p) { if (t.keys & KEY_TOUCH) *p = t.touch; else __real_hidTouchRead(p); }
void __wrap_hidCircleRead(circlePosition *p) { if (t.has_pad) *p = t.pad; else __real_hidCircleRead(p); }
void __wrap_irrstCstickRead(circlePosition *p) { if (t.has_stick) *p = t.stick; else __real_irrstCstickRead(p); }

bool __real_C3D_FrameBegin(u8 flags);
void __real_C3D_FrameEnd(u8 flags);
bool __wrap_C3D_FrameBegin(u8 flags) { const bool ok = __real_C3D_FrameBegin(flags); if (ok) { eyes_check(); eyes.seen = 0; hwtShotPoint(); } return ok; }
void __wrap_C3D_FrameEnd(u8 flags) { __real_C3D_FrameEnd(flags); t.drew = true; }
void __real_gspWaitForEvent(GSPGPU_Event id, bool next);
void __wrap_gspWaitForEvent(GSPGPU_Event id, bool next) { // the menus draw without citro3d and wait here each pass
	__real_gspWaitForEvent(id, next);
	if (t.in_menu) hwtShotPoint();
}

// ---------------------------------------------------------------- "exp <bits>": what the GPU's time goes into (pictures get worse)
// 1 no blending between mip levels, 2 textures from the third mip level on, 4 only the lower quarter of the screen is filled,
// 4096 no particles, 1024 the picture shrunk to 8x8 pixels, 2048 one triangle per batch,
// 64 only 8x8 pixels are filled, 128 no DrawArrays at all, 256 log one frame's vertex count,
// 8 no mip bias, 32 blending between mip levels in 3D too, as before, 16 every batch with a small texture (nearly no texture reads)
static unsigned experiment;
void __real_C3D_TexBind(int unit, C3D_Tex *tex);
void __wrap_C3D_TexBind(int unit, C3D_Tex *tex) {
	static struct { C3D_Tex *tex; C3D_Tex copy; } slot[256];
	static unsigned next;
	if ((experiment & 63) && tex) {
		C3D_Tex *c = &slot[next++ % 256].copy; // citro3d keeps the pointer until the draw call
		*c = *tex;
		if (experiment & 1) C3D_TexSetFilterMipmap(c, GPU_NEAREST);
		if (experiment & 32) C3D_TexSetFilterMipmap(c, GPU_LINEAR);
		if (experiment & 2) c->minLevel = c->maxLevel < 3 ? c->maxLevel : 3;
		if (experiment & 8) c->lodBias = 0;
		if (experiment & 16) c->minLevel = c->maxLevel;
		tex = c;
	}
	__real_C3D_TexBind(unit, tex);
}
// 32768 all smoke and fire however slow, 16384 no blended surfaces of any kind
void __real_alpha_submit(int style, const C3D_Mtx *transform, unsigned view, C3D_BufInfo *buffer, unsigned first, unsigned count, C3D_Tex *texture, C3D_Tex *light, u32 color);
void __wrap_alpha_submit(int style, const C3D_Mtx *transform, unsigned view, C3D_BufInfo *buffer, unsigned first, unsigned count, C3D_Tex *texture, C3D_Tex *light, u32 color) {
	if (!(experiment & 16384)) __real_alpha_submit(style, transform, view, buffer, first, count, texture, light, color);
}
void __real_particles_gpu_time(bool stereo, float ms);
void __wrap_particles_gpu_time(bool stereo, float ms) { __real_particles_gpu_time(stereo && !(experiment & 32768), ms); }
void __real_particles_queue(const C3D_Mtx *view);
void __wrap_particles_queue(const C3D_Mtx *view) { if (!(experiment & 4096)) __real_particles_queue(view); }
void __real_C3D_DrawArrays(GPU_Primitive_t primitive, int first, int size);
void __wrap_C3D_DrawArrays(GPU_Primitive_t primitive, int first, int size) {
	static unsigned vertices, batches; static u32 frame;
	if (frame != C3D_FrameCounter(0)) { if (experiment & 256) { say("DRAWN vertices=%u batches=%u", vertices, batches); experiment &= ~256u; } vertices = batches = 0; frame = C3D_FrameCounter(0); }
	vertices += size; batches++; drawn_add(NULL, first, size);
	if (experiment & 2048 && size > 3) size = 3;
	if (!(experiment & 128)) __real_C3D_DrawArrays(primitive, first, size);
}
static const void *drawn_on; static int resend_from = 1, resend_to; // "resend <from> <to>": before which draws of an eye
void __real_C3D_SetFrameBuf(C3D_FrameBuf *fb);
void __wrap_C3D_SetFrameBuf(C3D_FrameBuf *fb) { drawn_on = fb->colorBuf; __real_C3D_SetFrameBuf(fb); }
void __real_C3D_DrawElements(GPU_Primitive_t primitive, int count, int type, const void *indices);
void __wrap_C3D_DrawElements(GPU_Primitive_t primitive, int count, int type, const void *indices) {
	drawn_add(indices, 0, count);
	if (experiment & 2048 && count > 3) count = 3;
	if (!(experiment & 128)) __real_C3D_DrawElements(primitive, count, type, indices);
}
void __real_C3D_SetViewport(u32 x, u32 y, u32 w, u32 h);
void __wrap_C3D_SetViewport(u32 x, u32 y, u32 w, u32 h) { if (experiment & 1024) w = h = 8; __real_C3D_SetViewport(x, y, w, h); }
// Which eye: the render target now bound. The first draw of an eye is the clearing triangle.
static void drawn_add(const void *indices, int first, int count) {
	static int side;
	const int now = eyes.side[1] && drawn_on == eyes.side[1]->frameBuf.colorBuf;
	if (now != side) { if (!now) { memcpy(shown, drawn, sizeof shown); memcpy(shown_count, drawn_count, sizeof shown_count); } side = now; drawn_count[side] = 0; }
	if ((int)drawn_count[side] >= resend_from && (int)drawn_count[side] <= resend_to) C3D_GetFrameBuf(); // sends the target again, which also flushes the GPU's picture cache
	if (drawn_count[side] < 2000) drawn[side][drawn_count[side]++] = (Drawn){indices, first, count};
}
bool __real_C3D_FrameDrawOn(C3D_RenderTarget *target);
bool __wrap_C3D_FrameDrawOn(C3D_RenderTarget *target) {
	const bool ok = __real_C3D_FrameDrawOn(target);
	if (eyes.seen < 2) eyes.side[eyes.seen++] = target;
	if (experiment & 4) C3D_SetScissor(GPU_SCISSOR_NORMAL, 0, 0, target->frameBuf.width, 100);
	if (experiment & 1024) C3D_SetViewport(0, 0, 8, 8);
	if (experiment & 64) C3D_SetScissor(GPU_SCISSOR_NORMAL, 0, 0, 8, 8);
	return ok;
}

// ---------------------------------------------------------------- starting a map
UiChoice __real_ui_menu(bool paused, bool can_save);
UiChoice __wrap_ui_menu(bool paused, bool can_save) {
	UiChoice c = UI_TITLE;
	if (!t.pending) { t.in_menu = true; c = __real_ui_menu(paused, can_save); t.in_menu = false; }
	if (t.pending && !t.in_campaign) { if (t.slot >= 0) { ui_save_slot = (unsigned)t.slot; return UI_LOAD; } return UI_CAMPAIGN; }
	return c;
}
// Which data to use when the game has both: "p" or "x" in version.txt of the test folder, anything else asks as the game does.
int __real_ui_version(int selected);
int __wrap_ui_version(int selected) {
	FILE *f = __real_fopen(TEST_DIR "/version.txt", "rb");
	const int c = f ? fgetc(f) : 'p';
	if (f) fclose(f);
	if (c == 'p' || c == 'x') return c == 'x';
	t.in_menu = true; const int choice = __real_ui_version(selected); t.in_menu = false;
	return choice;
}
bool __real_campaign_play(const char *stage, int slot, UiChoice *next, FILE *journal);
bool __wrap_campaign_play(const char *stage, int slot, UiChoice *next, FILE *journal) {
	if (t.pending) { if (t.slot < 0) stage = t.stage; t.pending = false; t.started = true; }
	t.in_campaign = true;
	const bool ok = __real_campaign_play(stage, slot, next, journal);
	t.in_campaign = false;
	if (t.pending) *next = UI_TITLE; // a loop that ended early may have chosen "exit"
	return ok;
}
bool __real_director_open(const char *stage, DirectorAction action, FILE *journal);
bool __wrap_director_open(const char *stage, DirectorAction action, FILE *journal) { act = action;
	snprintf(t.now, sizeof t.now, "%s", stage);
	ui_settings.gyro = 0; // before the map prepares the sensor
	say("hwtest: opening %s", stage);
	return __real_director_open(stage, action, journal);
}
bool __real_movie_play(const char *name);
bool __wrap_movie_play(const char *name) { return t.movies ? __real_movie_play(name) : true; }
bool __real_comic_campaign(const char *const *names, unsigned count, FILE *journal);
bool __wrap_comic_campaign(const char *const *names, unsigned count, FILE *journal) { return t.comics ? __real_comic_campaign(names, count, journal) : true; }

extern u32 __ctru_heap_size, __ctru_linear_heap_size;
static void before_exit(void) { ndspExit(); }
int __real_main(void);
int __wrap_main(void) {
	static const HwtConfig config = {"maxpayne", fields, NULL, before_exit, 0, 60000, 180000};
	hwtInit(&config);
	say("hwtest: heap %lu MB, linear heap %lu MB", (unsigned long)(__ctru_heap_size >> 20), (unsigned long)(__ctru_linear_heap_size >> 20));
	copy_saves();
	mkdir(TEST_DIR "/pc", 0777); mkdir(TEST_DIR "/xbox", 0777); // saves of the two versions
	const int r = __real_main();
	hwtLeaving();
	hwtExit();
	return r;
}
