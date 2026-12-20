#include <strings.h>

#include "../../user_io.h"
#include "skinkmax.h"
#include "skinkmax_enet.h"
#include "skinkmax_share.h"

static void skinkmax_poll(void)
{
	skinkmax_enet_poll();
	skinkmax_share_poll();
}

char is_skinkmax(void)
{
	static int type = 0;
	if (!type && (user_io_get_core_name(0)[0] || user_io_get_core_name(1)[0]))
	{
		type = (!strcasecmp(user_io_get_core_name(0), "SkinkMax") ||
		        !strcasecmp(user_io_get_core_name(1), "SkinkMax")) ? 1 : 2;
		if (type == 1) core_poll = skinkmax_poll;
	}
	return type == 1;
}
