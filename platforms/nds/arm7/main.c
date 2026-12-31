/* SPDX-License-Identifier: Zlib */
/*
 * The DS's second processor: sound, buttons, touch, card and Wi-Fi.
 *
 * This is BlocksDS's stock ARM7 program with Maxmod and DSWiFi, plus
 * wifi_keep_awake(). Only this processor can reach the Wi-Fi registers.
 *
 * Copyright (C) 2005 Michael Noland (joat)
 * Copyright (C) 2005 Jason Rogers (Dovoto)
 * Copyright (C) 2005-2015 Dave Murphy (WinterMute)
 * Copyright (C) 2023 Antonio Niño Díaz
 */
#include <dswifi7.h>
#include <maxmod7.h>
#include <nds.h>

#define W_US_COUNTCNT (*(vu16 *)0x048080E8)
#define W_POST_BEACON (*(vu16 *)0x04808134)

#define KEEP_AWAKE_FRAMES 600

static volatile bool g_exit;

static void on_power_button(void)
{
	g_exit = true;
}

/*
 * The Wi-Fi hardware counts W_POST_BEACON down once every 1024 us and
 * turns the radio off at zero. DSWiFi sets it to its top value only at the
 * start, so melonDS loses the network after 67 s. The clock bit is off
 * when DSWiFi is stopped or uses the DSi's own Wi-Fi chip.
 */
static void wifi_keep_awake(void)
{
	static int frames;

	if (++frames < KEEP_AWAKE_FRAMES)
		return;
	frames = 0;
	if ((REG_POWERCNT & POWER_WIFI) && (W_US_COUNTCNT & 1))
		W_POST_BEACON = 0xFFFF;
}

static void on_vblank(void)
{
	inputGetAndSend();
	wifi_keep_awake();
}

int main(void)
{
	const u16 quit = KEY_SELECT | KEY_START | KEY_L | KEY_R;

	enableSound();
	readUserSettings();
	ledBlink(LED_ALWAYS_ON);
	/* needs the calibration that readUserSettings() loads */
	touchInit();

	irqInit();
	fifoInit();
	installWifiFIFO();
	installSoundFIFO();
	installSystemFIFO();
	if (isDSiMode())
		installCameraFIFO();
	mmInstall(FIFO_MAXMOD);

	setPowerButtonCB(on_power_button);
	initClockIRQTimer(LIBNDS_DEFAULT_TIMER_RTC);

	irqSet(IRQ_VBLANK, on_vblank);
	irqEnable(IRQ_VBLANK);

	while (!g_exit) {
		if (!(REG_KEYINPUT & quit))
			g_exit = true;
		cothread_yield_irq(IRQ_VBLANK);
	}
	return 0;
}
