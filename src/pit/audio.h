#ifndef PIT417_AUDIO_H
#define PIT417_AUDIO_H

#include <stdbool.h>

/* Device numbers in the 4.17 node configuration. */
enum pit417_sound_device {
    PIT417_SOUND_OFF,
    PIT417_SOUND_PC_SPEAKER,
    PIT417_SOUND_BLASTER,
    PIT417_SOUND_BLASTER_PRO
};

/* Play a PITVOC.NDF entry to completion. Returns an error message on failure. */
const char *pit417_play_effect(unsigned id, enum pit417_sound_device device, unsigned address);

bool pit417_play_tone(unsigned frequency, unsigned milliseconds);

#endif
