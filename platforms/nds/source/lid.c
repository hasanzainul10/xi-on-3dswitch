#include <nds.h>

#include "lid.h"

void lid_init(void)
{
	disableSleep();
}

bool lid_watch(void)
{
	static bool dark;
	bool shut = keysHeld() & KEY_LID;

	if (shut != dark) {
		dark = shut;
		if (shut)
			powerOff(PM_BACKLIGHT_TOP | PM_BACKLIGHT_BOTTOM);
		else
			powerOn(PM_BACKLIGHT_TOP | PM_BACKLIGHT_BOTTOM);
	}
	return shut;
}

void lid_wait(void)
{
	while (lid_watch()) {
		cothread_yield_irq(IRQ_VBLANK);
		scanKeys();
	}
}
