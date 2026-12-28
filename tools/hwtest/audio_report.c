// The game's audio bank with a look inside: which clips the DSP plays right now ("audio" in a test script).
#include "audio_bank.c"
unsigned hwtest_playing(unsigned slot, char *out, size_t n) {
	if (slot >= VOICE_COUNT || !voices[slot].clip) return 0;
	const Voice *v = voices + slot;
	float mixes[12]; ndspChnGetMix(FIRST_CHANNEL + slot, mixes);
	snprintf(out, n, "%u:%s at=%.1fs level=%.2f/%.2f %s%s", slot, v->clip->key, v->offset / 44100.f, mixes[0], mixes[1],
	         ndspChnIsPlaying(FIRST_CHANNEL + slot) ? "playing" : "silent", ndspChnIsPaused(FIRST_CHANNEL + slot) ? " paused" : "");
	return 1;
}
