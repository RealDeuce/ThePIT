#ifndef _MUSIC_H_
#define _MUSIC_H_

#include <stdbool.h>

void PLAY_SONG(int num);
const char *pit_song_sequence(unsigned track);
void pit_play_ega_song(unsigned track);
void pit_play_song(unsigned track, bool local, bool original_timing);

enum {
	 MUSIC_HEALER
	,MUSIC_CHECK
	,MUSIC_FIRE
	,MUSIC_HIT
	,MUSIC_MISS
	,MUSIC_FIGHT
	,MUSIC_DEATH
	,MUSIC_DOOM
	,MUSIC_WIN
};

#endif
