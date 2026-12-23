/* BBS MUSIC FILES */
#include <stdlib.h>
#include <ctype.h>
#include <string.h>
#include "OpenDoor.h"	/* *MUST* be included breo xpdev stuff due to BOOL
			 * redefine. */

#include "genwrap.h"
#include "music.h"
#include "audio.h"
#include "xpbeep.h"

static float		Notes    [8][12];

static void
PLAY_NOTE(float freq, float Duration, int type, bool original_timing, bool graphics)
{
	if (original_timing) {
		double fraction = type == 1 ? 0.9 : type == 3 ? 0.25 : 1.0;
		unsigned length = (unsigned)(Duration * fraction * 1000);
		if (!graphics || !pit417_play_tone((unsigned)freq, length))
			xpbeep(freq, length);
		if (fraction < 1.0)
			SLEEP(Duration * (1.0 - fraction) * 1000);
		return;
	}
	xpbeep(freq, Duration * 1000);
	if (type == 1)
		SLEEP(1);
	else {
		if (type == 3)
			SLEEP(10);
	}
}

static int
GET_VAL(char note)
{
	int		val;

	switch (note) {
		case 'C':
			val = 0;
			break;
		case 'D':
			val = 2;
			break;
		case 'E':
			val = 4;
			break;
		case 'F':
			val = 5;
			break;
		case 'G':
			val = 7;
			break;
		case 'A':
			val = 9;
			break;
		case 'B':
			val = 11;
			break;
	}
	return (val);
}

static void
BUILD_NOTES(void)
{
	int		oct       , nt;

	Notes[0][0] = 16.25;
	Notes[0][1] = 17.32;
	Notes[0][2] = 18.35;
	Notes[0][3] = 19.45;
	Notes[0][4] = 20.60;
	Notes[0][5] = 21.83;
	Notes[0][6] = 23.13;
	Notes[0][7] = 24.50;
	Notes[0][8] = 25.96;
	Notes[0][9] = 27.50;
	Notes[0][10] = 29.14;
	Notes[0][11] = 30.87;
	for (oct = 1; oct < 8; oct++) {
		for (nt = 0; nt < 12; nt++) {
			Notes[oct][nt] = Notes[oct - 1][nt] * 2;
		}
	}
}

static void
LOC_PLAY(const char *data, bool original_timing, bool graphics)
{
	char		strng     [20];
	int		octave    , type, tempo, hold, note;
	int		length    , x, y;
	float		Duration, Speed;

	length = strlen(data);
	BUILD_NOTES();
	octave = 3;
	type = 1;
	tempo = 120;
	hold = 1;
	Speed = (float)tempo;
	Speed = Speed / 120.0;
	Duration = (float)hold;
	Duration = Speed / Duration;
	for (x = 0; x < length; x++) {
		switch (data[x]) {
			case 'M':
				if (data[x + 1] == 'L') {
					type = 2;
					x++;
				}
				else {
					if (data[x + 1] == 'S') {
						type = 3;
						x++;
					}
					else {
						type = 1;
						x++;
					}
				}
				break;
			case 'O':
				strng[0] = data[x + 1];
				strng[1] = 0;
				octave = atoi(strng);
				x++;
				break;
			case 'T':
				y = 0;
				x++;
				while (isdigit(data[x])) {
					strng[y] = data[x];
					y++;
					x++;
				}
				x--;
				strng[y] = 0;
				tempo = atoi(strng);
				break;
			default:
				if ((data[x] > 64) && (data[x] <= 71)) {	/* >= 'A' && <= 'G' */
					note = GET_VAL(data[x]);
					if (data[x + 1] == '#') {
						note++;
						x++;
					}
					else {
						if (data[x + 1] == '-') {
							note--;
							x++;
						}
					}
					y = 0;
					x++;
					while (isdigit(data[x])) {
						strng[y] = data[x];
						y++;
						x++;
					}
					x--;
					strng[y] = 0;
					hold = atoi(strng);
					Speed = (float)tempo;
					Speed = Speed / 60.0;
					Duration = (float)hold;
					Duration = Speed / Duration;
					PLAY_NOTE(Notes[octave + 2][note], Duration, type, original_timing, graphics);
				}
				break;
		}
	}
}

/* The original 4.17 sequences use foreground playback. */
static const char tracks[][sizeof "\033[MFO2C8C12C16C12MLD#16D16D16C16C16O1B16O2C8\016"] = {
	"\033[MFMLO0G3A3\016",		/* MUSIC_HEALER */
	"\033[MFO2F8A8O3C8O2A8F8C8F8\016",	/* MUSIC_CHECK */
	"\033[MFO2A32\016",		/* MUSIC_FIRE */
	"\033[MFO1C16\016",		/* MUSIC_HIT */
	"\033[MFO3C16\016",		/* MUSIC_MISS */
	"\033[MFO2G32O3D8O2G32O3D8\016",	/* MUSIC_FIGHT */
	"\033[MFO2C8C12C16C12MLD#16D16D16C16C16O1B16O2C8\016", /* MUSIC_DEATH */
	"\033[MFO0G32G#32G32G#32\016",	/* MUSIC_DOOM */
	"\033[MFO3A32B32O4C32O3A32F32\016",	/* MUSIC_WIN */
};

const char *
pit_song_sequence(unsigned track)
{
	return track < sizeof tracks / sizeof tracks[0] ? tracks[track] : NULL;
}

static void
play_song(unsigned track, bool local, bool original_timing, bool graphics)
{
	const char *song = pit_song_sequence(track);
	if (!song)
		return;

	char sequence[sizeof tracks[0]];
	memcpy(sequence, song, sizeof sequence);
	if (!original_timing)
		sequence[3] = 'B';
	if (local)
		LOC_PLAY(sequence, original_timing, graphics);
	else
		od_disp(sequence, strlen(sequence), FALSE);
}


void
pit_play_song(unsigned track, bool local, bool original_timing)
{
	play_song(track, local, original_timing, false);
}

void
pit_play_ega_song(unsigned track)
{
	play_song(track, true, true, true);
}
