// Dolby Digital and DTS. The core sends the player's bursts as its sound, once it is told that HDMI
// calls them "not PCM". Until then, and until HDMI is back at PCM, it is silent.

#include <stddef.h>

#include "nuon.h"
#include "../../audio.h"
#include "../../cfg.h"
#include "../../hardware.h"
#include "../../spi.h"
#include "../../user_io.h"
#include "../../video.h"

#define NUON_BITSTREAM_GET 0x70   // bit 0: bursts come, 1: the core may send them
#define NUON_BITSTREAM_SET 0x71   // bit 0: it may

void nuon_bitstream_poll()
{
	static unsigned long next = 0;
	static bool on = false;
	static uint8_t audio_96k = 0;

	if (!CheckTimer(next)) return;
	next = GetTimer(50);

	uint16_t state = spi_uio_cmd_cont(NUON_BITSTREAM_GET);
	DisableIO();

	if (on != (state & 1))
	{
		on = state & 1;
		if (on) audio_96k = cfg.hdmi_audio_96k;
		cfg.hdmi_audio_96k = on ? 0 : audio_96k;
		user_io_send_buttons(1);
		video_hdmi_bitstream(on);
		if (!on) send_volume();
	}

	// Muted, as the analog output would play the bursts as noise. HDMI gets them past the volume
	if (on) spi_uio_cmd8(UIO_AUDVOL, 0x10);

	if (on != !!(state & 2))
	{
		spi_uio_cmd_cont(NUON_BITSTREAM_SET);
		spi_w(on);
		DisableIO();
	}
}
