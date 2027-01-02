/*
Copyright 2005, 2006, 2007 Dennis van Weeren
Copyright 2008, 2009 Jakub Bednarski

This file is part of Minimig

Minimig is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 3 of the License, or
(at your option) any later version.

Minimig is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program.  If not, see <http://www.gnu.org/licenses/>.
*/

// 2009-11-14   - OSD labels changed
// 2009-12-15   - added display of directory name extensions
// 2010-01-09   - support for variable number of tracks
// 2016-06-01   - improvements to 8-bit menu

#include <stdlib.h>
#include <inttypes.h>
#include <ctype.h>
#include <fcntl.h>
#include <time.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <netdb.h>
#include <ifaddrs.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <stdbool.h>
#include <stdio.h>
#include <sched.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <pthread.h>
#include <libgen.h>
#include <bluetooth.h>
#include <hci.h>
#include <hci_lib.h>

#include "file_io.h"
#include "osd.h"
#include "hardware.h"
#include "menu.h"
#include "user_io.h"
#include "debug.h"
#include "fpga_io.h"
#include "cfg.h"
#include "input.h"
#include "battery.h"
#include "cheats.h"
#include "game_docs.h"
#include "video.h"
#include "audio.h"
#include "joymapping.h"
#include "recent.h"
#include "support.h"
#include "bootcore.h"
#include "ide.h"
#include "profiling.h"
#include "str_util.h"
#include "autofire.h"
#include "joymap_pad.h"
#include "folder_step.h"

static void progress_boxes(char *out, int boxes, int value, int max);

/*menu states*/
enum MENU
{
	MENU_NONE1,
	MENU_NONE2,
	MENU_INFO,

	MENU_SYSTEM1,
	MENU_SYSTEM2,
	MENU_COMMON1,
	MENU_COMMON2,
	MENU_MISC1,
	MENU_MISC2,
	MENU_INI_LIST1,
	MENU_INI_LIST2,

	MENU_SELECT_INI1,
	MENU_SELECT_INI2,

	MENU_FILE_SELECT1,
	MENU_FILE_SELECT2,
	MENU_CORE_FILE_SELECTED1,
	MENU_CORE_FILE_SELECTED2,
	MENU_CORE_FILE_CANCELED,
	MENU_RECENT1,
	MENU_RECENT2,
	MENU_RECENT3,
	MENU_RECENT4,
	MENU_ABOUT1,
	MENU_ABOUT2,
	MENU_RESET1,
	MENU_RESET2,
	MENU_UNLOCK1,
	MENU_UNLOCK2,
	MENU_UNLOCK3,

	MENU_PROHIB_BTPAIR1,
	MENU_JOYSYSMAP,
	MENU_JOYDIGMAP,
	MENU_JOYDIGMAP1,
	MENU_JOYDIGMAP2,
	MENU_JOYDIGMAP3,
	MENU_JOYDIGMAP4,
	MENU_JOYRESET,
	MENU_JOYRESET1,
	MENU_JOYRESET2,
	MENU_JOYSAVE,
	MENU_JOYSAVE1,
	MENU_JOYSAVE2,
	MENU_JOYSAVE3,
	MENU_JOYKEEP,
	MENU_JOYKEEP1,
	MENU_JOYKEEP2,
	MENU_JOYPICK,
	MENU_JOYPICK1,
	MENU_JOYPICK2,
	MENU_JOYPICK3,
	MENU_JOYPICK4,
	MENU_JOYKBDMAP,
	MENU_JOYKBDMAP1,
	MENU_KBDMAP,
	MENU_KBDMAP1,
	MENU_KBDMAP2,
	MENU_BTPAIR,
	MENU_BTPAIR2,
	MENU_LGCAL,
	MENU_LGCAL1,
	MENU_LGCAL2,
	MENU_PROHIB_BTPAIR2,

	MENU_SCRIPTS_PRE,
	MENU_SCRIPTS_PRE1,
	MENU_SCRIPTS,
	MENU_SCRIPTS1,
	MENU_SCRIPTS_FB,
	MENU_SCRIPTS_FB2,

	MENU_DOC_FILE_SELECTED,
	MENU_DOC_FILE_SELECTED_2,
	MENU_DOC_NO_FBTERM,
	MENU_DOC_NO_FBTERM2,

	MENU_CHEATS1,
	MENU_CHEATS2,

	MENU_UART1,
	MENU_UART2,
	MENU_UART3,
	MENU_UART4,
	MENU_MT32PI_CTRL1,
	MENU_MT32PI_CTRL2,
	MENU_BAUD1,
	MENU_BAUD2,

	MENU_SFONT_FILE_SELECTED,

	MENU_VIDEOPROC1,
	MENU_VIDEOPROC2,
	MENU_COEFF_FILE_SELECTED,
	MENU_GAMMA_FILE_SELECTED,
	MENU_SMASK_FILE_SELECTED,
	MENU_PRESET_FILE_SELECTED,

	MENU_AFILTER_FILE_SELECTED,

	// Generic
	MENU_GENERIC_MAIN1,
	MENU_GENERIC_MAIN2,
	MENU_GENERIC_MAIN3,
	MENU_GENERIC_FILE_SELECTED,
	MENU_GENERIC_IMAGE_SELECTED,
	MENU_D88_DISK1,
	MENU_D88_DISK2,
	MENU_CORES1,
	MENU_CORES2,
	MENU_SAVE_CHECK,
	MENU_SAVE_WAIT,

	// Arcade
	MENU_ARCADE_DIP1,
	MENU_ARCADE_DIP2,

	// Minimig
	MENU_MINIMIG_MAIN1,
	MENU_MINIMIG_MAIN2,
	MENU_MINIMIG_VIDEO1,
	MENU_MINIMIG_VIDEO2,
	MENU_MINIMIG_CHIPSET1,
	MENU_MINIMIG_CHIPSET2,
	MENU_MINIMIG_DISK1,
	MENU_MINIMIG_DISK2,
	MENU_MINIMIG_HDFFILE_SELECTED,
	MENU_MINIMIG_CD32FILE_SELECTED,
	MENU_MINIMIG_CDTVFILE_SELECTED,
	MENU_MINIMIG_CD32FILE_START,
	MENU_MINIMIG_CDTVFILE_START,
	MENU_MINIMIG_ADFFILE_SELECTED,
	MENU_MINIMIG_ROMFILE_SELECTED,
	MENU_MINIMIG_EXTROMFILE_SELECTED,
	MENU_MINIMIG_LOADCONFIG1,
	MENU_MINIMIG_LOADCONFIG2,
	MENU_MINIMIG_SAVECONFIG1,
	MENU_MINIMIG_SAVECONFIG2,
	MENU_MINIMIG_PRESET1,
	MENU_MINIMIG_PRESET2,

	// Atari ST
	MENU_ST_MAIN1,
	MENU_ST_MAIN2,
	MENU_ST_SYSTEM1,
	MENU_ST_SYSTEM2,
	MENU_ST_FDD_FILE_SELECTED,
	MENU_ST_HDD_FILE_SELECTED,
	MENU_ST_SYSTEM_FILE_SELECTED,
	MENU_ST_LOAD_CONFIG1,
	MENU_ST_LOAD_CONFIG2,
	MENU_ST_SAVE_CONFIG1,
	MENU_ST_SAVE_CONFIG2,

	// Archie
	MENU_ARCHIE_MAIN1,
	MENU_ARCHIE_MAIN2,
	MENU_ARCHIE_MAIN_FILE_SELECTED,

	// MT32-pi
	MENU_MT32PI_MAIN1,
	MENU_MT32PI_MAIN2,

	// MiSTer Floppy
	MENU_MISTERFLOPPY_MAIN1,
	MENU_MISTERFLOPPY_MAIN2,

	//Advanced Button Map
	MENU_ADVANCED_MAP_LIST1,
	MENU_ADVANCED_MAP_LIST2,
	MENU_ADVANCED_MAP_EDIT1,
	MENU_ADVANCED_MAP_EDIT2,
	MENU_ADVANCED_MAP_EDIT3,
	MENU_ADVANCED_MAP_EDIT4,
	MENU_ADVANCED_MAP_CAPTURE1,
	MENU_ADVANCED_MAP_KEYCAPTURE1,
	// Atari 8bit cartridge type selection
	MENU_ATARI8BIT_CART1,
	MENU_ATARI8BIT_CART2,
};

static uint32_t menustate = MENU_NONE1;

static uint8_t mt32pi_rom = 0;
static uint8_t mt32pi_soundfont = 0;
static uint8_t mt32pi_reversed_stereo = 0;

static uint32_t parentstate;
static uint32_t menusub = 0;
static uint32_t menusub_last = 0; //for when we allocate it dynamically and need to know last row
static uint64_t menumask = 0; // Used to determine which rows are selectable...
static uint32_t menu_timer = 0;
static uint32_t menu_save_timer = 0;
static uint32_t load_addr = 0;
static int32_t  bt_timer = 0;
static bool     bt_present = false;
static bool     bt_pairing = false;
static uint8_t joymap_confirm_armed = 0;
static uint8_t joymap_saved = 0;
static unsigned long joymap_status_timer = 0;
static uint32_t joymap_saved_controls = 0;
static unsigned long joymap_blink_timer = 0;
static uint8_t joymap_blink_on = 0;
static char joymap_pick_name[64];
static char joymap_pick_id[48];
static uint8_t joymap_pick_saved = 0;
static uint8_t joymap_saved_map = 0;

enum
{
	MENU_SYSTEM_SUB_STORAGE = 0,
	MENU_SYSTEM_SUB_KBDMAP,
	MENU_SYSTEM_SUB_JOYPAD_MAP,
	MENU_SYSTEM_SUB_MOUSE_MAP,
	MENU_SYSTEM_SUB_JOYPAD_RESET,
	MENU_SYSTEM_SUB_SCRIPTS,
	MENU_SYSTEM_SUB_HELP,
	MENU_SYSTEM_SUB_REBOOT,
	MENU_SYSTEM_SUB_EXIT
};

static bool osd_unlocked = 1;
static char osd_code_entry[32];
static uint32_t osd_lock_timer = 0;


extern const char *version;

const char *config_tos_wrprot[] = { "None", "A:", "B:", "A: and B:" };

const char *config_scanlines_msg[] = { "Off", "HQ2x", "CRT 25%" , "CRT 50%" , "CRT 75%" };
const char *config_blank_msg[] = { "Blank", "Blank+" };
const char *config_dither_msg[] = { "off", "SPT", "RND", "S+R" };
const char *config_autofire_msg[] = { "        AUTOFIRE OFF", "        AUTOFIRE FAST", "        AUTOFIRE MEDIUM", "        AUTOFIRE SLOW" };
const char *config_joystick_mode[] = { "Digital", "Analog", "CD32", "Analog" };
const char *config_button_turbo_msg[] = { "OFF", "FAST", "MEDIUM", "SLOW" };
const char *config_button_turbo_choice_msg[] = { "A only", "B only", "A & B" };
const char *joy_button_map[] = { "RIGHT", "LEFT", "DOWN", "UP", "A", "B", "X", "Y", "L", "R", "SELECT", "START", "KBD TOGGLE", "Menu" };
const char *joy_ana_map[] = { "DPAD test: Press RIGHT", "DPAD test: Press DOWN", "Stick 1: Analog RIGHT", "Stick 1: Analog DOWN", "Stick 2: Analog RIGHT", "Stick 2: Analog DOWN" };
const char *config_stereo_msg[] = { "0%", "25%", "50%", "100%" };
const char *config_dsnd_msg[] = { "Off", "Quiet", "Normal", "Loud" };
const char *config_cdspeed_msg[] = { "Original", "2x", "4x", "Max Speed" };
const char *config_uart_msg[] = { "      None", "       PPP", "   Console", "      MIDI", "     Modem", "UDP", "SNI"};
const char *config_midilink_mode[] = {"Local", "Local", "  USB", "  UDP", "-----", "-----", "  USB" };
const char *config_afilter_msg[] = { "Internal","Custom" };
const char *config_smask_msg[] = { "None", "1x", "2x", "1x Rotated", "2x Rotated" };
const char *config_scale[] = { "Normal", "V-Integer", "HV-Integer-", "HV-Integer+", "HV-Integer", "???", "???", "???" };

#define DPAD_NAMES 4
#define DPAD_BUTTON_NAMES 12  //DPAD_NAMES + 6 buttons + start/select
#define SYS_MAP_KEYBOARD_BUTTON_COUNT (SYS_MAP_POS_OSD - DPAD_NAMES + 1)
#define SYS_MAP_GAMEPAD_BUTTON_COUNT  (SYS_MAP_POS_OSD - DPAD_NAMES + 3)

#define script_line_length 1024
#define script_lines 50
static FILE *script_pipe;
static int script_file;
static char script_command[script_line_length];
static int script_line;
static char script_output[script_lines][script_line_length];
static char script_line_output[script_line_length];
static bool script_finished;

// one screen width
static const char* HELPTEXT_SPACER = "                                ";
static char helptext_custom[1024];

enum HelpText_Message
{
	HELPTEXT_NONE, HELPTEXT_CUSTOM, HELPTEXT_MAIN, HELPTEXT_HARDFILE, HELPTEXT_CHIPSET, HELPTEXT_MEMORY, HELPTEXT_EJECT, HELPTEXT_CLEAR
};

static const char *helptexts[] =
{
	0,
	helptext_custom,
	"                                Welcome to MiSTer! Use the cursor keys to navigate the menus. Use space bar or enter to select an item. Press Esc or F12 to exit the menus. Joystick emulation on the numeric keypad can be toggled with the numlock or scrlock key, while pressing Ctrl-Alt-0 (numeric keypad) toggles autofire mode.",
	"                                Minimig can emulate an A600/A1200 IDE harddisk interface. The emulation can make use of Minimig-style hardfiles (complete disk images) or UAE-style hardfiles (filesystem images with no partition table).",
	"                                Minimig's processor core can emulate a 68000 (cycle accuracy as A500/A600), a 68EC020 at A1200 speed, or a 68EC030 or 68030 with MMU at 40MHz or 50MHz, as fast as a real card, or Fast, all with transparent cache. The 68030 has no FPU, and needs a core that offers it.",
	"                                Minimig can make use of up to 2 megabytes of Chip RAM, up to 1.5 megabytes of Slow RAM (A500 Trapdoor RAM), and up to 384 megabytes of Fast RAM (8MB max for 68000 mode). To use the HRTmon feature you will need a file on the SD card named hrtmon.rom; for the Action Replay, AR5.ROM (the DeMoN v2 build).",
	"                                Backspace key (or B-hold + A on gamepad) to unmount",
	"                                Backspace key (or B-hold + A on gamepad) to clear stored option. You have to reload the core to be able to use default value.",
};

static const uint32_t helptext_timeouts[] =
{
	10000,
	10000,
	10000,
	10000,
	10000,
	10000,
	10000,
	10000
};

static const char *info_top = "\x80\x81\x81\x81\x81\x81\x81\x81\x81\x81\x81\x81\x81\x81\x81\x81\x81\x81\x81\x81\x81\x81\x81\x81\x81\x81\x81\x81\x82";
static const char *info_bottom = "\x85\x81\x81\x81\x81\x81\x81\x81\x81\x81\x81\x81\x81\x81\x81\x81\x81\x81\x81\x81\x81\x81\x81\x81\x81\x81\x81\x81\x84";

// file selection menu variables
static char fs_pFileExt[256] = "xxx";
static uint32_t fs_ExtLen = 0;
static uint32_t fs_Options;
static uint32_t fs_MenuSelect;
static uint32_t fs_MenuCancel;
static int fs_RecentIdx = -1;

static advancedButtonMap abm_edit_map = {};
static advancedButtonMap *abm_edit_ptr = NULL;
static int abm_dev_num = 0;

static char* GetExt(char *ext, int prefix_len)
{
	static char extlist[128];
	char *p = extlist;
	extlist[1] = 0;

	// each entry takes up to 4 characters and a terminator
	while (*ext && (p - extlist) <= (int)sizeof(extlist) - 5) {
		strcpy(p, ",");
		strncat(p, ext, 3);
		while (*(p + strlen(p) - 1) == ' ') *(p + strlen(p) - 1) = 0;
		if (prefix_len + strlen(extlist + 1) > 29) {
			if (p == extlist) p++;
			*p = 0;
			break;
		}
		if (strlen(ext) <= 3) break;
		ext += 3;
		p += strlen(p);
	}

	return extlist + 1;
}

static char SelectedDir[1024] = {};
static char SelectedLabel[1024] = {};

static char Selected_F[16][1024] = {};
static char Selected_S[16][1024] = {};
static char Selected_tmp[1024] = {};
static char Selected_CD32[1024] = {};
static char Selected_CDTV[1024] = {};

void StoreIdx_F(int idx, const char *path)
{
	strcpy(Selected_F[idx], path);
}

void StoreIdx_S(int idx, const char *path)
{
	strcpy(Selected_S[idx], path);
}

const char *GetIdx_S(int idx)
{
	return Selected_S[idx];
}

static char selPath[1024] = {};

static void ResolveExistingCorePath(char *path)
{
	while (path[0] && !FileExists(path) && !PathIsDir(path))
	{
		char *p = strrchr(path, '/');
		if (!p)
		{
			path[0] = 0;
			break;
		}
		*p = 0;
	}
}

static int changeDir(char *dir)
{
	char curdir[128];
	memset(curdir, 0, sizeof(curdir));
	if(!dir || !strcmp(dir, ".."))
	{
		if (!strlen(selPath))
		{
			return 0;
		}

		char *p = strrchr(selPath, '/');
		if (p)
		{
			*p = 0;
			strncpy(curdir, p + 1, sizeof(curdir) - 1);
		}
		else
		{
			strncpy(curdir, selPath, sizeof(curdir) - 1);
			selPath[0] = 0;
		}
	}
	else
	{
		if (strlen(selPath) + strlen(dir) > sizeof(selPath) - 100)
		{
			return 0;
		}

		if (strlen(selPath)) strcat(selPath, "/");
		strcat(selPath, dir);
	}

	ScanDirectory(selPath, SCANF_INIT, fs_pFileExt, fs_Options);
	if(curdir[0])
	{
		ScanDirectory(selPath, SCANF_SET_ITEM, curdir, fs_Options);
	}
	return 1;
}

static const char *home_dir = NULL;
static char filter[256] = {};
static unsigned long filter_typing_timer = 0;

// this function displays file selection menu
void SelectFile(const char* path, const char* pFileExt, int Options, unsigned char MenuSelect, unsigned char MenuCancel, int recent_idx)
{
	static char tmp[1024];
	printf("pFileExt = %s\n", pFileExt);
	filter_typing_timer = 0;
	filter[0] = 0;

	strncpy(selPath, path, sizeof(selPath) - 1);
	selPath[sizeof(selPath) - 1] = 0;

	if (Options & SCANO_CORES)
	{
		strcpy(selPath, get_rbf_dir());
		if (strlen(get_rbf_name()))
		{
			if(strlen(selPath)) strcat(selPath, "/");
			strcat(selPath, get_rbf_name());
		}
		ResolveExistingCorePath(selPath);
		pFileExt = "RBFMRAMGL";
		home_dir = NULL;
	}
	else if (Options & SCANO_TXT)
	{
		if(pFileExt == 0) pFileExt = "TXT";
		home_dir = NULL;
	}
	else
	{
		const char *home = is_menu() ? "Scripts" : user_io_get_core_path(
			(is_pce() && !strncasecmp(pFileExt, "CUE", 3)) ? PCECD_DIR :
			(is_neogeo() && !strncasecmp(pFileExt, "CUE", 3)) ? NEOCD_DIR :
			NULL, 1);
		home_dir = strrchr(home, '/');
		if (home_dir) home_dir++;
		else home_dir = home;

		if (Options & SCANO_SAVES)
		{
			snprintf(tmp, sizeof(tmp), "%s/%s", SAVE_DIR, CoreName2);
			home = tmp;
		}

		if (strncasecmp(home, selPath, strlen(home)) || !strcasecmp(home, selPath) || (!FileExists(selPath) && !PathIsDir(selPath)))
		{
			Options &= ~SCANO_NOENTER;
			strcpy(selPath, home);
		}
	}

	ScanDirectory(selPath, SCANF_INIT, pFileExt, Options);
	AdjustDirectory(selPath);

	strcpy(fs_pFileExt, pFileExt);
	fs_ExtLen = strlen(fs_pFileExt);
	fs_Options = Options & ~SCANO_NOENTER;
	fs_MenuSelect = MenuSelect;
	fs_MenuCancel = MenuCancel;
	fs_RecentIdx = recent_idx;

	menustate = MENU_FILE_SELECT1;
}

#define STD_EXIT       "            exit"
#define STD_BACK       "            back"
#define STD_SPACE_EXIT "        SPACE to exit"
#define STD_COMBO_EXIT "      Ctrl+ESC to exit"

// conversion table of Amiga keyboard scan codes to ASCII codes
static const uint8_t keycode_table[128] =
{
	0,'1','2','3','4','5','6','7','8','9','0',  0,  0,  0,  0,  0,
	'Q','W','E','R','T','Y','U','I','O','P',  0,  0,  0,  0,  0,  0,
	'A','S','D','F','G','H','J','K','L',  0,  0,  0,  0,  0,  0,  0,
	0,'Z','X','C','V','B','N','M',  0,  0,  0,  0,  0,  0,  0,  0,
	0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  1,  1,  1,  1,
	0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,
	0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  1,  1,  0,  0,
	0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0
};

static uint8_t GetASCIIKey(uint32_t keycode)
{
	if (keycode & UPSTROKE)
		return 0;

	return keycode_table[get_amiga_code(keycode & 0xFFFF) & 0x7F];
}

static bool ignore_osd_release = false;
static int select_ini = 0;
static int ini_keep_sub = 0;
static int ini_list[CFG_ALT_MAX + 1];
static int ini_list_num = 0;
static int ini_list_sel = 0;
static int ini_list_first = 0;

static const char *ini_display_name(int alt)
{
	if (!alt) return "Main";
	const char *name = cfg_get_short_name(alt);
	return (name[0] == '_') ? name + 1 : name;
}

static void ini_list_init()
{
	int act = altcfg();
	ini_list_num = 0;
	ini_list_sel = 0;
	for (int i = 0; i < cfg_get_count(); i++)
	{
		if (!cfg_get_name(i)[0]) continue;
		if (i == act) ini_list_sel = ini_list_num;
		ini_list[ini_list_num++] = i;
	}

	ini_list_first = ini_list_sel - OsdGetSize() + 1;
	if (ini_list_first < 0) ini_list_first = 0;
}

static void ini_list_move(int step)
{
	int size = OsdGetSize();
	ini_list_sel += step;
	if (ini_list_sel < 0) ini_list_sel = (step == -1) ? ini_list_num - 1 : 0;
	if (ini_list_sel >= ini_list_num) ini_list_sel = (step == 1) ? 0 : ini_list_num - 1;
	if (ini_list_sel < ini_list_first) ini_list_first = ini_list_sel;
	if (ini_list_sel > ini_list_first + size - 1) ini_list_first = ini_list_sel - size + 1;
}

static void ini_list_print()
{
	static char s[64];
	int size = OsdGetSize();
	for (int i = 0; i < size; i++)
	{
		int k = ini_list_first + i;
		char leftchar = 0;
		if (k < ini_list_num)
		{
			snprintf(s, 30, " %s", ini_display_name(ini_list[k]));
			if (!i && k) leftchar = 17;
			if (i == size - 1 && k < ini_list_num - 1) leftchar = 16;
		}
		else s[0] = 0;

		OsdWriteOffset(i, s, k == ini_list_sel, 0, 0, leftchar);
	}
}

void SelectINI()
{
	select_ini = 1;
}

void build_advanced_map_code_str(uint16_t *abm_codes, size_t abm_size, char *code_str, size_t code_size, int center_size = 0)
{
	char str[128] = {};
	if(abm_codes[0])
	{
		strncat(str, "[", code_size);
		for (unsigned int i = 0; i < abm_size/sizeof(uint16_t); i++)
		{
			char cs[64] = {};
			if (!abm_codes[i]) break;
			if (abm_codes[i] < 256) //keyboard
			{
				sprintfz(cs, "k%X", abm_codes[i]);
			} else {
				get_button_name_for_code((abm_codes[i] & 0x7FFF), abm_dev_num, cs, sizeof(cs));
			}
			strncat(cs, ",", sizeof(cs)-1);
			strncat(str, cs, code_size);
		}
		int code_len = strlen(str);
		if (str[code_len-1] == ',') str[code_len-1] = 0;
		strcat(str, "]");
	}
	if (center_size)
	{
		snprintf(code_str, code_size, "%*s%*s", (int)(center_size+strlen(str)/2), str, (int)(center_size+strlen(str)/2), " ");
	} else {
		snprintf(code_str, code_size, "%s", str);
	}
}


/* the Atari core handles OSD keys competely inside the core */
static uint32_t menu_key = 0;

void menu_key_set(unsigned int c)
{
	//printf("OSD enqueue: %x\n", c);
	menu_key = c;
}

// get key status
static int hold_cnt = 0;
static uint32_t menu_key_get(void)
{
	static uint32_t prev_key = 0;
	static unsigned long db_time = 0;
	if (prev_key != menu_key || !db_time)
	{
		prev_key = menu_key;
		db_time = GetTimer(20);
	}

	uint32_t c = 0;
	if (CheckTimer(db_time))
	{
		static uint32_t c2;
		static unsigned long repeat;
		uint32_t c1;

		c1 = menu_key;
		c = 0;
		if (c1 != c2)
		{
			c = c1;
			hold_cnt = 1;
		}
		c2 = c1;

		// generate repeat "key-pressed" events
		if ((c1 & UPSTROKE) || (!c1))
		{
			hold_cnt = 0;
			repeat = GetTimer(REPEATDELAY);
		}
		else if (CheckTimer(repeat))
		{
			repeat = GetTimer(REPEATRATE);
			if (GetASCIIKey(c1) || menustate == MENU_FILE_SELECT2 || ((menustate == MENU_COMMON2) && (menusub == 17)) || ((menustate == MENU_SYSTEM2) && (menusub == MENU_SYSTEM_SUB_REBOOT)))
			{
				c = c1;
				hold_cnt++;
			}
		}
	}

	// currently no key pressed
	if (!c && !select_ini)
	{
		static unsigned long longpress = 0, longpress_consumed = 0;
		static unsigned char last_but = 0;
		unsigned char but = user_io_menu_button();

		if (but && !last_but) longpress = GetTimer(3000);
		if (but && CheckTimer(longpress) && !longpress_consumed)
		{
			longpress_consumed = 1;
			if (menustate == MENU_SCRIPTS1) c = KEY_BACKSPACE;
			else if(menustate < MENU_PROHIB_BTPAIR1 || menustate > MENU_PROHIB_BTPAIR2) menustate = MENU_BTPAIR;
		}

		if (!but && last_but && !longpress_consumed) c = KEY_F12 | UPSTROKE;

		if (!but) longpress_consumed = 0;
		last_but = but;
	}

	if (!c)
	{
		static unsigned long longpress = 0, longpress_consumed = 0;
		static unsigned char last_but = 0;
		unsigned char but = user_io_user_button();

		if (user_io_osd_is_visible())
		{
			if (but && !last_but) longpress = GetTimer(1500);
			if (but && CheckTimer(longpress) && !longpress_consumed)
			{
				longpress_consumed = 1;
				if (is_menu())
				{
					if (menustate == MENU_SYSTEM2 || menustate == MENU_FILE_SELECT2)
					{
						set_menu_mouse_map(0);
						menustate = MENU_JOYSYSMAP;
					}
				}
				else if (get_map_vid() || get_map_pid())
				{
					menustate = MENU_JOYRESET;
					menusub = 0;
				}
			}

			if (!but && last_but && !longpress_consumed)
			{
				if (select_ini)
				{
					c = KEY_ESC | UPSTROKE;
				}
				else if (get_map_active())
				{
					send_map_cmd(KEY_ALTERASE);
				}
			}
		}

		if (!but) longpress_consumed = 0;
		last_but = but;
	}

	return(c);
}

static char* getNet(int spec)
{
	int netType = 0;
	struct ifaddrs *ifaddr, *ifa, *ifae = 0, *ifaw = 0;
	static char host[NI_MAXHOST];

	if (getifaddrs(&ifaddr) == -1)
	{
		printf("getifaddrs: error\n");
		return NULL;
	}

	for (ifa = ifaddr; ifa != NULL; ifa = ifa->ifa_next)
	{
		if (ifa->ifa_addr == NULL) continue;
		if (!memcmp(ifa->ifa_addr->sa_data, "\x00\x00\xa9\xfe", 4)) continue; // 169.254.x.x

		if ((strcmp(ifa->ifa_name, "eth0") == 0)     && (ifa->ifa_addr->sa_family == AF_INET)) ifae = ifa;
		if ((strncmp(ifa->ifa_name, "wlan", 4) == 0) && (ifa->ifa_addr->sa_family == AF_INET)) ifaw = ifa;
	}

	ifa = 0;
	netType = 0;
	if (ifae && (!spec || spec == 1))
	{
		ifa = ifae;
		netType = 1;
	}

	if (ifaw && (!spec || spec == 2))
	{
		ifa = ifaw;
		netType = 2;
	}

	if (spec && ifa)
	{
		strcpy(host, "IP: ");
		getnameinfo(ifa->ifa_addr, sizeof(struct sockaddr_in), host + strlen(host), NI_MAXHOST - strlen(host), NULL, 0, NI_NUMERICHOST);
	}

	freeifaddrs(ifaddr);
	return spec ? (ifa ? host : 0) : (char*)netType;
}

static long sysinfo_timer;
static void infowrite(int pos, const char* txt)
{
	char str[40];
	memset(str, 0x20, 29);
	int len = strlen(txt);
	if (len > 27) len = 27;
	if(len) strncpy(str + 1+ ((27-len)/2), txt, len);
	str[0] = 0x83;
	str[28] = 0x83;
	str[29] = 0;
	OsdWrite(pos, str, 0, 0);
}

static void printSysInfo()
{
	if (!sysinfo_timer || CheckTimer(sysinfo_timer))
	{
		sysinfo_timer = GetTimer(2000);
		struct battery_data_t bat;
		int hasbat = getBattery(0, &bat);
		int n = 2;
		static int flip = 0;

		char str[40];
		OsdWrite(n++, info_top, 0, 0);

		int j = 0;
		char *net;
		net = getNet(1);
		if (net)
		{
			sprintf(str, "\x1c %s", net);
			infowrite(n++, str);
			j++;
		}
		net = getNet(2);
		if (net)
		{
			sprintf(str, "\x1d %s", net);
			infowrite(n++, str);
			j++;
		}
		if (!j) infowrite(n++, "No network");
		if (j<2) infowrite(n++, "");

		flip = (flip + 1) & 3;
		if (hasbat && (flip & 2))
		{
			infowrite(n++, "");

			sprintf(str, "\x1F ");
			if (bat.capacity == -1) strcat(str, "n/a");
			else sprintf(str + strlen(str), "%d%%", bat.capacity);
			if (bat.current != -1) sprintf(str + strlen(str), " %dmAh", bat.current);
			if (bat.voltage != -1) sprintf(str + strlen(str), " %d.%dV", bat.voltage / 1000, (bat.voltage / 100) % 10);

			infowrite(n++, str);

			str[0] = 0;
			if (bat.load_current > 0)
			{
				sprintf(str + strlen(str), " \x12 %dmA", bat.load_current);
				if (bat.time != -1)
				{
					if (bat.time < 90) sprintf(str + strlen(str), ", ETA: %dm", bat.time);
					else sprintf(str + strlen(str), ", ETA: %dh%02dm", bat.time / 60, bat.time % 60);
				}
			}
			else if (bat.load_current < -1)
			{
				sprintf(str + strlen(str), " \x13 %dmA", -bat.load_current);
				if (bat.time != -1)
				{
					if (bat.time < 90) sprintf(str + strlen(str), ", ETA: %dm", bat.time);
					else sprintf(str + strlen(str), ", ETA: %dh%02dm", bat.time / 60, bat.time % 60);
				}
			}
			else
			{
				strcat(str, "Not charging");
			}
			infowrite(n++, str);
		}
		else
		{
			video_mode_adjust(true);
			infowrite(n++, "");
			video_core_description(str, 40);
			infowrite(n++, str);
			video_scaler_description(str, 40);
			infowrite(n++, str);
		}
		OsdWrite(n++, info_bottom, 0, 0);
	}
}

static int  firstmenu = 0;
static int  adjvisible;

static void MenuWrite(unsigned char n, const char *s = "", unsigned char invert = 0, unsigned char stipple = 0, int arrow = 0)
{
	int row = n - firstmenu;

	if (row < 0)
	{
		if (invert) adjvisible = row;
		return;
	}

	if (row >= OsdGetSize())
	{
		if (invert) adjvisible = row - OsdGetSize() + 1;
		return;
	}

	OsdSetArrow(arrow);
	OsdWriteOffset(row, s, invert, stipple, 0, (row == 0 && firstmenu) ? 17 : (row == (OsdGetSize()-1) && !arrow) ? 16 : 0, 0);
}

const char* get_rbf_name_bootcore(char *str)
{
	if (!strlen(cfg.bootcore)) return "";
	char *p = strrchr(str, '/');
	if (!p) return str;

	char *spl = strrchr(p + 1, '.');
	if (spl && (!strcmp(spl, ".rbf") || !strcmp(spl, ".mra") || !strcmp(spl, ".mgl")))
	{
		*spl = 0;
	}
	else
	{
		return NULL;
	}
	return p + 1;
}


static void vga_nag()
{
	if (video_fb_state() && !(cfg.fb_terminal == 2 && !cfg.vga_scaler && !cfg.direct_video))
	{
		EnableOsd_on(OSD_VGA);
		OsdSetSize(16);
		OsdSetTitle("Information");
		int n = 0;
		OsdWrite(n++);
		OsdWrite(n++);
		OsdWrite(n++, "  If you see this, then you");
		OsdWrite(n++, "  need to modify MiSTer.ini");
		OsdWrite(n++);
		OsdWrite(n++, " Either disable framebuffer:");
		OsdWrite(n++, "       fb_terminal=0");
		OsdWrite(n++);
		OsdWrite(n++, "   or size it for CRT/VGA:");
		OsdWrite(n++, "       fb_terminal=2");
		OsdWrite(n++);
		OsdWrite(n++, "   or enable scaler on VGA:");
		OsdWrite(n++, "       vga_scaler=1");
		for (; n < OsdGetSize(); n++) OsdWrite(n);
		OsdUpdate();
		OsdEnable(OSD_MSG);
		EnableOsd_on(OSD_HDMI);
	}

	OsdDisable();
	EnableOsd_on(OSD_ALL);
}

void process_addon(char *ext, uint8_t idx)
{
	static char name[1024];

	while (*ext && *ext != ',') ext++;
	if (*ext) ext++;
	if (!*ext) return;

	printf("addons: %s\n", ext);

	int i = 0;
	while (1)
	{
		char *fname = name;
		strcpy(name, selPath);
		char *p = strrchr(name, '.');
		if (!p) p = name + strlen(name);
		*p++ = '.';

		substrcpy(p, ext, i);
		if (!strlen(p)) return;
		if (*p == '!')
		{
			*p = 0;
			char *bs = strrchr(name, '/');
			if (!bs)
			{
				fname = p + 1;
			}
			else
			{
				strcpy(bs + 1, p + 1);
			}
		}

		printf("Trying: %s\n", fname);
		user_io_file_tx_a(fname, ((i+1) << 8) | idx);
		i++;
	}
}

static int get_arc(const char *str)
{
	int arc = 0;
	if (!strcmp(str, "[ARC1]")) arc = 1;
	else if(!strcmp(str, "[ARC2]")) arc = 2;
	else return 0;

	uint32_t x = 0, y = 0;
	if (sscanf(cfg.custom_aspect_ratio[arc - 1], "%u:%u", &x, &y) != 2 || x < 1 || x > 4095 || y < 1 || y > 4095) arc = -1;

	return arc;
}

static int get_ar_name(int ar, char *str)
{
	switch (ar)
	{
	case 0:
		strcat(str, "Original");
		break;

	case 1:
		strcat(str, "Full Screen");
		break;

	case 2:
		if (get_arc("[ARC1]") <= 0)
		{
			strcat(str, "Original");
			ar = 0;
		}
		else
		{
			strcat(str, cfg.custom_aspect_ratio[0]);
		}
		break;

	case 3:
		if (get_arc("[ARC2]") <= 0)
		{
			strcat(str, "Original");
			ar = 0;
		}
		else
		{
			strcat(str, cfg.custom_aspect_ratio[1]);
		}
		break;
	}

	return ar;
}

static int next_ar(int ar, int minus)
{
	if (minus)
	{
		ar = (ar - 1) & 3;
		while (1)
		{
			if (ar == 3 && get_arc("[ARC2]") > 0 && get_arc("[ARC1]") > 0) break;
			if (ar == 2 && get_arc("[ARC1]") > 0) break;
			if (ar < 2) break;
			ar--;
		}
	}
	else
	{
		ar = (ar + 1) & 3;
		if (ar == 3 && get_arc("[ARC2]") <= 0) ar = 0;
		if (ar == 2 && get_arc("[ARC1]") <= 0) ar = 0;
	}

	return ar;
}

static int joymap_first = 0;

static int gun_x = 0;
static int gun_y = 0;
static int gun_ok = 0;
static int gun_side = 0;
static int gun_idx = 0;
static int32_t gun_pos[4] = {};
static int page = 0;

static void menu_button_name(int button, char *buf, size_t bsize)
{
	switch(button)
	{
	        case 0:
	                strncpy(buf, "Right", bsize);
	                break;
	        case 1:
	                strncpy(buf, "Left", bsize);
	                break;
	        case 2:
	                strncpy(buf, "Down", bsize);
	                break;
	        case 3:
	                strncpy(buf, "Up", bsize);
	                break;
					case -1:
									strncpy(buf, "(None)", bsize);
									break;
	        default:
	                if ((button-4 < joy_bcount) && joy_bnames[button-4][0])
	                {
	                        strncpy(buf, joy_bnames[button-4], bsize);
	                } else {
	                        snprintf(buf, bsize, "%d", button-4);
	                }
	}
}


static void menu_parse_buttons()
{
	if (is_minimig())
	{
		joy_bcount = 7;
		strcpy(joy_bnames[0], "A(Red/Fire)");
		strcpy(joy_bnames[1], "B(Blue)");
		strcpy(joy_bnames[2], "C(Yellow)");
		strcpy(joy_bnames[3], "D(Green)");
		strcpy(joy_bnames[4], "RT");
		strcpy(joy_bnames[5], "LT");
		strcpy(joy_bnames[6], "Pause");
	}
	else
	{
		parse_buttons();
  }
}


void build_advanced_map_core_btn_str(advancedButtonMap *abm, char *dest_str, size_t dest_size)
{
	int first_btn = -1;
	int btn_count = 0;
	for(unsigned int i = 0; i < sizeof(abm->button_mask)*8; i++)
	{
		if (abm->button_mask & 1<<i)
		{
			btn_count++;
			if (first_btn == -1) first_btn = i;
		}
	}
	if (btn_count > 1) snprintf(dest_str, dest_size, "(%d)", btn_count);
	else menu_button_name(first_btn, dest_str, dest_size);
}


void build_advanced_map_summary(advancedButtonMap *abm, char *dest_str, size_t dest_size)
{
	char input_str[128] = {};
	char output_str[128] = {};
	build_advanced_map_code_str(abm->input_codes, sizeof(abm->input_codes), input_str, sizeof(input_str));
	if (abm->output_codes[0])
	{
		build_advanced_map_code_str(abm->output_codes, sizeof(abm->output_codes), output_str, sizeof(output_str));
	} else {
		build_advanced_map_core_btn_str(abm, output_str, sizeof(output_str));
	}
	snprintf(dest_str, dest_size, "%s->%s", input_str, output_str);
}

static void *close_pipe_async(void *arg)
{
	pclose((FILE *)arg);
	return NULL;
}

static bool mra_pending_target(const char *p)
{
	mgl_struct *mgl = mgl_get();
	if (mgl->done || !mgl->from_mra || p[0] != 'S') return false;

	int idx = 1;
	if (p[idx] == 'S') idx++;
	if (p[idx] == 'C') idx++;

	int num = (p[idx] >= '0' && p[idx] <= '9') ? p[idx] - '0' : 0;
	return num == mgl->item[mgl->current].index;
}

static int is_map_nav_hold_feedback(const char *feedback)
{
	return feedback && (!strcmp(feedback, "Skip/Unmap") || !strcmp(feedback, "Previous") || !strcmp(feedback, "Cancel") ||
		!strcmp(feedback, "Finish"));
}

static char joymap_rows[16][64];
static uint16_t joymap_rows_valid = 0;

static void joymap_write_row(unsigned char n, const char *s = "")
{
	if ((joymap_rows_valid & (1 << n)) && !strcmp(joymap_rows[n], s)) return;
	snprintf(joymap_rows[n], sizeof(joymap_rows[n]), "%s", s);
	joymap_rows_valid |= 1 << n;
	OsdWrite(n, s, 0, 0);
}

static char joymap_name[64];

static void joymap_scroll_name()
{
	if (strlen(joymap_name) > 29) ScrollText(0, joymap_name, 0, 0, 0, 0);
}

#define JOYMAP_PAD_ROW 4

static void joymap_draw_pad(uint32_t flash)
{
	joymap_pad_draw(JOYMAP_PAD_PSX, JOYMAP_PAD_ROW, flash);
	joymap_rows_valid &= ~(0xFF << JOYMAP_PAD_ROW);
}

static void joymap_system_return(int system_sub, int core_sub)
{
	menustate = is_menu() ? MENU_SYSTEM1 : MENU_COMMON1;
	menusub = is_menu() ? system_sub : core_sub;
}

// Folder as playlist: a core asks (UIO_GET_FILEREQ) for the next, previous,
// random or first file in the folder of a file it loaded into its playlist slot.
// Main loads it with the same index as the OSD file menu would and reports the
// position back (UIO_SET_FILEPOS). The list is a private ScanDirectory() copy
// with the extensions of the F line; the OSD file menu rescans on every open,
// so it stays usable.
struct folder_target
{
	char path[1024];
	char ext[13];
	int index;
	char opensave;
	int store_name;
	uint32_t load_addr;
};

// The folder scanned for the request in progress, so that reporting the position
// after the load does not scan it a second time.
static struct
{
	std::string path;
	std::string dir;
	std::string label;
	std::vector<std::string> list;
} folder_cache;

static int folder_list(const char *dir, const char *ext, std::vector<std::string> &list, std::vector<std::string> *labels = NULL)
{
	char path[1024];
	snprintf(path, sizeof(path), "%s", dir);
	if (!ScanDirectory(path, SCANF_INIT, ext, 0)) return 0;

	for (int i = 0; i < flist_nDirEntries(); i++)
	{
		direntext_t *d = flist_DirItem(i);
		if (d->de.d_type == DT_DIR) continue;
		list.push_back(d->de.d_name);
		if (labels) labels->push_back(d->altname);
	}
	return !list.empty();
}

// The F line of the core with the given (explicit) file index.
static int folder_fline(int index, folder_target *t)
{
	char s[256], e[256];
	for (int i = 2;; i++)
	{
		char *p = user_io_get_confstr(i);
		if (!p) return 0;

		while ((p[0] == 'H' || p[0] == 'D' || p[0] == 'h' || p[0] == 'd') && strlen(p) > 2) p += 2;
		if (p[0] == 'P' && p[2] != ',') p += 2;
		if (p[0] != 'F') continue;

		int k = 1;
		t->opensave = 0;
		t->store_name = 0;
		if (p[k] == 'S')
		{
			t->opensave = 1;
			k++;
		}

		if (p[k] == 'C')
		{
			t->store_name = 1;
			k++;
		}

		if (p[k] < '0' || p[k] > '9' || p[k] - '0' != index) continue;

		substrcpy(e, p, 1);
		while (strlen(e) % 3) strcat(e, " ");
		snprintf(t->ext, sizeof(t->ext), "%s", e);
		t->index = index;

		t->load_addr = 0;
		if (substrcpy(s, p, 3))
		{
			t->load_addr = strtoul(s, NULL, 16);
			if (t->load_addr < 0x20000000 || t->load_addr >= 0x40000000) t->load_addr = 0;
		}
		return 1;
	}
}

// Which file does the request lead to? Returns 0 if there is none.
static int folder_next_file(int code, folder_target *t)
{
	int index = folder_slot() ? folder_slot() : user_io_last_tx_index();
	const char *last = user_io_last_tx_name(index);
	if (!last[0] || !folder_fline(index, t)) return 0;

	char dir[1024];
	snprintf(dir, sizeof(dir), "%s", last);
	char *name = strrchr(dir, '/');
	if (!name) return 0;
	*name++ = 0;

	std::vector<std::string> list, labels;
	if (!folder_list(dir, t->ext, list, &labels)) return 0;

	int target = folder_step(list, folder_find(list, name), code, (unsigned)rand() ^ (unsigned)GetTimer(0));
	if (target < 0) return 0;

	snprintf(t->path, sizeof(t->path), "%s/%s", dir, list[target].c_str());
	folder_cache.path = t->path;
	folder_cache.dir = dir;
	folder_cache.label = labels[target];
	folder_cache.list = list;
	return 1;
}

// After every load into the core's playlist slot: tell the core where the file
// is in its folder. Nothing is sent if the file is not in the list.
static void folder_report(const char *file, const char *ext, int index)
{
	if (!folder_core_active() || (folder_slot() && folder_slot() != index)) return;

	std::vector<std::string> list;
	const char *name = strrchr(file, '/');
	if (!name) return;
	name++;

	if (folder_cache.path == file) list.swap(folder_cache.list);
	else
	{
		char dir[1024];
		snprintf(dir, sizeof(dir), "%s", file);
		*strrchr(dir, '/') = 0;
		if (!folder_list(dir, ext, list)) return;
	}
	folder_cache.path.clear();
	folder_cache.list.clear();

	int pos = folder_find(list, name);
	if (pos >= 0) user_io_send_filepos(pos + 1, (int)list.size());
}

void HandleUI(void)
{
	PROFILE_FUNCTION();

	if (bt_timer >= 0)
	{
		if (!bt_timer) bt_timer = (int32_t)GetTimer(6000);
		else if (CheckTimer((uint32_t)bt_timer))
		{
			bt_timer = -1;
			if (hci_get_route(0) < 0)
			{
				// Some BT dongles get stuck after boot.
				// Kicking of USB port usually make it work.
				printf("*** reset bt ***\n");
				system("/bin/bluetoothd hcireset &");
			}
		}
	}

	{
		static unsigned long bt_icon_timer = 0;
		if (!bt_pairing && (!bt_icon_timer || CheckTimer(bt_icon_timer)))
		{
			bt_present = (hci_get_route(0) >= 0);
			bt_icon_timer = GetTimer(3000);
			if (!bt_icon_timer) bt_icon_timer = 1;
		}
	}

	switch (user_io_core_type())
	{
	case CORE_TYPE_8BIT:
		break;

	default:
		// No UI in unknown cores.
		return;
	}

	const int map_invalidated = get_map_invalidated();
	if (map_invalidated == 1 || (map_invalidated && (menustate == MENU_JOYDIGMAP3 || menustate == MENU_JOYDIGMAP4 ||
		(menustate >= MENU_ADVANCED_MAP_LIST1 && menustate <= MENU_ADVANCED_MAP_KEYCAPTURE1))))
	{
		const int reset_picker = menustate >= MENU_JOYPICK && menustate <= MENU_JOYPICK4;
		joymap_system_return(reset_picker ? MENU_SYSTEM_SUB_JOYPAD_RESET : MENU_SYSTEM_SUB_JOYPAD_MAP,
			reset_picker ? 5 : 2);
		return;
	}

	static char opensave;
	static char ioctl_index;
	char *p;
	static char s[256];
	unsigned char m = 0, up, down, select, menu, back, right, left, plus, minus, recent, finish, hold_finish;
	char enable;
	static int reboot_req = 0;
	static uint32_t helptext_timer;
	static int helptext_idx = 0;
	static int helptext_idx_old = 0;
	static char helpstate = 0;
	static int cr = 0;
	static uint32_t cheatsub = 0;
	static uint8_t card_cid[32];
	static uint32_t hdmask = 0;
	static pid_t ttypid = 0;
	static int ttystatus = 0;
	static int has_fb_terminal = 0;
	static unsigned long flash_timer = 0;
	static int flash_state = 0;
	static uint32_t dip_submenu;
	static uint32_t manual_submenu;
	static int need_reset = 0;
	static int flat = 0;
	static int menusub_parent = 0;
	static char title[32] = {};
	static uint32_t saved_menustate = 0;
	static char addon[1024];
	static int d88_image, d88_page, d88_back, d88_n;
	static int store_name;
	static int folder_loading = 0;
	static int vfilter_type;
	static int old_volume = 0;
	static uint32_t lock_pass_timeout = 0;
	static uint32_t menu_timeout = 0;

	static char	cp_MenuCancel;

	uint32_t c = 0;

	mgl_struct *mgl = mgl_get();

	/*
	static int old_state = -1;
	static int old_current = -1;
	static int old_done = -1;
	static uint32_t old_menustate = -1;

	if ((old_state != mgl->state) || (old_current != mgl->current) || (old_done != mgl->done) || (old_menustate != menustate))
	{
		printf("*** MGL menustate=%d, count=%d current=%d state=%d action=%d done=%d\n", menustate, mgl->count, mgl->current, mgl->state, mgl->item[mgl->current].action, mgl->done);
		old_state = mgl->state;
		old_current = mgl->current;
		old_done = mgl->done;
		old_menustate = menustate;
	}
	*/

	if (!mgl->done)
	{
		switch (mgl->state)
		{
		case 0:
			if (CheckTimer(mgl->timer))
			{
				if (mgl->item[mgl->current].action == MGL_ACTION_INFO) mgl->state = 8;
				else if (mgl->item[mgl->current].action != MGL_ACTION_LOAD) mgl->state = 4;
				// The Atari ST uses its own menu and never reaches
				// MENU_GENERIC_MAIN, so there is no OSD entry for states 1/2 to
				// select. Its items are applied directly in state 6 instead.
				else mgl->state = is_st() ? 6 : 1;
			}
			break;

		case 6:
			{
				mgl_item_struct *item = &mgl->item[mgl->current];
				char path[2048];

				if (item->path[0] == '/') snprintf(path, sizeof(path), "%s", item->path);
				else snprintf(path, sizeof(path), "%s/%s", HomeDir(), item->path);

				printf("MGL: Atari ST load type=%c index=%d path=%s\n", item->type, item->index, path);

				// Loading a TOS image shows a progress message, which calls
				// HandleUI() again. State 7 keeps that nested call from
				// starting the same item a second time.
				mgl->state = 7;
				if (!tos_mgl_load(item->type, item->index, path))
				{
					printf("MGL: Atari ST has no slot for type=%c index=%d\n", item->type, item->index);
				}
				mgl->state = 3;
			}
			break;

		case 7:
			break;

		case 3:
			mgl->state = 0;
			mgl->current++;
			if (mgl->current < mgl->count) mgl->timer = GetTimer(mgl->item[mgl->current].delay * 1000);
			else mgl->done = 1;
			break;

		case 4:
			user_io_set_kbd_reset(1);
			user_io_send_buttons(1);
			mgl->timer = GetTimer(mgl->item[mgl->current].hold ? (mgl->item[mgl->current].hold * 1000) : 100);
			mgl->state = 5;
			break;

		case 5:
			if (CheckTimer(mgl->timer))
			{
				user_io_set_kbd_reset(0);
				user_io_send_buttons(1);
				mgl->state = 3;
			}
			break;

		case 8:
			Info(mgl->item[mgl->current].path, 5000);
			mgl->state = 3;
			break;
		}
	}
	else
	{
		// get user control codes
		c = menu_key_get();
	}
	int map_hold_action = poll_map_hold_action();
	if (map_hold_action) c = 0;

	// decode and set events
	menu = false;
	back = false;
	select = false;
	finish = false;
	hold_finish = false;
	up = false;
	down = false;
	left = false;
	right = false;
	plus = false;
	minus = false;
	recent = false;

	switch (map_hold_action)
	{
	case 1:
		send_map_cmd(KEY_ALTERASE);
		break;
	case 2:
		back = true;
		break;
	case 4:
		menu = true;
		break;
	case 8:
		if (is_menu()) hold_finish = true;
		else finish = true;
		break;
	}

	if (c && cfg.bootcore[0] != '\0') cfg.bootcore[0] = '\0';

	if (!select_ini && is_menu() && cfg.osd_timeout >= 5)
	{
		static int menu_visible = 1;
		static unsigned long timeout = 0;
		static unsigned long off_timeout = 0;
		static uint32_t wake_release = 0;
		if (!video_fb_state() && cfg.fb_terminal)
		{
			if (c == wake_release)
			{
				wake_release = 0;
				c = 0;
			}

			if (timeout && CheckTimer(timeout))
			{
				timeout = 0;
				if (menu_visible > 0)
				{
					menu_visible = 0;
					video_menu_bg(user_io_status_get("[3:1]"), 1);
					OsdMenuCtl(0);
				}
				else if (!menu_visible)
				{
					menu_visible--;
					video_menu_bg(user_io_status_get("[3:1]"), 2);
					off_timeout = cfg.video_off ? GetTimer(cfg.video_off * 1000) : 0;
				}
			}

			if (off_timeout && CheckTimer(off_timeout) && menu_visible < 0)
			{
				off_timeout = 0;
				video_menu_bg(user_io_status_get("[3:1]"), cfg.video_off_logo ? 4 : 3);
				if (cfg.video_off_logo) off_timeout = GetTimer(10000);
			}

			if (c || menustate != MENU_FILE_SELECT2)
			{
				timeout = 0;
				if (menu_visible <= 0)
				{
					wake_release = c | UPSTROKE;
					c = 0;
					menu_visible = 1;
					video_menu_bg(user_io_status_get("[3:1]"));
					OsdMenuCtl(1);
					off_timeout = 0;
				}
			}

			if (!timeout)
			{
				timeout = GetTimer(cfg.osd_timeout * 1000);
			}
		}
		else
		{
			timeout = 0;
			menu_visible = 1;
		}
	}

	//prevent OSD control while script is executing on framebuffer
	if ((!video_fb_state() || video_chvt(0) != 2) && !select_ini)
	{
		if (c == KEY_ENTER || c == KEY_KPENTER) finish = true;
		if (get_map_paused() && (c == KEY_F7 || c == KEY_F9 || c == KEY_F10 || c == KEY_F11)) c = 0;

		switch (c)
		{
		case KEY_F12:
			if (user_io_osd_is_visible())
			{
				menu = true;
				ignore_osd_release = true;
			}
			break;
		case KEY_F12 | UPSTROKE:
			if (!ignore_osd_release)
				menu = true;
			ignore_osd_release = false;
			if(video_fb_state()) video_menu_bg(user_io_status_get("[3:1]"));
			video_fb_enable(0);
			break;
		case KEY_F1:
			if (is_menu() && cfg.fb_terminal)
			{
				user_io_status_set("[3:1]", user_io_status_get("[3:1]") + 1);
				user_io_status_save(user_io_create_config_name());
				video_menu_bg(user_io_status_get("[3:1]"));
			}
			break;

		case KEY_F11:
			if (user_io_osd_is_visible() && (menustate != MENU_SCRIPTS1 || script_finished))
			{
				menustate = MENU_BTPAIR;
			}
			break;

		case KEY_F10:
			if (input_has_lightgun())
			{
				menustate = MENU_LGCAL;
			}
			break;

		case KEY_F9:
			if ((is_menu() || ((get_key_mod() & (LALT | RALT)) && (get_key_mod() & (LCTRL | RCTRL))) || has_fb_terminal) && cfg.fb_terminal)
			{
				video_chvt(1);
				video_fb_enable(!video_fb_state());
				if (video_fb_state())
				{
					menustate = MENU_NONE1;
					has_fb_terminal = 1;
				}
			}
			break;

		case KEY_F7: // added: F7 activates joystick map if OSD is visible, or in menu core
			if (menustate != MENU_SCRIPTS1 || script_finished)
			{
				menustate = MENU_JOYDIGMAP;
			}
			break;

			// Within the menu the esc key acts as the menu key. problem:
			// if the menu is left with a press of ESC, then the follwing
			// break code for the ESC key when the key is released will
			// reach the core which never saw the make code. Simple solution:
			// react on break code instead of make code
		case KEY_ESC | UPSTROKE:
			if (menustate != MENU_NONE2) menu = true;
			break;
		case KEY_BACK | UPSTROKE:
			if (saved_menustate || !osd_unlocked) back = true;
			else menu = true;
			break;
		case KEY_BACKSPACE | UPSTROKE:
			if (saved_menustate || !osd_unlocked || get_map_active()) back = true;
			break;
		case KEY_ENTER:
		case KEY_SPACE:
		case KEY_KPENTER:
			select = true;
			break;
		case KEY_UP:
			up = true;
			break;
		case KEY_DOWN:
			down = true;
			break;
		case KEY_LEFT:
			left = true;
			break;
		case KEY_RIGHT:
			right = true;
			break;
		case KEY_KPPLUS:
		case KEY_EQUAL: // =/+
			plus = true;
			break;
		case KEY_KPMINUS:
		case KEY_MINUS: // -/_
			minus = true;
			break;
		case KEY_GRAVE:
			recent = true;
			break;
		}
	}

	if (select_ini)
	{
		DISKLED_ON;

		switch (c)
		{
		case KEY_ESC | UPSTROKE:
			menu = true;
			break;
		case KEY_UP:
			up = true;
			break;
		case KEY_DOWN:
			down = true;
			break;
		case KEY_LEFT:
			left = true;
			break;
		case KEY_RIGHT:
			right = true;
			break;
		}
	}

	if (menu || select || up || down || left || right || plus || minus || (helptext_idx_old != helptext_idx))
	{
		helptext_idx_old = helptext_idx;
		if (helpstate) OsdWrite(OsdGetSize()-1, STD_EXIT, (menumask - ((1 << (menusub + 1)) - 1)) <= 0, 0); // Redraw the Exit line...
		helpstate = 0;
		helptext_timer = GetTimer(helptext_timeouts[helptext_idx]);
	}

	if (helptext_idx)
	{
		if (helpstate<9)
		{
			if (CheckTimer(helptext_timer))
			{
				helptext_timer = GetTimer(32);
				OsdShiftDown(OsdGetSize() - 1);
				++helpstate;
			}
		}
		else if (helpstate == 9)
		{
			ScrollReset(1);
			++helpstate;
		}
		else
		{
			ScrollText(OsdGetSize() - 1, helptexts[helptext_idx], 0, 0, 0, 0, 1);
		}
	}

	// Standardised menu up/down.
	// The screen should set menumask, bit 0 to make the top line selectable, bit 1 for the 2nd line, etc.
	// (Lines in this context don't have to correspond to rows on the OSD.)
	// Also set parentstate to the appropriate menustate.
	if (menumask)
	{
		if (down)
		{
			if((menumask >= ((uint64_t)1 << (menusub + 1))))	// Any active entries left?
			{
				do
				{
					menusub++;
				} while ((menumask & ((uint64_t)1 << menusub)) == 0);
			} else {
				menusub = 0; // jump to first item
				while ((menumask & ((uint64_t)1 << menusub )) == 0) menusub++;
			}

			menustate = parentstate;
		}

		if (up)
		{
			if (menusub > 0)
			{
				do
				{
					--menusub;
				} while (menusub != 0 && (menumask & ((uint64_t)1 << menusub)) == 0);
				if (menusub == 0 && (menumask & 1) == 0) { //If the first menu entry is disabled...
					while ((menumask & ((uint64_t)(~0) << (menusub + 1))) != 0) menusub++;
					//Go to to last item
				}
			} else {
				do
				{
					menusub++;
				} while ((menumask & ((uint64_t)(~0) << (menusub + 1))) != 0); // jump to last item
			}
			menustate = parentstate;
		}
	}

	// Ensure we clear out the file-selector-visible file on select or cancel
	if (cfg.log_file_entry)
	{
		if (menustate == fs_MenuSelect)
			MakeFile("/tmp/FILESELECT", "selected");
		else if (menustate == fs_MenuCancel)
			MakeFile("/tmp/FILESELECT", "cancelled");
	}

	switch (menustate)
	{
	case MENU_NONE1:
	case MENU_NONE2:
	case MENU_INFO:
		break;

	default:
		saved_menustate = 0;
		break;
	}

	if (osd_lock_timer == 0) osd_lock_timer = GetTimer(10 * 1000);

	switch (menustate)
	{
	case MENU_NONE1:
	case MENU_NONE2:
	case MENU_INFO:
		if (!cfg.osd_lock[0] || is_menu() || !mgl->done) osd_unlocked = 1;
		else if (cfg.osd_lock_time && CheckTimer(osd_lock_timer)) osd_unlocked = 0;
		break;

	case MENU_UNLOCK1:
	case MENU_UNLOCK2:
	case MENU_UNLOCK3:
		break;

	default:
		// a file request from the core must not unlock the OSD
		if (folder_loading) break;
		osd_unlocked = 1;
		osd_lock_timer = GetTimer(cfg.osd_lock_time * 1000);
		break;
	}

	// Switch to current menu screen
	switch (menustate)
	{
		/******************************************************************/
		/* no menu selected                                               */
		/******************************************************************/
	case MENU_NONE1:
		helptext_idx = 0;
		menumask = 0;
		menustate = MENU_NONE2;
		firstmenu = 0;
		vga_nag();
		OsdSetSize(8);
		break;

	case MENU_INFO:
		if (CheckTimer(menu_timer)) menustate = MENU_NONE1;
		// fall through

	case MENU_NONE2:
		// A file request from the core runs only with the OSD closed and no message
		// showing (menustate is still MENU_INFO when coming from above). The request
		// is taken before loading: the progress bar calls HandleUI() again.
		if (menustate == MENU_NONE2 && mgl->done && !menu)
		{
			folder_target t;
			int code = folder_request_take();
			if (code && folder_next_file(code, &t))
			{
				snprintf(selPath, sizeof(selPath), "%s", t.path);
				snprintf(SelectedDir, sizeof(SelectedDir), "%s", folder_cache.dir.c_str());
				snprintf(SelectedLabel, sizeof(SelectedLabel), "%s", folder_cache.label.c_str());
				ioctl_index = t.index;
				opensave = t.opensave;
				store_name = t.store_name;
				load_addr = t.load_addr;
				addon[0] = 0;
				strcpy(fs_pFileExt, t.ext);
				fs_Options = SCANO_DIR | (is_neogeo() ? SCANO_NEOGEO | SCANO_NOENTER : 0) | (store_name ? SCANO_CLEAR : 0);
				fs_MenuSelect = MENU_GENERIC_FILE_SELECTED;
				fs_MenuCancel = MENU_GENERIC_MAIN1;
				folder_loading = 1;
				menustate = MENU_GENERIC_FILE_SELECTED;
				break;
			}
		}

		if (menu && !osd_unlocked)
		{
			menustate = MENU_UNLOCK1;
			osd_code_entry[0] = 0;
		}
		else if (menu || (is_menu() && !video_fb_state()) || (menustate == MENU_NONE2 && !mgl->done && mgl->state == 1))
		{
			OsdSetSize(16);
			menusub = 0;
			if(!is_menu() && (get_key_mod() & (LALT | RALT))) //Alt+Menu
			{
				menustate = MENU_CORES1;
			}
			else if (saved_menustate)
			{
				menustate = saved_menustate;
			}
			else if (is_st()) menustate = MENU_ST_MAIN1;
			else if (is_archie()) menustate = MENU_ARCHIE_MAIN1;
			else {
				if (select_ini)
				{
					menustate = MENU_SELECT_INI1;
				}
				else if (is_menu())
				{
					menusub = MENU_SYSTEM_SUB_EXIT;
					SelectFile("", 0, SCANO_CORES, MENU_CORE_FILE_SELECTED1, MENU_SYSTEM1);
				}
				else if (is_minimig())
				{
					menustate = MENU_MINIMIG_MAIN1;
				}
				else
				{
					if ((get_key_mod() & (LGUI | RGUI)) && !is_f12_mod_needed() && has_menu()) //Win+Menu
					{
						menustate = MENU_COMMON1;
					}
					else
					{
						parentstate = MENU_NONE1;
						menustate = MENU_GENERIC_MAIN1;
					}
				}
			}
			OsdClear();
			if (!mgl->done) OsdDisable();
			else OsdEnable(DISABLE_KEYBOARD);
			if (mgl->state == 1) mgl->state = 2;
		}
		break;

	case MENU_SELECT_INI1:
		{
			OsdSetTitle("Select INI");
			int flag = 1;
			for (int i = 1; i < 4; i++) if (FileExists(cfg_get_name(i))) flag |= 1 << i;
			for(int i = 0; i<16; i++) OsdWrite(m++);
			m = 4;
			OsdWrite(m++, "  Use dpad/cursor to select");
			m += 2;
			sprintf(s, "            %s", cfg_get_label(0));
			OsdWrite(m++, s);
			m++;
			strcpy(s, "      ");
			if (!(flag & 2)) strcat(s, "\xb");
			strcat(s, cfg_get_label(1));
			if (!(flag & 2)) strcat(s, "\xb");
			strcat(s, "        ");
			if (!(flag & 8)) strcat(s, "\xb");
			strcat(s, cfg_get_label(3));
			if (!(flag & 8)) strcat(s, "\xb");
			OsdWrite(m++, s);
			m++;
			strcpy(s, "            ");
			if (!(flag & 4)) strcat(s, "\xb");
			strcat(s, cfg_get_label(2));
			if (!(flag & 4)) strcat(s, "\xb");
			OsdWrite(m++, s);
			m++;
			parentstate = MENU_SELECT_INI1;
			menustate = MENU_SELECT_INI2;
		}
		break;

	case MENU_SELECT_INI2:
		if (menu || up)
		{
			menustate = MENU_NONE1;
			select_ini = 0;
		}
		else if (left && FileExists(cfg_get_name(1)))
		{
			user_io_set_ini(1);
		}
		else if (down && FileExists(cfg_get_name(2)))
		{
			user_io_set_ini(2);
		}
		else if (right && FileExists(cfg_get_name(3)))
		{
			user_io_set_ini(3);
		}
		break;

		/******************************************************************/
		/* archimedes main menu                                           */
		/******************************************************************/

	case MENU_ARCHIE_MAIN1:
		OsdSetTitle(CoreName, OSD_ARROW_RIGHT | OSD_ARROW_LEFT);

		m = 0;
		menumask = 0x1fff;

		strcpy(s, " Floppy 0: ");
		strncat(s, get_image_name(0) ? get_image_name(0) : "* no disk *",27);
		OsdWrite(m++, s, menusub == 0);

		strcpy(s, " Floppy 1: ");
		strncat(s, get_image_name(1) ? get_image_name(1) : "* no disk *", 27);
		OsdWrite(m++, s, menusub == 1);

		OsdWrite(m++);

		strcpy(s, " HDD 0: ");
		strncat(s, archie_get_hdd_name(0) ? archie_get_hdd_name(0) : "* no disk *", 27);
		OsdWrite(m++, s, menusub == 2);

		strcpy(s, " HDD 1: ");
		strncat(s, archie_get_hdd_name(1) ? archie_get_hdd_name(1) : "* no disk *", 27);
		OsdWrite(m++, s, menusub == 3);

		OsdWrite(m++);

		strcpy(s, " OS ROM: ");
		strcat(s, archie_get_rom_name());
		OsdWrite(m++, s, menusub == 4);

		OsdWrite(m++);

		strcpy(s, " Aspect Ratio:    ");
		archie_set_ar(get_ar_name(archie_get_ar(), s));
		OsdWrite(m++, s, menusub == 5);

		strcpy(s, " Scale:           ");
		strcat(s, config_scale[archie_get_scale()]);
		OsdWrite(m++, s, menusub == 6);

		strcpy(s, " Refresh Rate:    ");
		strcat(s, archie_get_60() ? "Variable" : "60Hz");
		OsdWrite(m++, s, menusub == 7);

		sprintf(s, " Stereo Mix:      %s", config_stereo_msg[archie_get_amix()]);
		OsdWrite(m++, s, menusub == 8);

		strcpy(s, " 25MHz Audio Fix: ");
		strcat(s, archie_get_afix() ? "Enable" : "Disable");
		OsdWrite(m++, s, menusub == 9);

		sprintf(s, " Swap Joysticks:  %s", user_io_get_joyswap() ? "Yes" : "No");
		OsdWrite(m++, s, menusub == 10);
		sprintf(s, " Swap Btn 2/3:    %s", archie_get_mswap() ? "Yes" : "No");
		OsdWrite(m++, s, menusub == 11);

		while(m<15) OsdWrite(m++);

		OsdWrite(15, STD_EXIT, menusub == 12, 0);
		menustate = MENU_ARCHIE_MAIN2;
		parentstate = MENU_ARCHIE_MAIN1;

		// set helptext with core display on top of basic info
		sprintf(helptext_custom, HELPTEXT_SPACER);
		strcat(helptext_custom, OsdCoreNameGet());
		strcat(helptext_custom, helptexts[HELPTEXT_MAIN]);
		helptext_idx = HELPTEXT_CUSTOM;
		break;

	case MENU_ARCHIE_MAIN2:
		// menu key closes menu
		if (menu) menustate = MENU_NONE1;
		if (recent && (menusub <= 3))
		{
			fs_Options = SCANO_DIR | SCANO_UMOUNT;
			fs_MenuSelect = MENU_ARCHIE_MAIN_FILE_SELECTED;
			fs_MenuCancel = MENU_ARCHIE_MAIN1;
			strcpy(fs_pFileExt, (menusub <= 1) ? "ADF" : "HDF");
			if (recent_init((menusub <= 1) ? 500 : 501)) menustate = MENU_RECENT1;
		}

		if (select || plus || minus)
		{
			switch (menusub)
			{
			case 0:  // Floppy 0
			case 1:  // Floppy 1
				if (select)
				{
					ioctl_index = 0;
					SelectFile(Selected_S[menusub], "ADF", SCANO_DIR | SCANO_UMOUNT, MENU_ARCHIE_MAIN_FILE_SELECTED, MENU_ARCHIE_MAIN1);
				}
				break;

			case 2:  // HDD 0
			case 3:  // HDD 1
				if (select)
				{
					ioctl_index = 1;
					SelectFile(Selected_S[menusub], "HDF", SCANO_DIR | SCANO_UMOUNT, MENU_ARCHIE_MAIN_FILE_SELECTED, MENU_ARCHIE_MAIN1);
				}
				break;

			case 4:  // Load ROM
				if (select)
				{
					ioctl_index = 0;
					SelectFile(Selected_F[menusub], "ROM", 0, MENU_ARCHIE_MAIN_FILE_SELECTED, MENU_ARCHIE_MAIN1);
				}
				break;

			case 5:
				archie_set_ar(next_ar(archie_get_ar(), minus));
				menustate = MENU_ARCHIE_MAIN1;
				break;

			case 6:
				archie_set_scale(archie_get_scale() + (minus ? -1 : 1));
				menustate = MENU_ARCHIE_MAIN1;
				break;

			case 7:
				archie_set_60(!archie_get_60());
				menustate = MENU_ARCHIE_MAIN1;
				break;

			case 8:
				archie_set_amix(archie_get_amix() + (minus ? -1 : 1));
				menustate = MENU_ARCHIE_MAIN1;
				break;

			case 9:
				archie_set_afix(!archie_get_afix());
				menustate = MENU_ARCHIE_MAIN1;
				break;

			case 10:
				user_io_set_joyswap(!user_io_get_joyswap());
				menustate = MENU_ARCHIE_MAIN1;
				break;

			case 11:
				archie_set_mswap(!archie_get_mswap());
				menustate = MENU_ARCHIE_MAIN1;
				break;

			case 12:  // Exit
				if (select) menustate = MENU_NONE1;
				break;
			}
		}

		if (right)
		{
			menustate = MENU_COMMON1;
			menusub = 0;
		}
		else if (left)
		{
			menustate = MENU_MISC1;
			menusub = 3;
		}
		break;

	case MENU_ARCHIE_MAIN_FILE_SELECTED:
		menustate = MENU_ARCHIE_MAIN1;
		if (menusub <= 1)
		{
			memcpy(Selected_F[menusub], selPath, sizeof(Selected_F[menusub]));
			recent_update(SelectedDir, Selected_F[menusub], SelectedLabel, 500);
			user_io_file_mount(selPath, menusub);
		}
		else if (menusub <= 3)
		{
			memcpy(Selected_F[menusub], selPath, sizeof(Selected_F[menusub]));
			recent_update(SelectedDir, Selected_F[menusub], SelectedLabel, 501);
			archie_hdd_mount(selPath, menusub - 2);
		}
		else if (menusub == 4)
		{
			memcpy(Selected_F[menusub], selPath, sizeof(Selected_F[menusub]));
			archie_set_rom(selPath);
			menustate = MENU_NONE1;
		}
		break;

	case MENU_D88_DISK1:
		{
			int n = d88_n;
			int rows = OsdGetSize() - 1;
			if (rows > 63) rows = 63;
			int pages = (n + rows - 1) / rows;
			if (pages > 1) sprintf(s, "Disk %d/%d", d88_page + 1, pages);
			else strcpy(s, "Disk");
			OsdSetTitle(s, 0);
			helptext_idx = 0;
			menustate = MENU_D88_DISK2;
			parentstate = MENU_D88_DISK1;

			menumask = 0;
			int k = 0;
			for (; k < rows && d88_page * rows + k < n; k++)
			{
				snprintf(s, sizeof(s), " %s", pc88_disk_name(d88_page * rows + k + 1));
				OsdWrite(k, s, (int)menusub == k);
				menumask |= (uint64_t)1 << k;
			}
			while (k < rows) OsdWrite(k++);
			menumask |= (uint64_t)1 << rows;
			OsdWrite(rows, STD_EXIT, (int)menusub == rows);
		}
		break;

	case MENU_D88_DISK2:
		{
			int n = d88_n;
			int rows = OsdGetSize() - 1;
			if (rows > 63) rows = 63;
			int pages = (n + rows - 1) / rows;
			if (menu)
			{
				menusub = d88_back;
				menustate = MENU_GENERIC_MAIN1;
			}
			else if ((left || right) && pages > 1)
			{
				d88_page = (d88_page + (right ? 1 : pages - 1)) % pages;
				menusub = 0;
				menustate = MENU_D88_DISK1;
			}
			else if (select)
			{
				int image = d88_page * rows + (int)menusub + 1;
				menustate = MENU_GENERIC_MAIN1;
				if ((int)menusub < rows && image <= n)
				{
					d88_image = image;
					menustate = MENU_GENERIC_IMAGE_SELECTED;
				}
				menusub = d88_back;
			}
		}
		break;

	case MENU_GENERIC_MAIN1:
	case MENU_CORES1:
		parentstate = menustate;
		menustate = MENU_SAVE_CHECK;
		break;

	case MENU_GENERIC_MAIN2: {
		hdmask = spi_uio_cmd16(UIO_GET_OSDMASK, 0);
		user_io_read_confstr();
		uint32_t s_entry = 0;
		int entry = 0;
		while(1)
		{
			if (!menusub) firstmenu = 0;

			adjvisible = 0;
			entry = 0;
			uint32_t selentry = 0;
			menumask = 0;

			OsdSetTitle(page ? title : user_io_get_core_name());

			dip_submenu = -1;
			manual_submenu = -1;

			int last_space = 0;

			// add options as requested by core
			int i = 2;
			do
			{
				char* pos;

				p = user_io_get_confstr(i++);
				//printf("Option %d: %s\n", i-1, p);

				if (p)
				{
					int h = 0, d = 0, inpage = !page;

					if (!strncmp(p, "DEFMRA,", 7))
					{
					}
					else if (!strcmp(p, "DIP"))
					{
						h = page;
						if (!h && arcade_sw()->dip_num)
						{
							dip_submenu = selentry;
							MenuWrite(entry, " DIP Switches              \x16", menusub == selentry, 0);
							entry++;
							selentry++;
							menumask = (menumask << 1) | 1;
						}
						continue;
					}
					else
					{
						//Hide or Disable flag (small letter - opposite action)
						while ((p[0] == 'H' || p[0] == 'D' || p[0] == 'h' || p[0] == 'd') && strlen(p) > 2)
						{
							int flg = (hdmask & (1 << user_io_hd_mask(p + 1))) ? 1 : 0;
							if (p[0] == 'H') h |= flg;
							if (p[0] == 'h') h |= (flg ^ 1);
							if (p[0] == 'D') d |= flg;
							if (p[0] == 'd') d |= (flg ^ 1);
							p += 2;
						}

						if (p[0] == 'P')
						{
							int n = p[1] - '0';
							if (p[2] != ',')
							{
								if (page && page == n) inpage = 1;
								if (!page && n && !flat && mgl->done) inpage = 0;
								p += 2;

								if (flat && !page && p[0] == '-') inpage = 0;
							}
							else if (flat && !page && !last_space)
							{
								MenuWrite(entry, "", 0, d);
								entry++;
							}
						}
					}

					last_space = 0;

					if ((!h || mra_pending_target(p)) && inpage)
					{
						if (p[0] == 'P')
						{
							if (flat)
							{
								strcpy(s, " \x16 ");
								substrcpy(s + 3, p, 1);

								int len = strlen(s);
								while (len < 28) s[len++] = ' ';
								s[28] = 0;
							}
							else
							{
								strcpy(s, " ");
								substrcpy(s + 1, p, 1);

								int len = strlen(s);
								while (len < 27) s[len++] = ' ';
								s[27] = 0x16;
								s[28] = 0;
							}

							MenuWrite(entry, s, menusub == selentry, d);

							// add bit in menu mask
							menumask = (menumask << 1) | 1;
							entry++;
							selentry++;
						}

						// check for 'F'ile or 'S'D image strings
						if ((p[0] == 'F') || (p[0] == 'S'))
						{
							if (p[0] == 'S') s_entry = selentry;
							substrcpy(s, p, 2);
							int idx = 1;

							if (p[idx] == 'S') idx++;
							if (p[idx] == 'C') idx++;

							int num = (p[idx] >= '0' && p[idx] <= '9') ? p[idx] - '0' : 0;
							if (!mgl->done && num == mgl->item[mgl->current].index && (p[0] == mgl->item[mgl->current].type)) mgl->item[mgl->current].submenu = selentry;

							if ((is_x86() || (is_pcat286() && p[0] == 'S')) &&
								x86_get_image_name(num))
							{
								strcpy(s, " ");
								substrcpy(s + 1, p, 2);
								strcat(s, " ");
								strcat(s, x86_get_image_name(num));
							}
							else if (is_pcxt() && (p[0] == 'S') && x86_get_image_name(num))
							{
								strcpy(s, " ");
								substrcpy(s + 1, p, 2);
								strcat(s, " ");
								strcat(s, x86_get_image_name(num));
							}
							else if ((is_pcxt() || is_pcat286()) && (p[0] == 'F'))
							{
								strcpy(s, " ");
								substrcpy(s + 1, p, 2);
								static char str[1024];
								sprintf(str, "%s.f%c", user_io_get_core_name(), p[idx]);
								if (FileLoadConfig(str, str, sizeof(str)) && str[0])
								{
									strcat(s, " ");
									strcat(s, GetNameFromPath(str));
								}
								else
								{
									strcat(s, " *.");
									pos = s + strlen(s);
									substrcpy(pos, p, 1);
									strcpy(pos, GetExt(pos, pos - s));
								}
							}
							else if (is_pentium_pc() && (p[0] == 'S') && get_image_name(num))
							{
								strcpy(s, " ");
								substrcpy(s + 1, p, 2);
								strncat(s, " ", sizeof(s) - strlen(s) - 1);
								strncat(s, get_image_name(num), sizeof(s) - strlen(s) - 1);
							}
							else if ((p[0] == 'S') && get_image_name(num))
							{
								strcpy(s, "\x16");
								strncat(s, pc88_slot_label(num, get_image_name(num)), sizeof(s) - strlen(s) - 1);
							}
							else
							{
								if (strlen(s))
								{
									strcpy(s, " ");
									substrcpy(s + 1, p, 2);
									strcat(s, " *.");
								}
								else
								{
									if (p[0] == 'F') strcpy(s, " Load *.");
									else             strcpy(s, " Mount *.");
								}
								pos = s + strlen(s);
								substrcpy(pos, p, 1);
								strcpy(pos, GetExt(pos, pos - s));
							}
							MenuWrite(entry, s, menusub == selentry, d);

							// add bit in menu mask
							menumask = (menumask << 1) | 1;
							entry++;
							selentry++;
						}

						// check for 'C'heats
						if (p[0] == 'C')
						{
							if (game_docs_manual_available())
							{
								manual_submenu = selentry;
								MenuWrite(entry, " Manual", menusub == selentry, 0);

								// add bit in menu mask
								menumask = (menumask << 1) | 1;
								entry++;
								selentry++;
							}

							substrcpy(s, p, 1);
							if (strlen(s))
							{
								strcpy(s, " ");
								substrcpy(s + 1, p, 1);
							}
							else
							{
								strcpy(s, " Cheats");
							}
							MenuWrite(entry, s, menusub == selentry, !cheats_available() || d);

							// add bit in menu mask
							menumask = (menumask << 1) | 1;
							entry++;
							selentry++;
						}

						// check for 'T'oggle and 'R'eset (toggle and then close menu) strings
						if ((p[0] == 'T') || (p[0] == 'R') || (p[0] == 't') || (p[0] == 'r'))
						{

							s[0] = ' ';
							substrcpy(s + 1, p, 1);
							MenuWrite(entry, s, menusub == selentry, d);

							// add bit in menu mask
							menumask = (menumask << 1) | 1;
							entry++;
							selentry++;
						}

						// check for 'O'ption strings
						if ((p[0] == 'O') || (p[0] == 'o'))
						{
							//option handled by HPS
							if (p[1] == 'X') p++;
							uint32_t x = user_io_status_get(p + 1, p[0] == 'o');

							// get currently active option
							substrcpy(s, p, 2 + x);
							int l = strlen(s);
							int arc = get_arc(s);
							if (!l || arc < 0)
							{
								// option's index is outside of available values.
								// reset to 0.
								x = 0;
								//user_io_status(setStatus(p, status, x), 0xffffffff);
								substrcpy(s, p, 2 + x);
								l = strlen(s);
								arc = get_arc(s);
							}

							if (arc > 0) l = strlen(cfg.custom_aspect_ratio[arc - 1]);

							s[0] = ' ';
							substrcpy(s + 1, p, 1);

							char *end = s + strlen(s) - 1;
							while ((end > s + 1) && (*end == ' ')) end--;
							*(end + 1) = 0;

							int len = strlen(s);
							if (len+l > 27) len = 27-l;
							s[len++] = ':';
							s[len] = 0;

							l = 28 - l - strlen(s);
							while (l--) strcat(s, " ");

							if (arc > 0) strcpy(s + strlen(s), cfg.custom_aspect_ratio[arc - 1]);
							else substrcpy(s + strlen(s), p, 2 + x);

							MenuWrite(entry, s, menusub == selentry, d);

							// add bit in menu mask
							menumask = (menumask << 1) | 1;
							entry++;
							selentry++;
						}

						// delimiter, text
						if (p[0] == '-')
						{
							s[0] = ' ';
							s[1] = 0;
							substrcpy(s + 1, p, 1);
							last_space = (strlen(s) == 1);
							MenuWrite(entry, s, 0, d);
							entry++;
						}
					}
				}
			} while (p);

			if (!entry) break;

			for (; entry < OsdGetSize() - 1; entry++) MenuWrite(entry, "", 0, 0);

			// exit row
			if (!page)
			{
				MenuWrite(entry, STD_EXIT, menusub == selentry, 0, OSD_ARROW_RIGHT | OSD_ARROW_LEFT);
			}
			else
			{
				MenuWrite(entry, STD_BACK, menusub == selentry, 0, 0);
			}
			menusub_last = selentry;
			menumask = (menumask << 1) | 1;

			if (parentstate == MENU_NONE1 && is_pce() && pcecd_using_cd() && menusub != s_entry)
			{
				menusub = s_entry;
				continue;
			}

			if (!adjvisible) break;
			firstmenu += adjvisible;
		}

		if (!entry)
		{
			if (page) page = 0;
			else menustate = MENU_COMMON1;
			menusub = 0;
			break;
		}

		parentstate = menustate;
		menustate = MENU_GENERIC_MAIN3;

		// set helptext with core display on top of basic info
		sprintf(helptext_custom, HELPTEXT_SPACER);
		strcat(helptext_custom, OsdCoreNameGet());
		if (is_arcade())
		{
			strcat(helptext_custom, " (");
			strcat(helptext_custom, user_io_get_core_name(1));
			strcat(helptext_custom, ")");
		}
		strcat(helptext_custom, helptexts[HELPTEXT_MAIN]);
		helptext_idx = HELPTEXT_CUSTOM;

	} break;

	case MENU_CORES2:
		SelectFile("", 0, SCANO_CORES, MENU_CORE_FILE_SELECTED1, MENU_NONE1);
		break;

	case MENU_SAVE_CHECK:
		menumask = 0;
		if (is_arcade() && spi_uio_cmd(UIO_CHK_UPLOAD))
		{
			menu_save_timer = GetTimer(500);
			arcade_nvm_save();
		}

		if (menu_save_timer && !CheckTimer(menu_save_timer))
		{
			for (int i = 0; i < 16; i++) OsdWrite(m++);
			OsdWrite(8, "          Saving...");
			menustate = MENU_SAVE_WAIT;
			break;
		}

		menustate = parentstate+1;
		break;

	case MENU_SAVE_WAIT:
		if (menu)
		{
			menu_save_timer = 0;
			menustate = MENU_NONE1;
		}
		else if (menu_save_timer && CheckTimer(menu_save_timer))
		{
			menu_save_timer = 0;
			menustate = parentstate + 1;
		}
		break;

	case MENU_GENERIC_MAIN3:
		saved_menustate = MENU_GENERIC_MAIN1;

		// F/S option not found -> deactivate mgl.
		if (!mgl->done && mgl->item[mgl->current].submenu < 0)
		{
			menustate = MENU_NONE1;
			mgl->state = 3;
		}

		if (menu)
		{
			menustate = MENU_NONE1;
		}
		else if(back || (left && page) || (menusub == menusub_last && select))
		{
			if(!page) menustate = MENU_NONE1;
			else
			{
				firstmenu = 0;
				menustate = MENU_GENERIC_MAIN1;
				menusub = menusub_parent;
				page = 0;
			}
		}
		else if (select || recent || minus || plus || !mgl->done)
		{
			if (!mgl->done)
			{
				menusub = mgl->item[mgl->current].submenu;
				select = 1;
			}

			if (manual_submenu == menusub)
			{
				if (select)
				{
					snprintf(selPath, sizeof(selPath), "%s", game_docs_get_manual());
					menustate = MENU_DOC_FILE_SELECTED;
				}
			}
			else if (dip_submenu == menusub && select)
			{
				menustate = MENU_ARCADE_DIP1;
				menusub = 0;
			}
			else
			{
				static char ext[256];
				int h = 0, d = 0, inpage = !page;
				uint32_t entry = 0;
				int i = 2;

				p = 0;
				addon[0] = 0;

				while (1)
				{
					p = user_io_get_confstr(i++);
					if (!p) break;

					h = 0;
					d = 0;
					inpage = !page;

					if (!strcmp(p, "DIP")) h = page || !arcade_sw()->dip_num;
					else if (strncmp(p, "DEFMRA,", 7))
					{
						//Hide or Disable flag
						while ((p[0] == 'H' || p[0] == 'D' || p[0] == 'h' || p[0] == 'd') && strlen(p) > 2)
						{
							int flg = (hdmask & (1 << user_io_hd_mask(p + 1))) ? 1 : 0;
							if (p[0] == 'H') h |= flg;
							if (p[0] == 'h') h |= (flg ^ 1);
							if (p[0] == 'D') d |= flg;
							if (p[0] == 'd') d |= (flg ^ 1);
							p += 2;
						}
					}

					if (p[0] == 'P')
					{
						int n = p[1] - '0';
						if (p[2] != ',')
						{
							if (page && page == n) inpage = 1;
							if (!page && n && !flat && mgl->done) inpage = 0;
							p += 2;
						}
					}

					if (!inpage || (h && !mra_pending_target(p)) || p[0] < 'A') continue;

					// supplement files
					if (p[0] == 'f')
					{
						strcpy(addon, p);
						continue;
					}

					if (p[0] == 'C' && game_docs_manual_available())
					{
						if (entry == menusub) break;
						entry++;
					}

					if (entry == menusub) break;
					entry++;

					if (p[0] == 'F' || p[0] == 'S') addon[0] = 0;
				}

				if (p && !d)
				{
					if (p[0] == 'F' && (select || recent))
					{
						store_name = 0;
						opensave = 0;
						ioctl_index = menusub + 1;
						int idx = 1;

						if (p[idx] == 'S')
						{
							opensave = 1;
							idx++;
						}

						if (p[idx] == 'C')
						{
							store_name = 1;
							idx++;
						}

						if (p[idx] >= '0' && p[idx] <= '9') ioctl_index = p[idx] - '0';
						substrcpy(ext, p, 1);
						if (is_gba() && FileExists(user_io_make_filepath(HomeDir(), "goomba.rom"))) strcat(ext, "GB GBC");
						while (strlen(ext) % 3) strcat(ext, " ");

						fs_Options = SCANO_DIR | (is_neogeo() ? SCANO_NEOGEO | SCANO_NOENTER : 0) | (store_name ? SCANO_CLEAR : 0) | (is_atari5200() || (is_atari800() && (ioctl_index == 8 || ioctl_index == 9)) ? SCANO_UMOUNT : 0);
						fs_MenuSelect = MENU_GENERIC_FILE_SELECTED;
						fs_MenuCancel = MENU_GENERIC_MAIN1;
						strcpy(fs_pFileExt, ext);

						load_addr = 0;
						if (substrcpy(s, p, 3))
						{
							load_addr = strtoul(s, NULL, 16);
							if (load_addr < 0x20000000 || load_addr >= 0x40000000)
							{
								printf("Loading address 0x%X is outside the supported range! Using normal load.\n", load_addr);
								load_addr = 0;
							}
						}

						if (!mgl->done) menustate = MENU_GENERIC_FILE_SELECTED;
						else if (select) SelectFile(Selected_F[ioctl_index & 15], ext, fs_Options, fs_MenuSelect, fs_MenuCancel);
						else if (recent_init(ioctl_index)) menustate = MENU_RECENT1;
					}
					else if (p[0] == 'S' && (select || recent))
					{
						store_name = 0;
						int idx = 1;

						if (p[idx] == 'C')
						{
							store_name = 1;
							idx++;
						}

						ioctl_index = 0;
						if ((p[idx] >= '0' && p[idx] <= '9') || is_x86() || is_pcxt() || is_pcat286()) ioctl_index = p[idx] - '0';
						substrcpy(ext, p, 1);
						while (strlen(ext) % 3) strcat(ext, " ");

						fs_Options = SCANO_DIR | SCANO_UMOUNT;
						fs_MenuSelect = MENU_GENERIC_IMAGE_SELECTED;
						fs_MenuCancel = MENU_GENERIC_MAIN1;
						strcpy(fs_pFileExt, ext);

						memcpy(Selected_tmp, Selected_S[(int)ioctl_index], sizeof(Selected_tmp));
						if (is_x86() || is_pcxt() || is_pcat286()) strcpy(Selected_tmp, x86_get_image_path(ioctl_index));
						if (is_psx() && (ioctl_index == 2 || ioctl_index == 3)) fs_Options |= SCANO_SAVES;
						if (is_saturn() && (ioctl_index == 1)) fs_Options |= SCANO_SAVES;
						if (is_marty() && (ioctl_index == MARTY_SLOT_CARD)) fs_Options |= SCANO_SAVES;
						if (is_pcfx() && (ioctl_index != PCFX_SLOT_CD)) fs_Options |= SCANO_SAVES;
						if (is_nuon() && (ioctl_index != NUON_SLOT_DISC)) fs_Options |= SCANO_SAVES;

						if ((is_saturn() && !(fs_Options & SCANO_SAVES)) || is_pce() || is_megacd() || is_3do() || is_x86() || is_pcat286() || is_cdi() || (is_psx() && !(fs_Options & SCANO_SAVES)) || is_neogeo() || (is_marty() && ioctl_index == MARTY_SLOT_CD) || (is_pcfx() && ioctl_index == PCFX_SLOT_CD) || (is_playdia() && ioctl_index == PLAYDIA_SLOT_CD) || (is_nuon() && ioctl_index == NUON_SLOT_DISC))
						{
							//look for CHD too
							if (!strcasestr(ext, "CHD"))
							{
								strcat(fs_pFileExt, "CHD");
								strcat(ext, "CHD");
							}

							int num = ScanDirectory(Selected_tmp, SCANF_INIT, fs_pFileExt, 0);
							memcpy(Selected_tmp, Selected_S[(int)ioctl_index], sizeof(Selected_tmp));

							if (num == 1)
							{
								fs_Options |= SCANO_NOENTER;
								char *p = strrchr(Selected_tmp, '/');
								if (p) *p = 0;
							}

							fs_Options |= SCANO_NOZIP;
						}

						if (is_psx()) fs_Options |= SCANO_NOZIP;

						if (!mgl->done) menustate = MENU_GENERIC_IMAGE_SELECTED;
						else if (select) SelectFile(Selected_tmp, ext, fs_Options, fs_MenuSelect, fs_MenuCancel);
						else if (recent_init(ioctl_index + 500)) menustate = MENU_RECENT1;
					}
					else if (select || minus || plus)
					{
						if (p[0] == 'P' && select)
						{
							page = p[1] - '0';
							if (page < 1 || page > 9) page = 0;
							menusub_parent = menusub;
							substrcpy(title, p, 1);
							menustate = MENU_GENERIC_MAIN1;
							menusub = 0;
						}
						else if (p[0] == 'C' && cheats_available() && select)
						{
							menustate = MENU_CHEATS1;
							cheatsub = menusub;
							menusub = 0;
						}
						else if ((p[0] == 'O') || (p[0] == 'o'))
						{
							int ex = (p[0] == 'o');

							int byarm = 0;
							if (p[1] == 'X')
							{
								byarm = 1;
								p++;
							}

							uint32_t x = user_io_status_get(p + 1, ex);
							x = minus ? (x - 1) : (x + 1);
							uint32_t mask = user_io_status_mask(p + 1);
							x &= mask;

							if (byarm && is_x86() && p[1] == '2') x86_set_fdd_boot(!(x & 1));

							// check if next value available
							if (minus)
							{
								while(1)
								{
									substrcpy(s, p, 2 + x);
									if (strlen(s) && get_arc(s) >= 0) break;
									x = (x - 1) & mask;
								}
							}
							else
							{
								substrcpy(s, p, 2 + x);
								if (!strlen(s) || get_arc(s) < 0) x = 0;
							}

							user_io_status_set(p + 1, x, ex);

							if (is_x86() && p[1] == 'A')
							{
								int mode = GetUARTMode();
								if (mode != 0)
								{
									SetUARTMode(0);
									SetUARTMode(mode);
								}
							}
							menustate = MENU_GENERIC_MAIN1;
						}
						else if (((p[0] == 'T') || (p[0] == 'R') || (p[0] == 't') || (p[0] == 'r')) && select)
						{
							int bit;
							int ex = (p[0] == 't') || (p[0] == 'r');
							if (user_io_status_bits(p + 1, &bit, 0, ex) == 1)
							{
								const char *opt = p + 1;
								if (!bit && (is_x86() || is_pcxt() || is_pcat286()))
								{
									x86_init();
									ResetUART();
									menustate = MENU_NONE1;
								}
								else
								{
									if (is_megacd())
									{
										if (!bit) mcd_set_image(0, "");
										if (bit == 1)
										{
											mcd_reset();
											opt = "[0]";
										}
									}

									if (is_pce() && !bit) pcecd_reset();
									if (is_saturn() && !bit) saturn_reset();
									if (is_n64() && !bit) n64_reset();
									if (is_psx() && !bit) psx_reset();
									if (is_atari800() && !bit) atari800_reset();
									if (is_atari5200() && !bit) atari5200_reset();
									if (is_3do() && !bit) p3do_reset();
									if (is_pentium_pc() && !bit) pentium_reset();
									if (is_pcfx() && !ex && bit == PCFX_BIT_NEW_CARD) pcfx_new_card();
									if (is_videobrain() && !ex && (bit == VIDEOBRAIN_BIT_NEW_TAPE || bit == VIDEOBRAIN_BIT_NEW_PRINTER)) videobrain_new_image(bit);
									if (is_pcfx() && !ex && bit == PCFX_BIT_EJECT_CARD) pcfx_eject_card();
									if (is_nuon() && !ex && bit == NUON_BIT_NEW_CARD) nuon_new_card();

									user_io_status_set(opt, 1, ex);
									if (is_n64() && !ex && !strcmp(opt, "[41]")) n64_save_dd_disk();
									user_io_status_set(opt, 0, ex);

									menustate = MENU_GENERIC_MAIN1;
									if (p[0] == 'R' || p[0] == 'r') menustate = MENU_NONE1;
								}
							}
						}
					}
					else if (recent)
					{
						flat = !flat;
						page = 0;
						menustate = MENU_GENERIC_MAIN1;
						menusub = 0;
					}
				}
			}
		}
		else if (right && !page)
		{
			menustate = MENU_COMMON1;
			menusub = 0;
		}
		else if (left)
		{
			menustate = MENU_MISC1;
			menusub = 3;
		}
		else if(spi_uio_cmd16(UIO_GET_OSDMASK, 0) != hdmask)
		{
			menustate = MENU_GENERIC_MAIN1;
		}

		break;

	case MENU_GENERIC_FILE_SELECTED:
		{
			if (!mgl->done)
			{
				if(mgl->item[mgl->current].path[0] == '/') snprintf(selPath, sizeof(selPath), "%s", mgl->item[mgl->current].path);
				else snprintf(selPath, sizeof(selPath), "%s/%s", HomeDir(), mgl->item[mgl->current].path);

				// Update /tmp/ files to reflect the actual file being loaded by MGL
				if (cfg.log_file_entry)
				{
					const char *fname = strrchr(selPath, '/');
						MakeFile("/tmp/FULLPATH", selPath);
					MakeFile("/tmp/CURRENTPATH", fname ? fname + 1 : selPath);
					MakeFile("/tmp/FILESELECT", "selected");
				}
			}

			if(!(selPath[0] && (is_atari5200() || (is_atari800() && (ioctl_index == 8 || ioctl_index == 9))))) MenuHide();
			printf("File selected: %s\n", selPath);
			memcpy(Selected_F[ioctl_index & 15], selPath, sizeof(Selected_F[ioctl_index & 15]));

			if (mgl->done && selPath[0]) recent_update(SelectedDir, Selected_F[ioctl_index & 15], SelectedLabel, ioctl_index);

			if (store_name)
			{
				char str[64];
				sprintf(str, "%s.f%d", user_io_get_core_name(), ioctl_index);
				FileSaveConfig(str, selPath, sizeof(selPath));
			}

			if (selPath[0])
			{

				char idx = user_io_ext_idx(selPath, fs_pFileExt) << 6 | ioctl_index;
				if (addon[0] == 'f' && addon[1] != '1') process_addon(addon, idx);

				if (fs_Options & SCANO_NEOGEO)
				{
					// Store the filename after the set.
					if (!store_name) user_io_store_filename(selPath);
					neocd_set_en(0);
					neogeo_romset_tx(selPath, 0);
				}
				else
				{
					if (is_pce())
					{
						pcecd_set_image(0, "");
						pcecd_reset();
					}
					if (!store_name) user_io_store_filename(selPath);
					if (is_n64())
					{
						uint32_t n64_crc;
						if (!n64_rom_tx(selPath, idx, load_addr, n64_crc))
                Info("failed to load ROM");
						else if (!store_name)
						{
							game_docs_init(selPath, n64_crc);
							if (user_io_use_cheats()) cheats_init(selPath, n64_crc);
						}
					}
					else if (is_c64() || is_c128())
					{
						c64_open_file(selPath, idx);
					}
					else if (is_atari800() || is_atari5200())
					{
						if(is_atari800() && ioctl_index != 8 && ioctl_index != 9)
						{
							atari800_open_bios_file(selPath, idx);
						}
						else
						{
							int a8bit_cart_matches = is_atari5200() ? atari5200_check_cartridge_file(selPath, idx): atari800_check_cartridge_file(selPath, idx);
							if(a8bit_cart_matches <= 1) MenuHide();
							if(a8bit_cart_matches == 1)
							{
								if(is_atari5200())
								{
									atari5200_open_cartridge_file(selPath, 0);
								}
								else
								{
									atari800_open_cartridge_file(selPath, 0);
								}
							}
							else if(a8bit_cart_matches > 1 && mgl->done)
							{
								menustate = MENU_ATARI8BIT_CART1;
								menusub = 0;
							}
							else if(mgl->done)
							{
								Info("Unsupported cartridge type!", 2000);
							}
						}
					}
					else
					{
						if (user_io_file_tx(selPath, idx, opensave, 0, 0, load_addr)) folder_report(selPath, fs_pFileExt, ioctl_index);
						if (!store_name)
						{
							game_docs_init(selPath, user_io_get_file_crc());
							if (user_io_use_cheats()) cheats_init(selPath, user_io_get_file_crc());
						}
					}
				}

				if (addon[0] == 'f' && addon[1] == '1') process_addon(addon, idx);
			}
			else if(is_atari800() && (ioctl_index == 8 || ioctl_index == 9))
			{
				atari800_umount_cartridge(ioctl_index == 9);
			}
			else if(is_atari5200())
			{
				atari5200_umount_cartridge();
			}

			folder_loading = 0;
			folder_cache.path.clear();
			folder_cache.list.clear();
			mgl->state = 3;
		}
		break;

	case MENU_GENERIC_IMAGE_SELECTED:
		{
			if (!mgl->done)
			{
				if (mgl->item[mgl->current].path[0] == '/') snprintf(selPath, sizeof(selPath), "%s", mgl->item[mgl->current].path);
				else snprintf(selPath, sizeof(selPath), "%s/%s", HomeDir(((is_pce() && !strncasecmp(fs_pFileExt, "CUE", 3)) ? PCECD_DIR : NULL)), mgl->item[mgl->current].path);

				// Update /tmp/ files to reflect the actual image being loaded by MGL
				if (cfg.log_file_entry)
				{
					const char *fname = strrchr(selPath, '/');
						MakeFile("/tmp/FULLPATH", selPath);
					MakeFile("/tmp/CURRENTPATH", fname ? fname + 1 : selPath);
					MakeFile("/tmp/FILESELECT", "selected");
				}
			}

			// A D88 with several disks: pick one before anything is stored or mounted.
			if (!d88_image && mgl->done && !(addon[0] == 'f' && addon[1] != '1') && (d88_n = pc88_disk_count(ioctl_index, selPath)))
			{
				d88_back = menusub;
				d88_page = 0;
				menusub = 0;
				menustate = MENU_D88_DISK1;
				break;
			}
			int image = d88_image;
			d88_image = 0;

			if (store_name && !pentium_is_mgl())
			{
				char str[64];
				sprintf(str, "%s.s%d", user_io_get_core_name(), ioctl_index);
				if (selPath[0]) FileSaveConfig(str, selPath, sizeof(selPath));
				else FileDeleteConfig(str);
			}

			menustate = MENU_GENERIC_MAIN1;
			if (selPath[0] && !is_x86() && !is_pcxt() && !is_pcat286()) MenuHide();

			printf("Image selected: %s\n", selPath);
			memcpy(Selected_S[(int)ioctl_index], selPath, sizeof(Selected_S[(int)ioctl_index]));
			if (mgl->done) recent_update(SelectedDir, Selected_S[(int)ioctl_index], SelectedLabel, ioctl_index + 500);

			// The last image mounted names screenshots, except for saves files or SC/FC slots.
			if (selPath[0] && !store_name && !(fs_Options & SCANO_SAVES)) user_io_store_filename(selPath);

			char idx = user_io_ext_idx(selPath, fs_pFileExt) << 6 | ioctl_index;
			if (addon[0] == 'f' && addon[1] != '1') process_addon(addon, idx);

			else if (is_x86() || is_pcxt() || is_pcat286())
			{
				x86_set_image(ioctl_index, selPath);
			}
			else if (is_megacd())
			{
				mcd_set_image(ioctl_index, selPath);
				game_docs_init(selPath, 0);
			}
			else if (is_pce())
			{
				pcecd_set_image(ioctl_index, selPath);
				game_docs_init(selPath, 0);
				cheats_init(selPath, 0);
			}
			else if (is_psx() && ioctl_index == 1)
			{
				psx_mount_cd(user_io_ext_idx(selPath, fs_pFileExt) << 6 | (menusub + 1), ioctl_index, selPath);
				game_docs_init(selPath, 0);
				cheats_init(selPath, 0);
			}
			else if (is_cdi())
			{
				cdi_mount_cd(ioctl_index, selPath);
			}
			else if (is_saturn())
			{
				if (!ioctl_index)
				{
					saturn_set_image(ioctl_index, selPath);
				} else {
					saturn_mount_save(selPath);
				}
			}
			else if (is_neogeo())
			{
				neocd_set_en(1);
				neocd_set_image(selPath);
			}
			else if (is_atari800())
			{
				atari800_set_image(user_io_ext_idx(selPath, fs_pFileExt), ioctl_index, selPath);
			}
			else if (is_3do())
			{
				p3do_set_image(ioctl_index, selPath);
			}
			else if (is_marty())
			{
				marty_set_image(ioctl_index, selPath);
			}
			else if (is_pcfx())
			{
				pcfx_set_image(ioctl_index, selPath);
			}
			else if (is_playdia())
			{
				playdia_set_image(ioctl_index, selPath);
			}
			else if (is_nuon())
			{
				nuon_set_image(ioctl_index, selPath);
			}
			else
			{
				user_io_set_index(user_io_ext_idx(selPath, fs_pFileExt) << 6 | (menusub + 1));
				user_io_file_mount(selPath, ioctl_index, 0, 0, image);
			}

			if (addon[0] == 'f' && addon[1] == '1') process_addon(addon, idx);

			mgl->state = 3;
			if (!mgl->done) MenuHide();
		}
		break;

	case MENU_COMMON1:
		{
			OsdSetSize(16);
			helptext_idx = 0;
			reboot_req = 0;

			OsdSetTitle("System", 0);
			menustate = MENU_COMMON2;
			parentstate = MENU_COMMON1;
			int n;

			while(1)
			{
				n = 0;
				menumask = 0x780bd;

				if (!menusub) firstmenu = 0;
				adjvisible = 0;

				MenuWrite(n++, " Core                      \x16", menusub == 0, 0);
				MenuWrite(n++);

				if (cfg.osd_lock[0] && !cfg.osd_lock_time)
				{
					MenuWrite(n++, " Lock OSD", menusub == 1, 0);
					MenuWrite(n++);
					menumask |= 2;
				}

				sprintf(s, " Define %s buttons         ", is_menu() ? "System" : user_io_get_core_name());
				s[27] = '\x16';
				s[28] = 0;
				MenuWrite(n++, s, menusub == 2, 0);
				MenuWrite(n++, " Button/Key remap          \x16", menusub == 3, 0);
				MenuWrite(n++, " Reset player assignment", menusub == 4, 0);
				snprintf(s, 29, " Reset %s buttons", is_menu() ? "System" : user_io_get_core_name());
				MenuWrite(n++, s, menusub == 5, 0);

				if (user_io_get_uart_mode())
				{
					menumask |= 0x40;
					MenuWrite(n++);
					int mode = GetUARTMode();
					const char *p = config_uart_msg[mode];
					while (*p == ' ') p++;
					sprintf(s, " UART mode (%s)            ",p);
					s[27] = '\x16';
					s[28] = 0;
					MenuWrite(n++, s, menusub == 6);
				}

				MenuWrite(n++);
				MenuWrite(n++, " Video processing          \x16", menusub==7);

				if (audio_filter_en() >= 0)
				{
					MenuWrite(n++);
					menumask |= 0x600;
					sprintf(s, " Audio filter - %s", config_afilter_msg[audio_filter_en() ? 1 : 0]);
					MenuWrite(n++, s, menusub == 9);

					memset(s, 0, sizeof(s));
					s[0] = ' ';
					if (strlen(audio_get_filter(1))) strncpy(s + 1, audio_get_filter(1), 25);
					else strcpy(s, " < none >");

					while (strlen(s) < 26) strcat(s, " ");
					strcat(s, " \x16 ");

					MenuWrite(n++, s, menusub == 10, !audio_filter_en() || !S_ISDIR(getFileType(AFILTER_DIR)));
				}

				if (!is_minimig() && !is_st())
				{
					menumask |= 0x6000;
					MenuWrite(n++);
					MenuWrite(n++, " Reset settings", menusub == 13, is_archie());
					MenuWrite(n++, " Save settings", menusub == 14, 0);
				}

				MenuWrite(n++);
				MenuWrite(n++, " Help                      \x16", menusub == 15);
				MenuWrite(n++, " About",                          menusub == 16);

				MenuWrite(n++);
				cr = n;
				MenuWrite(n++, " Reboot (hold \x16 cold reboot)", menusub == 17);

				while(n < OsdGetSize() - 1) MenuWrite(n++);
				MenuWrite(n++, STD_EXIT, menusub == 18, 0, OSD_ARROW_LEFT);
				sysinfo_timer = 0;

				if (!adjvisible) break;
				firstmenu += adjvisible;
			}

		}
		break;

	case MENU_COMMON2:
		if (menu)
		{
			menustate = MENU_NONE1;
		}

		if (recent && menusub == 0)
		{
			fs_Options = SCANO_CORES;
			fs_MenuSelect = MENU_CORE_FILE_SELECTED1;
			fs_MenuCancel = MENU_COMMON1;

			if (recent_init(-1)) menustate = MENU_RECENT1;
			break;
		}

		if (select)
		{
			switch (menusub)
			{
			case 0:
				SelectFile("", 0, SCANO_CORES, MENU_CORE_FILE_SELECTED1, MENU_COMMON1);
				menusub = 0;
				break;

			case 1:
				osd_unlocked = 0;
				menustate = MENU_NONE1;
				break;

			case 2:
				if (is_minimig())
				{
					joy_bcount = 7;
					strcpy(joy_bnames[0], "A(Red/Fire)");
					strcpy(joy_bnames[1], "B(Blue)");
					strcpy(joy_bnames[2], "C(Yellow)");
					strcpy(joy_bnames[3], "D(Green)");
					strcpy(joy_bnames[4], "RT");
					strcpy(joy_bnames[5], "LT");
					strcpy(joy_bnames[6], "Pause");
				}
				else
				{
					parse_buttons();
				}
				start_map_setting(joy_bcount ? joy_bcount+4 : 8);
				menustate = MENU_JOYDIGMAP;
				menusub = 0;
				joymap_first = 1;
				break;

			case 3:
				menustate = MENU_JOYKBDMAP;
				menusub = 0;
				break;

			case 4:
				reset_players();
				menustate = MENU_NONE1;
				break;

			case 5:
				start_map_setting(joy_bcount ? joy_bcount + 4 : 8);
				menustate = MENU_JOYPICK;
				menusub = 0;
				break;

			case 6:
				{
					menustate = MENU_UART1;
					menusub = 0;
				}
				break;

			case 7:
				{
					menustate = MENU_VIDEOPROC1;
					menusub = 0;
				}
				break;

			case 9:
				audio_set_filter_en(audio_filter_en() ? 0 : 1);
				menustate = MENU_COMMON1;
				break;

			case 10:
				if (audio_filter_en())
				{
					snprintf(Selected_tmp, sizeof(Selected_tmp), AFILTER_DIR"/%s", audio_get_filter(0));
					if (!FileExists(Selected_tmp)) snprintf(Selected_tmp, sizeof(Selected_tmp), AFILTER_DIR);
					SelectFile(Selected_tmp, 0, SCANO_DIR | SCANO_TXT, MENU_AFILTER_FILE_SELECTED, MENU_COMMON1);
				}
				break;

			case 13:
				if (!is_archie())
				{
					menustate = MENU_RESET1;
					menusub = 1;
				}
				break;

			case 14:
				// Save settings
				menustate = MENU_GENERIC_MAIN1;
				menusub = 0;

				if (is_archie())
				{
					archie_save_config();
					menustate = MENU_ARCHIE_MAIN1;
				}
				else
				{
					char *filename = user_io_create_config_name(1);
					printf("Saving config to %s\n", filename);
					user_io_status_save(filename);
					if (is_x86() || is_pcxt() || is_pcat286()) x86_config_save();
					if (is_arcade()) arcade_nvm_save();
				}
				break;

			case 15:
				snprintf(Selected_tmp, sizeof(Selected_tmp), "%s", user_io_get_core_name());
				if (!findDocsDir(Selected_tmp, sizeof(Selected_tmp))) {
					FileCreatePath(DOCS_DIR);
					snprintf(Selected_tmp, sizeof(Selected_tmp), DOCS_DIR "/%s", user_io_get_core_name());
					FileCreatePath(Selected_tmp);
				}
				SelectFile(Selected_tmp, "PDFTXTMD ", SCANO_DIR | SCANO_TXT, MENU_DOC_FILE_SELECTED, MENU_COMMON1);
				break;

			case 16:
				menustate = MENU_ABOUT1;
				menusub = 0;
				break;

			case 17:
				{
					reboot_req = 1;

					int off = hold_cnt / 3;
					if (off > 5) reboot(1);

					sprintf(s, " Cold Reboot");
					p = s + 5 - off;
					MenuWrite(cr, p, 1, 0);
				}
				break;

			default:
				menustate = MENU_NONE1;
				break;
			}
		}
		else if (left)
		{
			// go back to core requesting this menu
			switch (user_io_core_type())
			{
			case CORE_TYPE_8BIT:
				if (is_minimig())
				{
					menusub = 0;
					menustate = MENU_MINIMIG_MAIN1;
				}
				else if (is_archie())
				{
					menusub = 0;
					menustate = MENU_ARCHIE_MAIN1;
				}
				else if (is_st())
				{
					menusub = 0;
					menustate = MENU_ST_MAIN1;
				}
				else
				{
					menusub = 0;
					menustate = MENU_GENERIC_MAIN1;
				}
				break;
			}
		}
		else if (minus || plus)
		{
			if (menusub == 10 && audio_filter_en())
			{
				const char *newfile = flist_GetPrevNext(AFILTER_DIR, audio_get_filter(0), "TXT", plus);
				audio_set_filter(newfile ? newfile : "");
				menustate = MENU_COMMON1;
			}
		}

		if(!hold_cnt && reboot_req) fpga_load_rbf(0);
		break;

	case MENU_VIDEOPROC1:
		helptext_idx = 0;
		menumask = 0x7FFF;
		OsdSetTitle("Video Processing");
		menustate = MENU_VIDEOPROC2;
		parentstate = MENU_VIDEOPROC1;

		while (1)
		{
			int n = 0;
			if (!menusub) firstmenu = 0;
			adjvisible = 0;

			MenuWrite(n++, " Load preset", menusub == 0);
			MenuWrite(n++);

			sprintf(s, video_get_scaler_flt(VFILTER_HORZ) ?  " Horz filter: From file" : " Video filter: NearNeighbour");
			MenuWrite(n++, s, menusub == 1, cfg.direct_video);
			strcpy(s, " ");
			if (strlen(video_get_scaler_coeff(VFILTER_HORZ))) strncat(s, video_get_scaler_coeff(VFILTER_HORZ), 25);
			else strcpy(s, " < none >");
			while (strlen(s) < 26) strcat(s, " ");
			strcat(s, " \x16 ");
			MenuWrite(n++, s, menusub == 2, !video_get_scaler_flt(VFILTER_HORZ) || !S_ISDIR(getFileType(COEFF_DIR)));


			MenuWrite(n++);
			sprintf(s, " Vert filter: %s", video_get_scaler_flt(VFILTER_VERT) ? "From file" : "Same as Horz");
			MenuWrite(n++, s, menusub == 3, cfg.direct_video || !video_get_scaler_flt(VFILTER_HORZ));
			strcpy(s, " ");
			if (strlen(video_get_scaler_coeff(VFILTER_VERT))) strncat(s, video_get_scaler_coeff(VFILTER_VERT), 25);
			else strcpy(s, " < none >");
			while (strlen(s) < 26) strcat(s, " ");
			strcat(s, " \x16 ");
			MenuWrite(n++, s, menusub == 4, !video_get_scaler_flt(VFILTER_VERT) || !video_get_scaler_flt(VFILTER_HORZ) || !S_ISDIR(getFileType(COEFF_DIR)) || cfg.direct_video);

			MenuWrite(n++);
			sprintf(s, " Scan filter: %s", video_get_scaler_flt(VFILTER_SCAN) ? "From file" : "Same as Vert");
			MenuWrite(n++, s, menusub == 5, cfg.direct_video || !video_get_scaler_flt(VFILTER_HORZ));
			strcpy(s, " ");
			if (strlen(video_get_scaler_coeff(VFILTER_SCAN))) strncat(s, video_get_scaler_coeff(VFILTER_SCAN), 25);
			else strcpy(s, " < none >");
			while (strlen(s) < 26) strcat(s, " ");
			strcat(s, " \x16 ");
			MenuWrite(n++, s, menusub == 6, !video_get_scaler_flt(VFILTER_SCAN) || !video_get_scaler_flt(VFILTER_HORZ) || !S_ISDIR(getFileType(COEFF_DIR)) || cfg.direct_video);

			MenuWrite(n++);
			sprintf(s, " Intl filter: %s", video_get_scaler_flt(VFILTER_ILACE) ? "From file" : "Same as Horz");
			MenuWrite(n++, s, menusub == 7, cfg.direct_video || !video_get_scaler_flt(VFILTER_HORZ));
			strcpy(s, " ");
			if (strlen(video_get_scaler_coeff(VFILTER_ILACE))) strncat(s, video_get_scaler_coeff(VFILTER_ILACE), 25);
			else strcpy(s, " < none >");
			while (strlen(s) < 26) strcat(s, " ");
			strcat(s, " \x16 ");
			MenuWrite(n++, s, menusub == 8, !video_get_scaler_flt(VFILTER_ILACE) || !video_get_scaler_flt(VFILTER_HORZ) || !S_ISDIR(getFileType(COEFF_DIR)) || cfg.direct_video);


			MenuWrite(n++);
			sprintf(s, " Gamma correction - %s", (video_get_gamma_en() > 0) ? "On" : "Off");
			MenuWrite(n++, s, menusub == 9, video_get_gamma_en() < 0);
			strcpy(s, " ");
			if (strlen(video_get_gamma_curve())) strncat(s, video_get_gamma_curve(), 25);
			else strcpy(s, " < none >");
			while (strlen(s) < 26) strcat(s, " ");
			strcat(s, " \x16 ");
			MenuWrite(n++, s, menusub == 10, (video_get_gamma_en() <= 0) || !S_ISDIR(getFileType(GAMMA_DIR)));

			MenuWrite(n++);
			sprintf(s, " Shadow Mask - %s", (video_get_shadow_mask_mode() < 0) ? config_smask_msg[0] : config_smask_msg[video_get_shadow_mask_mode()]);
			MenuWrite(n++, s, menusub == 11, video_get_shadow_mask_mode() < 0);
			strcpy(s, " ");
			if (strlen(video_get_shadow_mask())) strncat(s, video_get_shadow_mask(), 25);
			else strcpy(s, " < none >");
			while (strlen(s) < 26) strcat(s, " ");
			strcat(s, " \x16 ");
			MenuWrite(n++, s, menusub == 12, (video_get_shadow_mask_mode() <= 0) || !S_ISDIR(getFileType(SMASK_DIR)));

			MenuWrite(n++);
			MenuWrite(n++, " Reset to Defaults", menusub == 13);

			MenuWrite(n++);
			MenuWrite(n++, STD_BACK, menusub == 14);

			if (!adjvisible) break;
			firstmenu += adjvisible;
		}
		break;

	case MENU_VIDEOPROC2:
		if (menu || left)
		{
			menusub = 8;
			menustate = MENU_COMMON1;
			break;
		}

		if ((select || recent) && menusub == 0)
		{
			fs_Options = SCANO_DIR | SCANO_TXT;
			fs_MenuSelect = MENU_PRESET_FILE_SELECTED;
			fs_MenuCancel = parentstate;
			strcpy(fs_pFileExt, "INI");
			if (!FileExists(Selected_F[15])) snprintf(Selected_F[15], sizeof(Selected_F[15]), PRESET_DIR);
			if (select) SelectFile(Selected_F[15], fs_pFileExt, fs_Options, fs_MenuSelect, fs_MenuCancel, 15);
			else if (recent_init(15)) menustate = MENU_RECENT1;
			break;
		}

		if (plus || minus)
		{
			if (menusub == 9)
			{
				video_set_shadow_mask_mode(video_get_shadow_mask_mode() + (plus ? 1 : -1));
			}

			switch (menusub)
			{
			case 2:
			case 4:
			case 6:
			case 8:
				vfilter_type = (menusub == 2) ? VFILTER_HORZ : (menusub == 4) ? VFILTER_VERT : (menusub == 6) ? VFILTER_SCAN : VFILTER_ILACE;
				if(video_get_scaler_flt(VFILTER_HORZ) && video_get_scaler_flt(vfilter_type))
				{
					const char *newfile = flist_GetPrevNext(COEFF_DIR, video_get_scaler_coeff(vfilter_type, 0), "TXT", plus);
					video_set_scaler_coeff(vfilter_type, newfile ? newfile : "");
				}
				break;

			case 10:
				if(video_get_gamma_en() > 0)
				{
					const char *newfile = flist_GetPrevNext(GAMMA_DIR, video_get_gamma_curve(0), "TXT", plus);
					video_set_gamma_curve(newfile ? newfile : "");
				}
				break;

			case 12:
				if (video_get_shadow_mask_mode() > 0)
				{
					const char *newfile = flist_GetPrevNext(SMASK_DIR, video_get_shadow_mask(0), "TXT", plus);
					video_set_shadow_mask(newfile ? newfile : "");
				}
				break;
			}

			menustate = parentstate;
			break;
		}

		if (select)
		{
			switch (menusub)
			{
			case 1:
				if (!cfg.direct_video)
				{
					video_set_scaler_flt(VFILTER_HORZ, video_get_scaler_flt(VFILTER_HORZ) ? 0 : 1);
					menustate = parentstate;
				}
				break;

			case 2:
			case 4:
			case 6:
			case 8:
				vfilter_type = (menusub == 2) ? VFILTER_HORZ : (menusub == 4) ? VFILTER_VERT : (menusub == 6) ? VFILTER_SCAN : VFILTER_ILACE;
				if (video_get_scaler_flt(VFILTER_HORZ))
				{
					snprintf(Selected_tmp, sizeof(Selected_tmp), COEFF_DIR"/%s", video_get_scaler_coeff(vfilter_type, 0));
					if (!FileExists(Selected_tmp)) snprintf(Selected_tmp, sizeof(Selected_tmp), COEFF_DIR);
					SelectFile(Selected_tmp, 0, SCANO_DIR | SCANO_TXT, MENU_COEFF_FILE_SELECTED, parentstate);
				}
				break;

			case 3:
			case 5:
			case 7:
				if (!cfg.direct_video && video_get_scaler_flt(VFILTER_HORZ))
				{
					vfilter_type = (menusub == 3) ? VFILTER_VERT : (menusub == 5) ? VFILTER_SCAN : VFILTER_ILACE;
					video_set_scaler_flt(vfilter_type, video_get_scaler_flt(vfilter_type) ? 0 : 1);
					menustate = parentstate;
				}
				break;

			case 9:
				if (video_get_gamma_en() >= 0) video_set_gamma_en(video_get_gamma_en() ? 0 : 1);
				menustate = parentstate;
				break;

			case 10:
				if (video_get_gamma_en() > 0)
				{
					snprintf(Selected_tmp, sizeof(Selected_tmp), GAMMA_DIR"/%s", video_get_gamma_curve(0));
					if (!FileExists(Selected_tmp)) snprintf(Selected_tmp, sizeof(Selected_tmp), GAMMA_DIR);
					SelectFile(Selected_tmp, 0, SCANO_DIR | SCANO_TXT, MENU_GAMMA_FILE_SELECTED, parentstate);
				}
				break;

			case 11:
				if (video_get_shadow_mask_mode() >= 0) video_set_shadow_mask_mode(video_get_shadow_mask_mode() + 1);
				menustate = parentstate;
				break;

			case 12:
				if (video_get_shadow_mask_mode() > 0)
				{
					snprintf(Selected_tmp, sizeof(Selected_tmp), SMASK_DIR"/%s", video_get_shadow_mask(0));
					if (!FileExists(Selected_tmp)) snprintf(Selected_tmp, sizeof(Selected_tmp), SMASK_DIR);
					SelectFile(Selected_tmp, 0, SCANO_DIR | SCANO_TXT, MENU_SMASK_FILE_SELECTED, parentstate);
				}
				break;

			case 13:
				video_cfg_reset();
				menustate = parentstate;
				break;

			case 14:
				menusub = 7;
				menustate = MENU_COMMON1;
				break;
			}
		}
		break;

	case MENU_DOC_FILE_SELECTED:
		if (cfg.fb_terminal)
		{
			memcpy(Selected_tmp, selPath, sizeof(Selected_tmp));
			static char cmd[1024 * 2];
			const char *path = getFullPath(selPath);
			menustate = MENU_DOC_FILE_SELECTED_2;
			video_chvt(2);
			video_fb_enable(1);
			vga_nag();
			// check file type
			const char *ext = "";
                        if (strlen(path) > 4) ext = path + strlen(path) - 4;
			static char binary[1024*2];
			printf("extension: [%s]\n",ext);
			strcpy(binary,"/media/fat/linux/pdfviewer --cache_size=1");
			if (!strcasecmp(ext,".pdf")) {
				sprintf(binary,"/media/fat/linux/pdfviewer --zoom_to_fit --cache_size=1 \"%s\"",path);
			} else if (!strcasecmp(ext,".txt")) {
				sprintf(binary,"less \"%s\"",path);
			} else if (!strcasecmp(ext+1,".md")) {
				sprintf(binary,"/media/fat/linux/glow --style dark  \"%s\" | less -R",path);
			}

			sprintf(cmd, "#!/bin/bash\nexport LC_ALL=en_US.UTF-8\nexport HOME=/root\nexport LESSKEY=/media/fat/linux/lesskey\n cd $(dirname \"%s\")\n%s \nEXITSTATUS=$? \necho \"Press any key to continue\"\nexit $EXITSTATUS\n", path, binary  );
			printf("CMD [%s]\n",cmd);
			unlink("/tmp/script");
			FileSave("/tmp/script", cmd, strlen(cmd));
			ttypid = fork();
			ttystatus = 0;
			if (!ttypid)
			{
				cpu_set_t set;
				CPU_ZERO(&set);
				CPU_SET(0, &set);
				sched_setaffinity(0, sizeof(set), &set);
				setsid();
				execl("/sbin/agetty", "/sbin/agetty",  "-a", "root", "-l", "/tmp/script", "--nohostname", "-L", "tty2", "linux", NULL);
				exit(1); //should never be reached
			}
		} else {
			menustate = MENU_DOC_NO_FBTERM;
		}

		break;

	case MENU_DOC_FILE_SELECTED_2:
		if (ttypid)
		{
			if (waitpid(ttypid, &ttystatus, WNOHANG) > 0)
			{
				ttypid = 0;
				user_io_osd_key_enable(1);
			}
		}
		else
		{
			if ((WIFEXITED(ttystatus) && !WEXITSTATUS(ttystatus)) || (c & UPSTROKE))
			{
				video_menu_bg(user_io_status_get("[3:1]"));
				video_fb_enable(0);
				menustate = MENU_NONE1;
				menusub = 3;
				OsdClear();
				OsdEnable(DISABLE_KEYBOARD);
			}
		}
		break;

		case MENU_DOC_NO_FBTERM:
			{
				int n = 0;
				menustate = MENU_DOC_NO_FBTERM2;
				OsdSetSize(18);
				OsdSetTitle("Help");
				OsdWrite(n++, "");
				OsdWrite(n++, "");
				OsdWrite(n++, "");
				OsdWrite(n++, "");
				OsdWrite(n++, "");
				OsdWrite(n++, "");
				OsdWrite(n++,"        Help requires");
				OsdWrite(n++,"        fb_terminal=1");
				for (; n < OsdGetSize(); n++) OsdWrite(n);
				MenuWrite(n, STD_EXIT, true, 0);
			}
		break;

		case MENU_DOC_NO_FBTERM2:
			if (select)
			{
				menustate = MENU_NONE1;
				menusub = 3;
			}
		break;


	case MENU_ARCADE_DIP1:
		helptext_idx = 0;
		menumask = 0;
		OsdSetTitle("DIP Switches");
		menustate = MENU_ARCADE_DIP2;
		parentstate = MENU_ARCADE_DIP1;

		while (1)
		{
			int entry = 0;
			if (!menusub) firstmenu = 0;

			adjvisible = 0;
			uint32_t selentry = 0;
			menumask = 0;

			sw_struct *sw = arcade_sw();

			int n = (sw->dip_num < OsdGetSize() - 1) ? (OsdGetSize() - 1 - sw->dip_num) / 2 : 0;
			for (; entry < n; entry++) MenuWrite(entry);

			for (int i = 0; i < sw->dip_num; i++)
			{
				uint64_t status = sw->dip_cur & sw->dip[i].mask;
				int m = 0;
				for (int n = 0; n < sw->dip[i].num; n++)
				{
					if (status == sw->dip[i].val[n])
					{
						m = n;
						break;
					}
				}

				char l = strlen(sw->dip[i].id[m]);
				s[0] = ' ';
				strcpy(s + 1, sw->dip[i].name);

				char *end = s + strlen(s) - 1;
				while ((end > s + 1) && (*end == ' ')) end--;
				*(end + 1) = 0;

				strcat(s, ":");
				l = 28 - l - strlen(s);
				while (l--) strcat(s, " ");

				strcat(s, sw->dip[i].id[m]);

				MenuWrite(entry, s, menusub == selentry);

				menumask = (menumask << 1) | 1;
				entry++;
				selentry++;
			};

			for (; entry < OsdGetSize() - 1; entry++) MenuWrite(entry, "", 0, 0);

			MenuWrite(entry, "       Reset to apply", menusub == selentry);
			menusub_last = selentry;
			menumask = (menumask << 1) | 1;

			if (!adjvisible) break;
			firstmenu += adjvisible;
		}
		break;

	case MENU_ARCADE_DIP2:
		if (menu || left)
		{
			menustate = MENU_GENERIC_MAIN1;
			menusub = dip_submenu;
			arcade_sw_save();
		}

		if (select)
		{
			if (menusub == menusub_last)
			{
				arcade_sw_save();
				user_io_status_set("[0]", 1);
				user_io_status_set("[0]", 0);
				menustate = MENU_NONE1;
			}
			else
			{
				sw_struct *sw = arcade_sw();
				uint64_t status = sw->dip_cur & sw->dip[menusub].mask;
				int m = 0;
				for (int n = 0; n < sw->dip[menusub].num; n++)
				{
					if (status == sw->dip[menusub].val[n])
					{
						m = n;
						break;
					}
				}

				m = (m + 1) % sw->dip[menusub].num;
				sw->dip_cur = (sw->dip_cur & ~sw->dip[menusub].mask) | sw->dip[menusub].val[m];
				menustate = MENU_ARCADE_DIP1;
				arcade_sw_send();
			}
		}
		break;

	case MENU_UART1:
		{
			helptext_idx = 0;
			menumask = 0x181;

			OsdSetTitle("UART Mode");
			menustate = MENU_UART2;
			parentstate = MENU_UART1;

			int mode = GetUARTMode();
			int midilink = GetMidiLinkMode();

			m = 0;
			OsdWrite(m++);
			sprintf(s, " Connection:      %s", config_uart_msg[mode]);
			OsdWrite(m++, s, menusub == 0, 0);

			OsdWrite(m++);
			if (mode == 4)
			{
				sprintf(s, " Link:            %s", (midilink == 6) ? "USB Serial" : (midilink == 5) ? "       UDP" : "       TCP");
				OsdWrite(m++, s, menusub == 1);
				menumask |= 2;
			}

			if (mode == 3)
			{
				sprintf(s, " MidiLink:             %s", config_midilink_mode[midilink]);
				OsdWrite(m++, s, menusub == 2);

				if (midilink == 2)
				{
					OsdWrite(m++, " mt32-pi Control          \x16", menusub == 3);
					menumask |= 0x08;
				}
				else if (midilink < 2)
				{
					sprintf(s, " Type:                %s", midilink ? "  MUNT" : "FSYNTH");
					OsdWrite(m++, s, menusub == 3);

					OsdWrite(m++);
					OsdWrite(m++, " Change Soundfont          \x16", menusub == 4, midilink);
					menumask |= 0x18;
				}
				OsdWrite(m++);

				menumask |= 0x4;
			}

			if (mode)
			{
				strcpy(s, " Baud                      \x16");
				sprintf(s + 6, "(%s)", GetUARTbaud_label(GetUARTMode()));
				s[strlen(s)] = ' ';
				OsdWrite(m++, s, menusub == 5, !mode);

				OsdWrite(m++);
				OsdWrite(m++, " Reset UART connection", menusub == 6, mode ? 0 : 1);

				menumask |= 0x60;
			}

			OsdWrite(m++, " Save", menusub == 7);

			for (; m < 15; m++) OsdWrite(m);
			OsdWrite(15, STD_EXIT, menusub == 8);
		}
		break;

	case MENU_UART2:
		if (menu || left)
		{
			menustate = MENU_COMMON1;
			menusub = 6;
			break;
		}

		if (select || minus || plus)
		{
			switch (menusub)
			{
			case 0:
				menusub = GetUARTMode();
				menustate = MENU_UART3;
				break;

			case 1:
				{
					int mode = GetUARTMode();
					int midilink = GetMidiLinkMode();
					SetUARTMode(0);
					if (minus)
					{
						if (midilink <= 4) midilink = 6;
						else midilink--;
					}
					else
					{
						if (midilink >= 6) midilink = 4;
						else midilink++;
					}
					SetMidiLinkMode(midilink);
					SetUARTMode(mode);
					menustate = MENU_UART1;
				}
				break;

			case 2:
				{
					int mode = GetUARTMode();
					int midilink = GetMidiLinkMode();
					SetUARTMode(0);

					if (minus)
					{
						if (midilink < 2 || midilink > 3) midilink = 3;
						else if (midilink == 3)
						{
							struct stat filestat;
							midilink = (!stat("/dev/midi1", &filestat) || !stat("/dev/ttyUSB0", &filestat)) ? 2 : 0;
						}
						else midilink = 0;
					}
					else
					{
						if (midilink < 2)
						{
							struct stat filestat;
							midilink = (!stat("/dev/midi1", &filestat) || !stat("/dev/ttyUSB0", &filestat)) ? 2 : 3;
						}
						else if (midilink == 2) midilink = 3;
						else midilink = 0;
					}

					SetMidiLinkMode(midilink);
					SetUARTMode(mode);
					menustate = MENU_UART1;
				}
				break;

			case 3:
				{
					int mode = GetUARTMode();
					int midilink = GetMidiLinkMode();

					if (mode == 3 && midilink == 2)
					{
						menusub = 0;
						menustate = MENU_MT32PI_CTRL1;
					}
					else
					{
						SetUARTMode(0);
						SetMidiLinkMode(midilink ? 0 : 1);
						SetUARTMode(mode);
						menustate = MENU_UART1;
					}
				}
				break;

			case 4:
				if(select && GetMidiLinkMode() == 0)
				{
					sprintf(Selected_tmp, GetMidiLinkSoundfont());
					SelectFile(Selected_tmp, "SF2", SCANO_DIR | SCANO_TXT, MENU_SFONT_FILE_SELECTED, MENU_UART1);
				}
				break;

			case 5:
				if (select)
				{
					menustate = MENU_BAUD1;
					menusub = GetUARTbaud_idx(GetUARTMode());
				}
				break;

			case 6:
				if (select)
				{
					ResetUART();
					menustate = MENU_COMMON1;
					menusub = 6;
				}
				break;

			case 7:
				if (select)
				{
					int mode = GetUARTMode() | (GetMidiLinkMode() << 8);
					sprintf(s, "uartmode.%s", user_io_get_core_name());
					FileSaveConfig(s, &mode, 4);
					uint32_t speeds[3];
					speeds[0] = GetUARTbaud(1);
					speeds[1] = GetUARTbaud(3);
					speeds[2] = GetUARTbaud(4);
					sprintf(s, "uartspeed.%s", user_io_get_core_name());
					FileSaveConfig(s, speeds, sizeof(speeds));
					mt32pi_usb_save_synth();
					menustate = MENU_COMMON1;
					menusub = 6;
				}
				break;

			default:
				menustate = MENU_NONE1;
				break;
			}
		}
		break;


	case MENU_MT32PI_CTRL1:
		{
			static const char *synth_names[] =
			{
				"Munt",
				"FluidSynth",
				"Nuked-SC55",
				"Nuked-MT32"
			};

			static const char *rom_names[] =
			{
				"MT-32 Old",
				"MT-32 New",
				"CM-32L"
			};

			helptext_idx = 0;

			menumask = 0x41; // USB Control and Back
			if (mt32pi_usb_enabled)
			{
				menumask |= 0x32; // Synth, stereo and reboot
				if (mt32pi_usb_synth == 0) menumask |= 0x04;
				if (mt32pi_usb_synth == 1) menumask |= 0x08;
			}

			OsdSetTitle("mt32-pi Control");
			menustate = MENU_MT32PI_CTRL2;
			parentstate = MENU_MT32PI_CTRL1;

			m = 0;
			OsdWrite(m++);

			sprintf(s, " USB Control:         %s", mt32pi_usb_enabled ? "On" : "Off");
			OsdWrite(m++, s, menusub == 0);

			sprintf(s, " Synthesizer:   %s",
				mt32pi_usb_synth < 4 ? synth_names[mt32pi_usb_synth] : "Not set");
			OsdWrite(m++, s, menusub == 1, !mt32pi_usb_enabled);

			sprintf(s, " Munt ROM:      %s",
				rom_names[mt32pi_rom]);
			OsdWrite(m++, s, menusub == 2,
				!mt32pi_usb_enabled || mt32pi_usb_synth != 0);

			sprintf(s, " SoundFont:          %02X",
				mt32pi_soundfont);
			OsdWrite(m++, s, menusub == 3,
				!mt32pi_usb_enabled || mt32pi_usb_synth != 1);

			sprintf(s, " Reversed Stereo:    %s",
				mt32pi_reversed_stereo ? "On" : "Off");
			OsdWrite(m++, s, menusub == 4, !mt32pi_usb_enabled);

			OsdWrite(m++);
			OsdWrite(m++, " Reboot mt32-pi", menusub == 5, !mt32pi_usb_enabled);

			while (m < 15) OsdWrite(m++);
			OsdWrite(15, STD_BACK, menusub == 6);
		}
		break;

	case MENU_MT32PI_CTRL2:
		if (menu || back || (select && menusub == 6))
		{
			menusub = 3;
			menustate = MENU_UART1;
		}
		else if (select && menusub == 0)
		{
			mt32pi_usb_set_enabled(!mt32pi_usb_enabled);
			menustate = MENU_MT32PI_CTRL1;
		}
		else if (mt32pi_usb_enabled && GetUARTMode() == 3 &&
		         GetMidiLinkMode() == 2 && (select || plus || minus))
		{
			switch (menusub)
			{
			case 1:
				mt32pi_usb_select_synth(minus);


				menustate = MENU_MT32PI_CTRL1;
				break;

			case 2:
				if (mt32pi_usb_synth == 0)
				{
					if (minus)
					{
						mt32pi_rom =
							mt32pi_rom ?
							mt32pi_rom - 1 : 2;
					}
					else
					{
						mt32pi_rom =
							(mt32pi_rom + 1) % 3;
					}

					snprintf(s, sizeof(s),
						"/sbin/mlinkutil SYSEX "
						"F0 7D 01 %02X F7",
						mt32pi_rom);
					system(s);
				}

				menustate = MENU_MT32PI_CTRL1;
				break;

			case 3:
				if (mt32pi_usb_synth == 1)
				{
					if (minus)
						mt32pi_soundfont--;
					else
						mt32pi_soundfont++;

					snprintf(s, sizeof(s),
						"/sbin/mlinkutil SYSEX "
						"F0 7D 02 %02X F7",
						mt32pi_soundfont);
					system(s);
				}

				menustate = MENU_MT32PI_CTRL1;
				break;

			case 4:
				mt32pi_reversed_stereo ^= 1;

				snprintf(s, sizeof(s),
					"/sbin/mlinkutil SYSEX "
					"F0 7D 04 %02X F7",
					mt32pi_reversed_stereo);
				system(s);

				menustate = MENU_MT32PI_CTRL1;
				break;

			case 5:
				if (select)
				{
					system("/sbin/mlinkutil "
						"SYSEX F0 7D 00 F7");

					menusub = 3;
					menustate = MENU_UART1;
				}
				break;
			}
		}
		break;

	case MENU_UART3:
        {
            helptext_idx = 0;
            menumask = 0x00;
            OsdSetTitle("UART MODE");
            menustate = MENU_UART4;
            parentstate = MENU_UART3;

            uint32_t max = (sizeof(config_uart_msg) / sizeof(config_uart_msg[0]));
			m = 0;

			int mode = GetUARTMode();

			// UDP uartmode is not selectable through the menu
			bool udp_enabled = mode == 5;
			// SNI is only selectable if playing SNES and snid is present
			bool sni_enabled = (mode == 6) || (is_snes() && FileExists("/media/fat/snid"));

			uint32_t skipped = !udp_enabled + !sni_enabled;;

            for (uint32_t i = 0; i < 15; i++)
            {
				// Skip drawing unselectable entries
				while ((!udp_enabled && m == 5) || (!sni_enabled && m == 6))
				{
					m++;
				}
				if((i >= (14-(max-skipped))/2) && (m < max))
                {
                    menumask |= 1 << m;
                    const char * uart_msg = config_uart_msg[m];
                    while (*uart_msg == ' ') {uart_msg++;}//skip spaces
                    sprintf(s, "         %s", uart_msg);
                    OsdWrite(i, s, menusub == m, 0);
					m++;
                }
				else
				{
					OsdWrite(i);
				}
            }
            menumask |= 0x10000;
            OsdWrite(15, STD_EXIT, menusub == 16);
        }
        break;

    case MENU_UART4:
        {
			if (menu)
			{
				menustate = MENU_UART1;
				menusub = 0;
			}
			else if (select)
			{
				if (menusub != 16)
				{
					uint32_t max = (sizeof(config_uart_msg) / sizeof(config_uart_msg[0]));
					if (menusub < max)
					{
						int midilink = GetMidiLinkMode();
						if (menusub == 4) midilink = (midilink == 2) ? 6 : 4;
						if (menusub == 3) midilink = (midilink == 6) ? 2 : (midilink > 3) ? 0 : midilink;
						SetMidiLinkMode(midilink);
						SetUARTMode(menusub);
					}
				}
				menustate = MENU_UART1;
				menusub = 0;
			}
		}
		break;

	case MENU_SFONT_FILE_SELECTED:
		{
			printf("MENU_SFONT_FILE_SELECTED --> '%s'\n", selPath);
			snprintf(Selected_tmp, sizeof(Selected_tmp), "/sbin/mlinkutil FSSFONT /media/fat/\"%s\"", selPath);
			system(Selected_tmp);
			AdjustDirectory(selPath);
			// MENU_FILE_SELECT1 to file select OSD
			menustate = MENU_UART1; //MENU_FILE_SELECT1;
		}
		break;

	case MENU_BAUD1:
		{
			helptext_idx = 0;
			OsdSetTitle("UART Baud Rate");
			menustate = MENU_BAUD2;
			parentstate = MENU_BAUD1;

			m = 0;
			menumask = 0;
			int mode = GetUARTMode();
			const uint32_t *bauds = GetUARTbauds(mode);
			for (uint32_t i = 0; i < 13; i++)
			{
				if (!bauds[i]) break;
				menumask |= 1 << i;
				m = i;
			}

			uint32_t start = (16 - m)/2;
			uint32_t k = 0;
			while (k < start) OsdWrite(k++);

			for (uint32_t i = 0; i < 13; i++)
			{
				if (!bauds[i]) break;

				sprintf(s, " %s", GetUARTbaud_label(mode, i));
				OsdWrite(k++, s, menusub == i, 0);
			}

			while (k < 15) OsdWrite(k++);
			m++;
			menumask |= 1 << m;
			OsdWrite(15, STD_EXIT, menusub == m);
		}
		break;

	case MENU_BAUD2:
		{
			if (menu)
			{
				menustate = MENU_UART1;
				menusub = 5;
				break;
			}
			else if (select)
			{
				const uint32_t *bauds = GetUARTbauds(GetUARTMode());
				for (uint32_t i = 0; i < 13; i++)
				{
					if (!bauds[i]) break;
					if (menusub == i)
					{
						ValidateUARTbaud(GetUARTMode(), bauds[i]);
						if (GetUARTMode() >= 3)
						{
							sprintf(s, "/sbin/mlinkutil BAUD %d", GetUARTbaud(GetUARTMode()));
							system(s);
						}
						else
						{
							int mode = GetUARTMode();
							SetUARTMode(0);
							SetUARTMode(mode);
						}
					}
				}
				menusub = 5;
				menustate = MENU_UART1;
			}
		}
		break;

	case MENU_AFILTER_FILE_SELECTED:
		{
			char *p = strcasestr(selPath, AFILTER_DIR"/");
			if (!p) audio_set_filter(selPath);
			else
			{
				p += strlen(AFILTER_DIR);
				while (*p == '/') p++;
				audio_set_filter(p);
			}
			menustate = MENU_COMMON1;
		}
		break;

	case MENU_COEFF_FILE_SELECTED:
		{
			char *p = strcasestr(selPath, COEFF_DIR"/");
			if (!p) video_set_scaler_coeff(vfilter_type, selPath);
			else
			{
				p += strlen(COEFF_DIR);
				while (*p == '/') p++;
				video_set_scaler_coeff(vfilter_type, p);
			}
			menustate = MENU_VIDEOPROC1;
		}
		break;

	case MENU_GAMMA_FILE_SELECTED:
		{
			char *p = strcasestr(selPath, GAMMA_DIR"/");
			if (!p) video_set_gamma_curve(selPath);
			else
			{
				p += strlen(GAMMA_DIR);
				while (*p == '/') p++;
				video_set_gamma_curve(p);
			}
			menustate = MENU_VIDEOPROC1;
		}
		break;

	case MENU_SMASK_FILE_SELECTED:
		{
			char *p = strcasestr(selPath, SMASK_DIR"/");
			if (!p) video_set_shadow_mask(selPath);
			else
			{
				p += strlen(SMASK_DIR);
				while (*p == '/') p++;
				video_set_shadow_mask(p);
			}
			menustate = MENU_VIDEOPROC1;
		}
		break;

	case MENU_PRESET_FILE_SELECTED:
		memcpy(Selected_F[15], selPath, sizeof(Selected_F[15]));
		recent_update(SelectedDir, selPath, SelectedLabel, 15);
		video_loadPreset(selPath, true);
		menustate = MENU_VIDEOPROC1;
		break;

	case MENU_MISC1:
		OsdSetSize(16);
		helptext_idx = 0;
		menumask = 0xF;
		menustate = MENU_MISC2;
		sysinfo_timer = 0; // force refresh
		OsdSetTitle("Misc. Options", OSD_ARROW_RIGHT);

		if (parentstate != MENU_MISC1)
		{
			for (int i = 0; i < OsdGetSize() - 1; i++) OsdWrite(i, "", 0, 0);
			menusub = ini_keep_sub ? 0 : 3;
			ini_keep_sub = 0;
		}
		parentstate = MENU_MISC1;

		OsdWrite(1, "         Information");

		snprintf(s, 28, " Config: %s", ini_display_name(altcfg()));
		for (int i = strlen(s); i < 27; i++) s[i] = ' ';
		s[27] = 0x16;
		s[28] = 0;
		OsdWrite(10, s, menusub == 0);

		m = get_core_volume();
		{
			strcpy(s, "     Core Volume: ");
			if (audio_filter_en() >= 0) s[4] = 0x1b;
			memset(s + strlen(s), 0, 11);
			char *bar = s + strlen(s);
			memset(bar, 0x8C, 8);
			memset(bar, 0x7f, 8 - (m & 7));
			if (m & 0x60) bar[8] = '+';
			if (m & 0x40) bar[9] = '+';
		}
		OsdWrite(12, s, menusub == 1);

		old_volume = get_volume();
		strcpy(s, "   Global Volume: ");
		if (old_volume & 0x10)
		{
			strcat(s, "< Mute >");
		}
		else
		{
			memset(s+strlen(s), 0, 10);
			char *bar = s + strlen(s);
			int vol = (audio_filter_en() < 0) ? get_core_volume() : 0;
			memset(bar, 0x8C, 8 - vol);
			memset(bar, 0x7f, 8 - vol - old_volume);
		}
		OsdWrite(13, s, menusub == 2);

		OsdWrite(15, STD_EXIT, menusub == 3, 0, OSD_ARROW_RIGHT);
		break;

	case MENU_INI_LIST1:
		helptext_idx = 0;
		menumask = 0;
		OsdSetTitle("Config");
		ini_list_print();
		menustate = MENU_INI_LIST2;
		parentstate = menustate;
		break;

	case MENU_INI_LIST2:
		if (menu)
		{
			ini_keep_sub = 1;
			menustate = MENU_MISC1;
			break;
		}

		if (select)
		{
			if (ini_list_num) user_io_set_ini(ini_list[ini_list_sel]);
			break;
		}

		if (up) ini_list_move(-1);
		else if (down) ini_list_move(1);
		else if (c == KEY_PAGEUP || left) ini_list_move(-OsdGetSize());
		else if (c == KEY_PAGEDOWN || right) ini_list_move(OsdGetSize());
		else if (c == KEY_HOME) ini_list_move(-ini_list_num);
		else if (c == KEY_END) ini_list_move(ini_list_num);
		else break;

		menustate = MENU_INI_LIST1;
		break;

	case MENU_MISC2:
		printSysInfo();
		if ((select && menusub == 3) || menu)
		{
			menustate = MENU_NONE1;
			break;
		}
		else if (menusub == 0 && select)
		{
			ini_list_init();
			menustate = MENU_INI_LIST1;
		}
		else if(menusub == 1 && (right || left || minus || plus))
		{
			set_core_volume((right || plus) ? 1 : -1);
			menustate = MENU_MISC1;
		}
		else if (menusub == 2 && (right || left || minus || plus || select))
		{
			set_volume((right || plus) ? 1 : (left || minus) ? -1 : 0);
			menustate = MENU_MISC1;
		}
		else if (right)
		{
			// go back to core requesting this menu
			switch (user_io_core_type())
			{
			case CORE_TYPE_8BIT:
				if (is_menu())
				{
					menusub = MENU_SYSTEM_SUB_HELP;
					menustate = MENU_SYSTEM1;
				}
				else if (is_minimig())
				{
					menusub = 0;
					menustate = MENU_MINIMIG_MAIN1;
				}
				else if (is_archie())
				{
					menusub = 0;
					menustate = MENU_ARCHIE_MAIN1;
				}
				else if (is_st())
				{
					menusub = 0;
					menustate = MENU_ST_MAIN1;
				}
				else
				{
					menusub = 0;
					menustate = MENU_GENERIC_MAIN1;
				}
				break;
			}
		}

		m = get_volume();
		if (old_volume != m)
		{
			old_volume = m;
			menustate = MENU_MISC1;
		}
		break;

	case MENU_JOYRESET:
		if (get_map_type() == 3)
		{
			OsdWrite(3);
			OsdWrite(4, "       Reset to default");
			OsdWrite(5);
			menustate = MENU_JOYRESET2;
			break;
		}
		pause_map_setting(1);
		for (int i = 0; i < OsdGetSize(); i++) OsdWrite(i);
		m = 6;
		menumask = 3;
		OsdWrite(m++, "    Reset saved mapping?");
		OsdWrite(m++, "           No", menusub == 0);
		OsdWrite(m++, "           Yes", menusub == 1);
		OsdWrite(m++, "     A/Enter to confirm");
		parentstate = menustate;
		menustate = MENU_JOYRESET1;
		break;

	case MENU_JOYRESET1:
		if (menu || back || (select && !menusub))
		{
			pause_map_setting(0);
			menustate = MENU_JOYDIGMAP;
		}
		else if (select)
		{
			finish_map_setting(2);
			menustate = MENU_COMMON1;
			menusub = 1;
		}
		break;

	case MENU_JOYRESET2:
		if (!user_io_user_button())
		{
			finish_map_setting(2);
			menustate = MENU_COMMON1;
			menusub = 1;
		}
		break;

	case MENU_JOYDIGMAP:
		helptext_idx = 0;
		menumask = 1;
		OsdSetTitle("Define buttons", 0);
		menustate = MENU_JOYDIGMAP1;
		parentstate = MENU_JOYDIGMAP;
		flash_timer = 0;
		flash_state = 0;
		for (int i = 0; i < OsdGetSize(); i++) OsdWrite(i);
		joymap_rows_valid = 0;
		joymap_name[0] = 0;
		if (is_menu())
		{
			OsdWrite(7, "      Esc/OSD \x16 Cancel");
			OsdWrite(8, "        Enter \x16 Finish");
		}
		else
		{
			OsdWrite(9, " Esc/OSD/Hold Select \x16 Cancel");
			OsdWrite(10, "   Enter/Hold Start \x16 Finish");
		}
		break;

	case MENU_JOYDIGMAP1:
		{
			int show_combo_hint = 0;
			int save_now = finish;
			char id_line[64] = { 0 };
			const char *subtitle = 0;
			const char *map_hold_feedback = get_map_hold_feedback();
			const int show_nav_hold = is_map_nav_hold_feedback(map_hold_feedback);
			char info_line[32] = { 0 };
			const int gamepad_session = is_menu() && joy_bcount && !get_menu_mouse_map();
			const int show_gamepad = gamepad_session && get_map_button() <= SYS_MAP_POS_OSD + 2;
			if (get_map_clear())
			{
				joymap_write_row(2);
				joymap_write_row(3, "          Clearing");
				if (!get_map_set()) joymap_first = 1;
				break;
			}

			if (get_map_cancel())
			{
				joymap_write_row(2);
				joymap_write_row(3, "          Canceling");
				break;
			}

			if (back && step_back_map_setting())
			{
				back = 0;
				save_now = 0;
			}

			const char* p = 0;
			if (get_map_button() < 0)
			{
				const char *pa = joy_ana_map[get_map_button() + 6];
				s[0] = 0;
				int len = (30 - (int)strlen(pa)) / 2;
				while (len > 0)
				{
					strcat(s, " ");
					len--;
				}
				strcat(s, pa);
			}
			else if (get_map_button() < DPAD_NAMES)
			{
				p = joy_button_map[get_map_button()];
			}
			else if (joy_bcount)
			{
				p = joy_bnames[get_map_button() - DPAD_NAMES];
				if (is_menu())
				{
					if (!get_menu_mouse_map())
					{
						if (!get_map_type()) joy_bcount = SYS_MAP_KEYBOARD_BUTTON_COUNT;
						if (get_map_button() == SYS_MAP_POS_OSD)
						{
							p = joy_button_map[DPAD_BUTTON_NAMES + get_map_type()];
							if (get_map_type()) show_combo_hint = 1;
						}
					}
				}
			}
			else
			{
				p = (get_map_button() < DPAD_BUTTON_NAMES) ? joy_button_map[get_map_button()] : joy_button_map[DPAD_BUTTON_NAMES + get_map_type()];
			}

			char nav_hold_bar[32];
			if (show_nav_hold)
			{
				show_combo_hint = 0;
				const int nav_hold = get_map_hold_progress();
				if (nav_hold >= 0)
				{
					snprintf(nav_hold_bar, sizeof(nav_hold_bar), "%s ", !strcmp(map_hold_feedback, "Skip/Unmap") ? "Skip" :
						!strcmp(map_hold_feedback, "Previous") ? "Prev" : map_hold_feedback);
					progress_boxes(nav_hold_bar + strlen(nav_hold_bar), 16, nav_hold, 100);
					subtitle = nav_hold_bar;
				}
			}

			char trigger_bar[32];
			const int trigger_level = get_map_trigger_level();
			if (!subtitle && !show_nav_hold && trigger_level >= 0)
			{
				strcpy(trigger_bar, "Analog ");
				progress_boxes(trigger_bar + 7, 16, trigger_level, 255);
				subtitle = trigger_bar;
			}

			char osd_hold_bar[32];
			const int osd_hold = show_combo_hint ? get_map_osd_hold() : -1;
			if (!subtitle && osd_hold >= 100)
			{
				subtitle = "Menu: hold 1s";
			}
			else if (!subtitle && osd_hold >= 15)
			{
				strcpy(osd_hold_bar, "Hold ");
				progress_boxes(osd_hold_bar + 5, 16, osd_hold, 100);
				subtitle = osd_hold_bar;
			}

			if (get_map_button() >= 0)
			{
				s[0] = 0;
				int len = (30 - (strlen(p) + 7)) / 2;
				while (len > 0)
				{
					strcat(s, " ");
					len--;
				}

				strcat(s, "Press: ");
				strcat(s, p);
			}

			if (get_map_vid() || get_map_pid())
			{
				char id_text[48];
				sprintf(id_text, "%s ID: %04x:%04x", get_map_type() ? "Joypad" : "Keyboard", get_map_vid(), get_map_pid());
				int len = (30 - (int)strlen(id_text)) / 2;
				while (len-- > 0) strcat(id_line, " ");
				strcat(id_line, id_text);
			}

			if (subtitle)
			{
				int len = (30 - (int)strlen(subtitle)) / 2;
				while (len-- > 0) strcat(info_line, " ");
				strcat(info_line, subtitle);
			}
			else if (show_combo_hint)
			{
				strcpy(info_line, " Tap, 2-btn combo or hold 1s");
			}

			if (show_gamepad)
			{
				const char *name = get_map_type() ? get_map_gcdb_name() : "";
				if (strcmp(joymap_name, name))
				{
					snprintf(joymap_name, sizeof(joymap_name), "%s", name);
					ScrollReset();
				}
				char name_line[64] = { 0 };
				for (int len = (30 - (int)strlen(joymap_name)) / 2; len > 0; len--) strcat(name_line, " ");
				strncat(name_line, joymap_name, 29);
				joymap_write_row(0, name_line);
				joymap_scroll_name();
				joymap_write_row(1, id_line);
				joymap_write_row(2, info_line);
				joymap_write_row(3, s);
				const int keyboard = !get_map_type();
				const int menu_prompt = get_map_button() == SYS_MAP_POS_OSD;
				const int dpad_test = get_map_button() < -4;
				joymap_write_row(12, dpad_test ? "   Space/User \x16 Skip" : keyboard ? "         User \x16 Skip" :
					menu_prompt ? "   Space/User \x16 Skip" : " Space/User/Hold Right \x16 Skip");
				joymap_write_row(13, keyboard ? "" : (menu_prompt || dpad_test) ? "    Backspace \x16 Prev" : " Backspace/Hold Left \x16 Prev");
				const int no_holds = keyboard || menu_prompt || dpad_test;
				joymap_write_row(14, no_holds ? "      Esc/OSD \x16 Cancel" : " Esc/OSD/Hold Select \x16 Cancel");
				joymap_write_row(15, no_holds ? "        Enter \x16 Finish" : "   Enter/Hold Start \x16 Finish");
			}
			else if (!gamepad_session)
			{
				joymap_write_row(1, id_line);
				joymap_write_row(2, info_line);
				joymap_write_row(3, s);
				joymap_write_row(4);
				const int hints = (get_map_vid() || get_map_pid()) && (get_map_button() > 0 || !joymap_first);
				const int pad_core = get_map_type() == 1 && !is_menu();
				joymap_write_row(5, !hints ? ((get_map_vid() || get_map_pid()) ? "" : "   Space/User \x16 Skip") : !get_map_type() ? "         User \x16 Skip" :
					is_menu() ? "   Space/User \x16 Skip" : " Space/User/Hold Right \x16 Skip");
				joymap_write_row(6, (!hints || !get_map_type()) ? "" : pad_core ? " Backspace/Hold Left \x16 Prev" : "    Backspace \x16 Prev");
			}

			if (show_gamepad)
			{
				if (!flash_timer || CheckTimer(flash_timer))
				{
					flash_timer = GetTimer(100);
					uint32_t controls = (get_map_button() == SYS_MAP_POS_OSD && !get_map_type()) ? 0 :
						joymap_pad_controls_for_pos(get_map_button());
					if (get_map_button() == SYS_MAP_POS_OSD)
					{
						int first, second;
						get_map_osd_positions(&first, &second);
						if (first >= 0 || second >= 0)
							controls = (first >= 0 ? joymap_pad_controls_for_pos(first) : 0) |
								(second >= 0 ? joymap_pad_controls_for_pos(second) : 0);
					}
					joymap_draw_pad(flash_state ? controls : 0);
					flash_state = !flash_state;
				}
			}
			if (get_map_vid() || get_map_pid())
			{
				if (!is_menu() && get_map_type() && !has_default_map() && !get_map_set())
				{
					for (int i = 0; i < OsdGetSize(); i++) OsdWrite(i);
					OsdWrite(6, "   You need to define this");
					OsdWrite(7, " joystick in Menu core first");
					OsdWrite(9, "      Press ESC/Enter");
					finish_map_setting(1);
					menustate = MENU_JOYDIGMAP2;
				}
				else
				{
					if (get_map_button() > 0 || !joymap_first)
					{
						if (!get_map_type() && !show_gamepad) OsdWrite(is_menu() ? 8 : 10);
					}
					if (!is_menu())
					{
						joymap_write_row(7, "          F12 \x16 Clear all");
						joymap_write_row(8, "    Hold User \x16 Reset mapping");
						joymap_write_row(9, get_map_type() ? " Esc/OSD/Hold Select \x16 Cancel" : "      Esc/OSD \x16 Cancel");
					}
				}
			}

			const int existing = pause_map_for_existing_map();
			if (existing)
			{
				joymap_saved_map = existing == 2;
				menustate = MENU_JOYKEEP;
				menusub = 0;
				break;
			}

			if (!is_menu() && (get_map_button() >= (joy_bcount ? joy_bcount + 4 : 8) || (save_now && get_map_vid() && get_map_pid())) && joymap_first && get_map_type())
			{
				finish_map_setting(0);
				joymap_confirm_armed = 1;
				menustate = MENU_JOYDIGMAP3;
				menusub = 0;
			}
			else if ((save_now && get_map_dev() >= 0) || menu || hold_finish || get_map_button() >= (joy_bcount ? joy_bcount + 4 : 8))
			{
				if (is_menu() && !menu && !save_now && get_map_type() == 1 && !get_menu_mouse_map() && get_map_dev() >= 0)
				{
					confirm_map_setting();
					menustate = MENU_JOYSAVE;
				}
				else
				{
					finish_map_setting(menu);
					if (is_menu())
					{
						menustate = MENU_SYSTEM1;
						menusub = get_menu_mouse_map() ? 3 : 2;
					}
					else
					{
						menustate = MENU_COMMON1;
						menusub = 2;
					}
				}
			}
		}
		break;

	case MENU_JOYSAVE:
		menumask = 0;
		joymap_write_row(2);
		joymap_write_row(3, "        Save mapping?");
		joymap_write_row(12, "    OK/Start/Enter \x16 Save");
		joymap_write_row(13, "      Back/Esc \x16 Cancel");
		joymap_write_row(14);
		joymap_write_row(15);
		joymap_draw_pad(0);
		menustate = MENU_JOYSAVE1;
		break;

	case MENU_JOYSAVE1:
		{
			joymap_scroll_name();
			const int confirm = get_map_confirm();
			if (confirm || select || menu)
			{
				joymap_saved = confirm > 0 || (select && confirm >= 0);
				joymap_saved_controls = joymap_saved ? joymap_pad_controls_for_map(get_map_values()) : 0;
				finish_map_setting(joymap_saved ? 0 : 1);
				menustate = MENU_JOYSAVE2;
			}
		}
		break;

	case MENU_JOYSAVE2:
		joymap_write_row(3, joymap_saved ? "        Mapping saved" : "      Mapping discarded");
		joymap_write_row(12);
		joymap_write_row(13);
		joymap_status_timer = GetTimer(2000);
		joymap_blink_timer = GetTimer(250);
		joymap_blink_on = 1;
		joymap_draw_pad(joymap_saved_controls);
		menustate = MENU_JOYSAVE3;
		break;

	case MENU_JOYSAVE3:
		joymap_scroll_name();
		if (CheckTimer(joymap_status_timer) || select || menu || back)
		{
			menustate = MENU_SYSTEM1;
			menusub = 2;
		}
		else if (joymap_saved_controls && CheckTimer(joymap_blink_timer))
		{
			joymap_blink_timer = GetTimer(250);
			joymap_blink_on = !joymap_blink_on;
			joymap_draw_pad(joymap_blink_on ? joymap_saved_controls : 0);
		}
		break;

	case MENU_JOYKEEP:
		for (int i = 2; i < OsdGetSize(); i++) OsdWrite(i);
		menumask = 1 | (is_menu() ? 2 : 0) | 4 | (joymap_saved_map ? 8 : 0);
		if (joymap_saved_map)
		{
			OsdWrite(3, "     Saved mapping found");
			OsdWrite(5, is_menu() ? "  Change it, or delete it to" : " Delete it to go back to the");
			OsdWrite(6, !is_menu() ? "      automatic mapping." : joymap_name[0] ? " go back to gamecontrollerdb." : "   go back to the defaults.");
			m = 8;
		}
		else
		{
			OsdWrite(3, "  Mapped by gamecontrollerdb");
			OsdWrite(5, " This pad should work as is.");
			if (is_menu())
			{
				OsdWrite(6, " Most people keep it or only");
				OsdWrite(7, "  change Menu, OK and Back.");
				OsdWrite(8, "Remap all only if it's wrong.");
				m = 10;
			}
			else
			{
				OsdWrite(6, "  Remap only if it's wrong.");
				m = 8;
			}
		}
		OsdWrite(m++, "      Keep this mapping", menusub == 0);
		if (is_menu()) OsdWrite(m++, "   Change Menu, OK and Back", menusub == 1);
		OsdWrite(m++, "      Remap all buttons", menusub == 2);
		if (joymap_saved_map) OsdWrite(m++, "     Delete saved mapping", menusub == 3);
		OsdWrite(m + 1, "     A/Enter to confirm");
		parentstate = menustate;
		menustate = MENU_JOYKEEP1;
		break;

	case MENU_JOYKEEP1:
		joymap_scroll_name();
		if (select && menusub == 3)
		{
			finish_map_setting(2);
			menumask = 0;
			for (int i = 2; i < OsdGetSize(); i++) OsdWrite(i);
			OsdWrite(3, "       Mapping deleted");
			joymap_status_timer = GetTimer(2000);
			menustate = MENU_JOYKEEP2;
		}
		else if (menu || back || (select && !menusub))
		{
			finish_map_setting(1);
			joymap_system_return(MENU_SYSTEM_SUB_JOYPAD_MAP, 2);
		}
		else if (select)
		{
			if (menusub == 1) map_menu_buttons_only();
			pause_map_setting(0);
			menustate = MENU_JOYDIGMAP;
		}
		break;

	case MENU_JOYKEEP2:
		joymap_scroll_name();
		if (CheckTimer(joymap_status_timer) || select || menu || back) joymap_system_return(MENU_SYSTEM_SUB_JOYPAD_MAP, 2);
		break;

	case MENU_JOYPICK:
		helptext_idx = 0;
		menumask = 0;
		OsdSetTitle("Reset buttons", 0);
		for (int i = 0; i < OsdGetSize(); i++) OsdWrite(i);
		OsdWrite(6, "   Press a button on the");
		OsdWrite(7, "    controller to reset");
		OsdWrite(9, "         Esc \x16 Cancel");
		menustate = MENU_JOYPICK1;
		break;

	case MENU_JOYPICK1:
		if (menu || back)
		{
			finish_map_setting(1);
			joymap_system_return(MENU_SYSTEM_SUB_JOYPAD_RESET, 5);
		}
		else if (get_map_dev() < 0)
		{
			if (get_map_button() != (is_menu() ? -6 : 0)) start_map_setting(get_map_count());
		}
		else
		{
			const char *name = get_map_type() ? get_map_gcdb_name() : "";
			char id_text[48];
			snprintf(id_text, sizeof(id_text), "%s ID: %04x:%04x", get_map_type() ? "Joypad" : "Keyboard", get_map_vid(), get_map_pid());
			joymap_pick_name[0] = 0;
			for (int len = (30 - (int)strlen(name)) / 2; len > 0; len--) strcat(joymap_pick_name, " ");
			strncat(joymap_pick_name, name, 29);
			joymap_pick_id[0] = 0;
			for (int len = (30 - (int)strlen(id_text)) / 2; len > 0; len--) strcat(joymap_pick_id, " ");
			strcat(joymap_pick_id, id_text);
			joymap_pick_saved = has_saved_map();
			pause_map_for_prompt();
			menustate = MENU_JOYPICK2;
			menusub = 0;
		}
		break;

	case MENU_JOYPICK2:
		for (int i = 0; i < OsdGetSize(); i++) OsdWrite(i);
		OsdWrite(3, joymap_pick_name);
		OsdWrite(4, joymap_pick_id);
		if (joymap_pick_saved)
		{
			menumask = 3;
			OsdWrite(6, "    Reset saved mapping?");
			OsdWrite(8, "           No", menusub == 0);
			OsdWrite(9, "           Yes", menusub == 1);
			OsdWrite(10, "     A/Enter to confirm");
		}
		else
		{
			menumask = 1;
			OsdWrite(6, "   No saved mapping found");
			OsdWrite(8, "           Back", menusub == 0);
		}
		parentstate = menustate;
		menustate = MENU_JOYPICK3;
		break;

	case MENU_JOYPICK3:
		if (menu || back || (select && !menusub))
		{
			finish_map_setting(1);
			joymap_system_return(MENU_SYSTEM_SUB_JOYPAD_RESET, 5);
		}
		else if (select)
		{
			finish_map_setting(2);
			menumask = 0;
			for (int i = 6; i < OsdGetSize(); i++) OsdWrite(i);
			OsdWrite(6, "        Mapping reset");
			joymap_status_timer = GetTimer(2000);
			menustate = MENU_JOYPICK4;
		}
		break;

	case MENU_JOYPICK4:
		if (CheckTimer(joymap_status_timer) || select || menu || back) joymap_system_return(MENU_SYSTEM_SUB_JOYPAD_RESET, 5);
		break;

	case MENU_JOYDIGMAP2:
		if (select || menu)
		{
			menustate = MENU_COMMON1;
			menusub = 2;
		}
		break;

	case MENU_JOYDIGMAP3:
		for (int i = 0; i < OsdGetSize(); i++) OsdWrite(i);
		m = 6;
		menumask = 3;
		OsdWrite(m++, "    Do you want to setup");
		OsdWrite(m++, "    alternative buttons?");
		OsdWrite(m++, "           No", menusub == 0);
		OsdWrite(m++, "           Yes", menusub == 1);
		OsdWrite(m++, "     A/Enter to confirm");
		parentstate = menustate;
		menustate = MENU_JOYDIGMAP4;
		break;

	case MENU_JOYDIGMAP4:
		if (menu)
		{
			joymap_confirm_armed = 0;
			menustate = MENU_COMMON1;
			menusub = 2;
			break;
		}
		else if (joymap_confirm_armed)
		{
			if (!finish && !select) joymap_confirm_armed = 0;
		}
		else if (finish || select)
		{
			switch (menusub)
			{
			case 0:
				joymap_confirm_armed = 0;
				menustate = MENU_COMMON1;
				menusub = 2;
				break;

			case 1:
				joymap_confirm_armed = 0;
				start_map_setting(joy_bcount ? joy_bcount + 4 : 8, 1);
				menustate = MENU_JOYDIGMAP;
				menusub = 0;
				joymap_first = 0;
				break;
			}
		}
		break;

	case MENU_JOYKBDMAP:
	{
		helptext_idx = 0;
		menumask = 1;
		menustate = MENU_JOYKBDMAP1;
		parentstate = MENU_JOYKBDMAP;

		memset(&abm_edit_map, 0, sizeof(abm_edit_map));
		start_map_setting(3, 0, &abm_edit_map);

		OsdSetTitle("Button/Key remap", 0);
		for (int i = 0; i < 5; i++) OsdWrite(i, "", 0, 0);
		OsdWrite(5, info_top, 0, 0);
		infowrite(6, "Supported mapping:");
		infowrite( 7, "");
		infowrite( 8, " Button(s)/Key(s) -> Key(s)");
		infowrite( 9, "Button(s) -> Button(s)");
		infowrite(10, "");
		if (abm_edit_map.input_codes[0] && abm_edit_map.input_codes[0] <= 256)
		{
			infowrite(11, "    F12 \x16 Advanced ");
			infowrite(12, "  Esc \x16 Clear ");
			infowrite(13, "Enter \x16 Finish ");
		} else {
	    infowrite(11, "     OK-hold \x16 Advanced  ");
		  infowrite(12, "     Menu \x16 Finish ");
		  infowrite(13, "Menu-hold \x16 Clear  ");
		}
		OsdWrite(14, info_bottom, 0, 0);
		OsdWrite(OsdGetSize() - 1, "           Cancel", menusub == 0, 0);
		break;
		}

		case MENU_JOYKBDMAP1:
			{
				int map_clear = get_map_cancel();
				abm_dev_num = get_map_dev();

				if (get_map_finish() || map_clear)
				{
					OsdWrite(1);
					OsdWrite(2,  (map_clear) ? "          Clearing" : "          Finishing");
					OsdWrite(3);
					OsdWrite(OsdGetSize() - 1);
					OsdUpdate();
					finish_map_setting(map_clear);
					menustate = MENU_COMMON1;
					menusub = 3;
					sleep(1);
				} else if (get_map_advance()) {
					menustate = MENU_ADVANCED_MAP_LIST1;
					menusub = 0;
					finish_map_setting(0);
				} else if (get_map_set() == 2) {
					bool is_kbd = abm_edit_map.input_codes[0] && abm_edit_map.input_codes[0] <= 256;
					if (is_kbd)
					{
						OsdWrite(1, "     Press key(s) to map to", 0, 0);
						OsdWrite(2, "        on a keyboard", 0, 0);
					} else {
						OsdWrite(1, "   Press button(s) to map to", 0, 0);
						OsdWrite(2, "        on the same pad", 0, 0);
						OsdWrite(3, "    or key(s) on a keyboard", 0, 0);
					}
					char str[128] = {};
					build_advanced_map_code_str(abm_edit_map.output_codes, sizeof(abm_edit_map.output_codes), str, sizeof(str), 14);
					OsdWrite(is_kbd ? 3 : 4, str, 0, 0);
				} else {
					 char str[128] = {};
					 build_advanced_map_code_str(abm_edit_map.input_codes, sizeof(abm_edit_map.input_codes), str, sizeof(str), 14);
					 OsdWrite(1, "       Press button(s) ", 0, 0);
					 OsdWrite(2, "     or key(s) to change", 0, 0);
					 OsdWrite(3, str, 0, 0);
					 OsdWrite(4, "", 0, 0);
					 OsdWrite(OsdGetSize() - 1, " Esc \x16 Clear, Enter \x16 Finish", menusub == 0, 0);
				}
				break;
			}
	case MENU_ABOUT1:
		OsdSetSize(16);
		menumask = 0;
		helptext_idx = 0;
		OsdSetTitle("About", 0);
		menustate = MENU_ABOUT2;
		parentstate = MENU_ABOUT1;
		StarsInit();
		ScrollReset();
		for (int i = 5; i < OsdGetSize(); i++) OsdWrite(i, "", 0, 0);
		break;

	case MENU_ABOUT2:
		StarsUpdate();
		m = 0;
		while (m < 10) OsdDrawLogo(m++);
		OsdWrite(m++, "     www.MiSTerFPGA.org", 0, 0, 1);
		OsdWrite(m++, "", 0, 0, 1);
		sprintf(s, "       MiSTer v%s", version + 5);
		OsdWrite(m++, s, 0, 0, 1);

		s[0] = 0;
		{
			int len = strlen(OsdCoreNameGet());
			if (len > 30) len = 30;
			int sp = (30 - len) / 2;
			for (int i = 0; i < sp; i++) strcat(s, " ");
			char *s2 = s + strlen(s);
			char *s3 = OsdCoreNameGet();
			for (int i = 0; i < len; i++) *s2++ = *s3++;
			*s2++ = 0;
		}
		OsdWrite(m++, s, 0, 0, 1);
		OsdWrite(m++, "", 0, 0, 1);
		ScrollText(m++, "                                 MiSTer by Alexey Melnikov, based on MiST by Till Harbaum, Minimig by Dennis van Weeren and other projects. MiSTer hardware and software is distributed under the terms of the GNU General Public License version 3. MiSTer FPGA cores are the work of their respective authors under individual licensing. Go to www.MiSTerFPGA.org for more details.", 0, 0, 0, 0);

		if (menu | select | left)
		{
			menustate = MENU_COMMON1;
			menusub = 16;
		}
		break;

	case MENU_UNLOCK1:
		OsdSetSize(8);
		menumask = 0;
		helptext_idx = 0;
		menustate = MENU_UNLOCK2;
		parentstate = MENU_UNLOCK1;
		OsdEnable(DISABLE_KEYBOARD);
		OsdSetTitle("Locked", 0);
		for (int r = 0; r < OsdGetSize(); r++) OsdWrite(r);
		{
			if (strlen(osd_code_entry) >= strlen(cfg.osd_lock))
			{
				lock_pass_timeout = GetTimer(200);
				menustate = MENU_UNLOCK3;
			}

			int maxlen = strlen(cfg.osd_lock);
			int count = strlen(osd_code_entry);

			m = 2;
			OsdWrite(m++, "      Enter unlock code", 0, 0, 1);
			OsdWrite(m++, "", 0, 0, 1);
			OsdWrite(m++, "", 0, 0, 1);

			int i;
			for (i = 0; i < (29 - maxlen) / 2; i++) s[i] = ' ';
			for (int j = 0; j < maxlen; j++, i++) s[i] = j < count ? 0x7F : 0x8C;

			s[i] = '\0';
			OsdWrite(m++, s, 0, 0, 1);
			OsdUpdate();
		}
		break;

	case MENU_UNLOCK2:
		{
			const char *append = "";
			if (up) append = "U";
			else if (down) append = "D";
			else if (left) append = "L";
			else if (right) append = "R";
			else if (select) append = "A";
			else if (back) append = "B";
			else if (menu) menustate = MENU_NONE1;

			if (append[0])
			{
				strcat(osd_code_entry, append);
				menustate = MENU_UNLOCK1;
			}
		}
		break;

	case MENU_UNLOCK3:
		if (CheckTimer(lock_pass_timeout))
		{
			if (!strcmp(osd_code_entry, cfg.osd_lock))
			{
				osd_unlocked = 1;
				osd_lock_timer = GetTimer(cfg.osd_lock_time * 1000);
				menustate = MENU_NONE2;
				menu_key_set(KEY_F12 | UPSTROKE); // a release: the next OSD press still reads as one
			}
			else
			{
				menustate = MENU_UNLOCK1;
				osd_code_entry[0] = 0;
			}
		}
		break;

		/******************************************************************/
		/* st main menu                                                 */
		/******************************************************************/

	case MENU_ST_MAIN1:
		OsdSetSize(16);
		menumask = 0xeff;
		OsdSetTitle("AtariST", 0);
		firstmenu = 0;
		m = 0;

		for (uint32_t i = 0; i < 2; i++)
		{
			snprintf(s, 29, " %c: %s%s", 'A' + i, (tos_system_ctrl() & (TOS_CONTROL_FDC_WR_PROT_A << i)) ? "\x17" : "", tos_get_disk_name(i));
			OsdWrite(m++, s, menusub == i, 0);
		}
		strcpy(s, " Write protect:  ");
		strcat(s, config_tos_wrprot[(tos_system_ctrl() >> 6) & 3]);
		OsdWrite(m++, s, menusub == 2, 0);
		OsdWrite(m++);

		snprintf(s, 29, " Cart: %s", tos_get_cartridge_name());
		MenuWrite(m++, s, menusub == 3, !!(tos_system_ctrl() & TOS_CONTROL_DONGLE));
		MenuWrite(m++);

		snprintf(s, 29, " Joysticks swap: %s", user_io_get_joyswap() ? "Yes" : "No");
		OsdWrite(m++, s, menusub == 4);
		OsdWrite(m++);

		OsdWrite(m++, " Modify config             \x16", menusub == 5);
		OsdWrite(m++, " Load config               \x16", menusub == 6);
		OsdWrite(m++, " Save config               \x16", menusub == 7);

		if (spi_uio_cmd16(UIO_GET_OSDMASK, 0) & 1)
		{
			menumask |= 0x100;
			OsdWrite(m++, " MT32-pi                   \x16", menusub == 8);
		}

		OsdWrite(m++);
		OsdWrite(m++, " Reset", menusub == 9);
		OsdWrite(m++, " Cold Boot", menusub == 10);

		for (; m < OsdGetSize()-1; m++) OsdWrite(m);
		OsdWrite(15, STD_EXIT, menusub == 11, 0, OSD_ARROW_RIGHT | OSD_ARROW_LEFT);

		menustate = MENU_ST_MAIN2;
		parentstate = MENU_ST_MAIN1;
		break;

	case MENU_ST_MAIN2:
		// menu key closes menu
		if (menu)
		{
			menustate = MENU_NONE1;
		}
		else if (right)
		{
			menustate = MENU_COMMON1;
			menusub = 0;
		}
		else if (left)
		{
			menustate = MENU_MISC1;
			menusub = 3;
		}
		else if (menusub <= 1 && (select || recent))
		{
			if (tos_disk_is_inserted(menusub))
			{
				tos_insert_disk(menusub, "");
				menustate = MENU_ST_MAIN1;
			}
			else
			{
				fs_Options = SCANO_DIR;
				fs_MenuSelect = MENU_ST_FDD_FILE_SELECTED;
				fs_MenuCancel = MENU_ST_MAIN1;
				strcpy(fs_pFileExt, "ST STXSCPIPF");
				if (select) SelectFile(Selected_F[menusub], "ST STXSCPIPF", fs_Options, fs_MenuSelect, fs_MenuCancel, menusub);
				else if (recent_init(menusub)) menustate = MENU_RECENT1;
			}
		}
		else if (select || minus || plus)
		{
			switch (menusub)
			{
			case 2:
				// remove current write protect bits and increase by one
				tos_update_sysctrl((tos_system_ctrl() & ~(TOS_CONTROL_FDC_WR_PROT_A | TOS_CONTROL_FDC_WR_PROT_B))
					| (((((tos_system_ctrl() >> 6) & 3) + (minus ? -1 : 1)) & 3) << 6));
				menustate = MENU_ST_MAIN1;
				break;

			case 3:
				if (!(tos_system_ctrl() & TOS_CONTROL_DONGLE))
				{
					if (tos_cartridge_is_inserted())
					{
						tos_load_cartridge("");
						menustate = MENU_ST_MAIN1;
					}
					else
					{
						fs_Options = SCANO_DIR;
						fs_MenuSelect = MENU_ST_SYSTEM_FILE_SELECTED;
						fs_MenuCancel = MENU_ST_MAIN1;
						strcpy(fs_pFileExt, "STC");
						if (select) SelectFile(Selected_F[menusub], fs_pFileExt, fs_Options, fs_MenuSelect, fs_MenuCancel, menusub);
						else if (recent_init(menusub)) menustate = MENU_RECENT1;
					}
				}
				break;

			case 4:
				if (select)
				{
					user_io_set_joyswap(!user_io_get_joyswap());
					menustate = MENU_ST_MAIN1;
				}
				break;

			case 5:  // System submenu
				if (select)
				{
					menustate = MENU_ST_SYSTEM1;
					need_reset = 0;
					menusub = 0;
				}
				break;

			case 6:  // Load config
				if (select)
				{
					menustate = MENU_ST_LOAD_CONFIG1;
					menusub = 0;
				}
				break;

			case 7:  // Save config
				if (select)
				{
					menustate = MENU_ST_SAVE_CONFIG1;
					menusub = 0;
				}
				break;

			case 8:
				if (select)
				{
					menustate = MENU_MT32PI_MAIN1;
					menusub = 0;
				}
				break;

			case 9:  // Reset
				if (select)
				{
					tos_reset(0);
					menustate = MENU_NONE1;
				}
				break;

			case 10:  // Cold Boot
				if (select)
				{
					tos_insert_disk(0, "");
					tos_insert_disk(1, "");
					tos_reset(1);
					menustate = MENU_NONE1;
				}
				break;

			case 11:  // Exit
				if (select)
				{
					menustate = MENU_NONE1;
				}
				break;
			}
		}
		break;

	case MENU_ST_FDD_FILE_SELECTED:
		memcpy(Selected_F[menusub], selPath, sizeof(Selected_F[menusub]));
		recent_update(SelectedDir, selPath, SelectedLabel, menusub);
		tos_insert_disk(menusub, selPath);
		menustate = MENU_ST_MAIN1;
		break;

	case MENU_ST_SYSTEM1:
		menumask = 0x3fffb;
		OsdSetTitle("Config", 0);
		helptext_idx = 0;

		while (1)
		{
			if (!menusub) firstmenu = 0;
			adjvisible = 0;
			m = 0;

			for (uint32_t i = 0; i < 2; i++)
			{
				snprintf(s, 29, " HDD%d: %s", i, tos_get_disk_name(2 + i));
				MenuWrite(m++, s, menusub == i);
			}
			MenuWrite(m++);

			strcpy(s, " Memory:     ");
			strcat(s, tos_mem[(tos_system_ctrl() >> 1) & 7]);
			MenuWrite(m++, s, menusub == 3);

			snprintf(s, 29, " TOS:        %s", tos_get_image_name());
			MenuWrite(m++, s, menusub == 4);

			strcpy(s, " Chipset:    ");
			// extract  TOS_CONTROL_STE and  TOS_CONTROL_MSTE bits
			strcat(s, tos_chipset[(tos_system_ctrl() >> 23) & 3]);
			MenuWrite(m++, s, menusub == 5);
			MenuWrite(m++);

			// Blitter is always present in >= STE
			enable = (tos_system_ctrl() & (TOS_CONTROL_STE | TOS_CONTROL_MSTE)) ? 1 : 0;
			strcpy(s, " Blitter:    ");
			strcat(s, ((tos_system_ctrl() & TOS_CONTROL_BLITTER) || enable) ? "On" : "Off");
			MenuWrite(m++, s, menusub == 6, enable);

			// Viking card can only be enabled with max 8MB RAM
			enable = (tos_system_ctrl() & 0xe) <= TOS_MEMCONFIG_8M;
			strcpy(s, " Viking:     ");
			strcat(s, ((tos_system_ctrl() & TOS_CONTROL_VIKING) && enable) ? "On" : "Off");
			MenuWrite(m++, s, menusub == 7, enable ? 0 : 1);

			strcpy(s, " Aspect:     ");
			tos_set_ar(get_ar_name(tos_get_ar(), s));
			MenuWrite(m++, s, menusub == 8);

			strcpy(s, " Screen:     ");
			if (tos_system_ctrl() & TOS_CONTROL_VIDEO_COLOR) strcat(s, "Color");
			else                                             strcat(s, "Mono");
			MenuWrite(m++, s, menusub == 9);

			strcpy(s, " Mono 60Hz:  ");
			if (tos_system_ctrl() & TOS_CONTROL_MDE60) strcat(s, "On");
			else                                       strcat(s, "Off");
			MenuWrite(m++, s, menusub == 10);

			strcpy(s, " Video Crop: ");
			if (tos_system_ctrl() & TOS_CONTROL_BORDER) strcat(s, (tos_get_extctrl() & 0x400) ? "Visible 216p(5x)" : "Visible");
			else                                        strcat(s, "Full");
			MenuWrite(m++, s, menusub == 11);

			strcpy(s, " Border:     ");
			strcat(s, (tos_get_extctrl() & 0x2000) ? "No" : "Yes");
			MenuWrite(m++, s, menusub == 12);

			strcpy(s, " Scale:      ");
			strcat(s, config_scale[(tos_get_extctrl() >> 11) & 3]);
			MenuWrite(m++, s, menusub == 13);

			strcpy(s, " Scanlines:  ");
			strcat(s, tos_scanlines[(tos_system_ctrl() >> 20) & 3]);
			MenuWrite(m++, s, menusub == 14);
			MenuWrite(m++);

			strcpy(s, " Dongle:     ");
			if (tos_system_ctrl() & TOS_CONTROL_DONGLE) strcat(s, "Cubase");
			else                                        strcat(s, "None");
			MenuWrite(m++, s, menusub == 15);
			MenuWrite(m++);

			strcpy(s, " YM-Audio:   ");
			strcat(s, tos_stereo[(tos_system_ctrl() & TOS_CONTROL_STEREO) ? 1 : 0]);
			MenuWrite(m++, s, menusub == 16);
			MenuWrite(m++);

			MenuWrite(m++, STD_BACK, menusub == 17);

			if (!adjvisible) break;
			firstmenu += adjvisible;
		}

		parentstate = menustate;
		menustate = MENU_ST_SYSTEM2;
		break;

	case MENU_ST_SYSTEM2:
		saved_menustate = MENU_ST_SYSTEM1;

		if (menu)
		{
			menustate = MENU_NONE1;
		}
		else if (back || left)
		{
			menustate = MENU_ST_MAIN1;
			menusub = 5;
			if (need_reset)
			{
				tos_reset(1);
				saved_menustate = 0;
			}
		}
		else if (menusub <= 2 && (select || recent))
		{
			if (menusub <= 1)
			{
				fs_Options = SCANO_DIR | SCANO_UMOUNT;
				fs_MenuSelect = MENU_ST_HDD_FILE_SELECTED;
				fs_MenuCancel = MENU_ST_SYSTEM1;
				strcpy(fs_pFileExt, "VHD");
				if (select) SelectFile(Selected_S[menusub], "VHD", fs_Options, fs_MenuSelect, fs_MenuCancel, menusub + 500);
				else if (recent_init(menusub + 500)) menustate = MENU_RECENT1;
			}
		}
		else if (select || plus || minus)
		{
			switch (menusub)
			{
			case 3:
				{
					// RAM
					int mem = (tos_system_ctrl() >> 1) & 7;   // current memory config
					if (minus)
					{
						mem--;
						if (mem < 0) mem = 5;
					}
					else
					{
						mem++;
						if (mem > 5) mem = 0;
					}
					tos_update_sysctrl((tos_system_ctrl() & ~0x0e) | (mem << 1));
					need_reset = 1;
					menustate = MENU_ST_SYSTEM1;
				}
				break;

			case 4:  // TOS
				if (select) SelectFile(Selected_F[menusub], "IMG", SCANO_DIR, MENU_ST_SYSTEM_FILE_SELECTED, MENU_ST_SYSTEM1);
				break;

			case 5:
				{
					int chipset = (((tos_system_ctrl() >> 23) + (minus ? -1 : 1)) & 3);
					tos_update_sysctrl((tos_system_ctrl() & ~(TOS_CONTROL_STE | TOS_CONTROL_MSTE)) | (chipset << 23));
					menustate = MENU_ST_SYSTEM1;
				}
				break;

			case 6:
				if (!(tos_system_ctrl() & TOS_CONTROL_STE))
				{
					tos_update_sysctrl(tos_system_ctrl() ^ TOS_CONTROL_BLITTER);
					menustate = MENU_ST_SYSTEM1;
				}
				break;

			case 7:
				// viking/sm194
				tos_update_sysctrl(tos_system_ctrl() ^ TOS_CONTROL_VIKING);
				menustate = MENU_ST_SYSTEM1;
				break;

			case 8:
				tos_set_ar(next_ar(tos_get_ar(), minus));
				tos_update_sysctrl(tos_system_ctrl());
				menustate = MENU_ST_SYSTEM1;
				break;

			case 9:
				tos_update_sysctrl(tos_system_ctrl() ^ TOS_CONTROL_VIDEO_COLOR);
				menustate = MENU_ST_SYSTEM1;
				break;

			case 10:
				tos_update_sysctrl(tos_system_ctrl() ^ TOS_CONTROL_MDE60);
				menustate = MENU_ST_SYSTEM1;
				break;

			case 11:
				{
					int mode = ((tos_system_ctrl() & TOS_CONTROL_BORDER) ? 1 : 0) | ((tos_get_extctrl() & 0x400) ? 2 : 0);
					if (minus)
					{
						mode = (mode == 0) ? 3 : (mode == 3) ? 1 : 0;
					}
					else
					{
						mode = (mode == 0) ? 1 : (mode == 1) ? 3 : 0;
					}

					tos_update_sysctrl((mode & 1) ? (tos_system_ctrl() | TOS_CONTROL_BORDER) : (tos_system_ctrl() & ~TOS_CONTROL_BORDER));
					tos_set_extctrl((mode & 2) ? (tos_get_extctrl() | 0x400) : (tos_get_extctrl() & ~0x400));
					menustate = MENU_ST_SYSTEM1;
				}
				break;

			case 12:
				tos_set_extctrl(tos_get_extctrl() ^ 0x2000);
				menustate = MENU_ST_SYSTEM1;
				break;

			case 13:
				{
					int mode = ((tos_get_extctrl() >> 11) + (minus ? -1 : 1)) & 3;
					tos_set_extctrl((tos_get_extctrl() & ~0x1800) | (mode << 11));
					menustate = MENU_ST_SYSTEM1;
				}
				break;

			case 14:
				{
					// next scanline state
					int scan = ((tos_system_ctrl() >> 20) + (minus ? -1 : 1)) & 3;
					tos_update_sysctrl((tos_system_ctrl() & ~TOS_CONTROL_SCANLINES) | (scan << 20));
					menustate = MENU_ST_SYSTEM1;
				}
				break;

			case 15:
				tos_update_sysctrl(tos_system_ctrl() ^ TOS_CONTROL_DONGLE);
				menustate = MENU_ST_SYSTEM1;
				break;

			case 16:
				tos_update_sysctrl(tos_system_ctrl() ^ TOS_CONTROL_STEREO);
				menustate = MENU_ST_SYSTEM1;
				break;


			case 17:
				menustate = MENU_ST_MAIN1;
				menusub = 5;
				if (need_reset)
				{
					tos_reset(1);
					saved_menustate = 0;
				}
				break;
			}
		}
		break;

	case MENU_ST_HDD_FILE_SELECTED:
		printf("Insert image for disk %d\n", menusub);
		memcpy(Selected_S[menusub], selPath, sizeof(Selected_S[menusub]));
		recent_update(SelectedDir, selPath, SelectedLabel, menusub + 500);
		tos_insert_disk(menusub+2, selPath);
		menustate = MENU_ST_SYSTEM1;
		break;

	case MENU_ST_SYSTEM_FILE_SELECTED: // file successfully selected
		if (menusub == 4)
		{
			memcpy(Selected_F[menusub], selPath, sizeof(Selected_F[menusub]));
			tos_upload(selPath);
			menustate = MENU_ST_SYSTEM1;
		}

		if (menusub == 3)
		{
			memcpy(Selected_F[menusub], selPath, sizeof(Selected_F[menusub]));
			recent_update(SelectedDir, selPath, SelectedLabel, menusub);
			tos_load_cartridge(selPath);
			menustate = MENU_ST_MAIN1;
		}
		break;

	case MENU_ST_LOAD_CONFIG1:
		helptext_idx = 0;
		OsdSetTitle("Load Config", 0);

		if (parentstate != menustate)	// First run?
		{
			parentstate = menustate;
			menumask = 0x201;
			for (uint32_t i = 1; i < 9; i++) if (tos_config_exists(i)) menumask |= 1<<i;
		}

		m = 0;
		OsdWrite(m++);
		OsdWrite(m++, " Startup config:");
		for (uint32_t i = 0; i < 9; i++)
		{
			snprintf(s, 29, "  %s", (menumask & (1 << i)) ? tos_get_cfg_string(i) : "");
			OsdWrite(m++, s, menusub == i, !(menumask & (1<<i)));
			if (!i)
			{
				OsdWrite(m++);
				OsdWrite(m++, " Other configs:");
			}
		}

		for (; m < OsdGetSize() - 1; m++) OsdWrite(m);
		OsdWrite(15, STD_BACK, menusub == 9, 0);

		menustate = MENU_ST_LOAD_CONFIG2;
		break;

	case MENU_ST_LOAD_CONFIG2:
		if (menu || left)
		{
			menustate = MENU_ST_MAIN1;
			menusub = 6;
		}

		if (select)
		{
			if (menusub < 9)
			{
				tos_config_load(menusub);
				tos_upload(NULL);
				menustate = MENU_NONE1;
			}
			else
			{
				menustate = MENU_ST_MAIN1;
				menusub = 6;
			}
		}
		break;

	case MENU_ST_SAVE_CONFIG1:
		helptext_idx = 0;
		OsdSetTitle("Save Config", 0);

		parentstate = menustate;
		menumask = 0x3FF;

		m = 0;
		OsdWrite(m++);
		OsdWrite(m++, " Startup config:");
		for (uint32_t i = 0; i < 9; i++)
		{
			snprintf(s, 29, "  %s", tos_get_cfg_string(i));
			OsdWrite(m++, s, menusub == i, !(menumask & (1 << i)));
			if (!i)
			{
				OsdWrite(m++);
				OsdWrite(m++, " Other configs:");
			}
		}

		for (; m < OsdGetSize() - 1; m++) OsdWrite(m);
		OsdWrite(15, STD_BACK, menusub == 9, 0);

		menustate = MENU_ST_SAVE_CONFIG2;
		break;

	case MENU_ST_SAVE_CONFIG2:
		if (menu || left)
		{
			menustate = MENU_ST_MAIN1;
			menusub = 7;
		}

		if (select)
		{
			if (menusub < 9)
			{
				tos_config_save(menusub);
				menustate = MENU_NONE1;
			}
			else
			{
				menustate = MENU_ST_MAIN1;
				menusub = 7;
			}
		}
		break;

	case MENU_MISTERFLOPPY_MAIN1:
		{
			parentstate = menustate;
			OsdSetTitle("MiSTer Floppy");
			uint16_t osdMask = spi_uio_cmd16(UIO_GET_OSDMASK, 0);
			menumask = 0x10;
			strcpy(s, " Drive Type: ");
			if (osdMask & 64)
			{
				if (osdMask & 128)
					strcat(s, "IBM/PC");
				else
					strcat(s, "SHUGART/Amiga");
				// Useful for debugging but not required
				// if (osdMask & 256) strcat(s, " (= cable)"); else strcat(s, " (X cable)");
			}
			else
			{
				strcat(s, " Not Detected!");
			}
			m = 0;
			OsdWrite(m++);
			OsdWrite(m++, s);
			OsdWrite(m++);
			for (int i = 0; i<4; i++)
			{
				strcpy(s, " dfx: ");
				s[3] = i + '0';
				if (i < minimig_floppy_active_count())
				{
					menumask |= (1 << i);	// Make drives selectable
					if ((df[i].status & DSK_INSERTED) || (minimig_config.externalfloppy.exDrives[i] == 0))
					{
						strcat(s, "Disk Image");
					}
					else
					{
						switch (minimig_config.externalfloppy.exDrives[i])
						{
						case 1:
							strcat(s, "Physical Drive ");
							if (osdMask & 64)
								strcat(s, (osdMask & 128) ? "A" : "0");
							else
								strcat(s, "0/A");
							break;
						case 2:
							strcat(s, "Physical Drive ");
							if (osdMask & 64)
								strcat(s, (osdMask & 128) ? "B" : "1");
							else
								strcat(s, "1/B");
							break;
						case 3: strcat(s, "Physical Drive 2"); break;
						case 4: strcat(s, "Physical Drive 3"); break;
						}
					}
					OsdWrite(m++, s, menusub == (uint32_t)i, 0);
				}
				else
				{
					strcat(s, "add from main menu");
					OsdWrite(m++, s, 0, 1);
				}
			}
			m = 7;
			OsdWrite(m++);
			OsdWrite(m++, " Select drive to toggle mode", 0, 1);

			while (m < 15) OsdWrite(m++);
			OsdWrite(15, STD_BACK, menusub == 4, 0);

			menustate = MENU_MISTERFLOPPY_MAIN2;
		}
		break;

	case MENU_MISTERFLOPPY_MAIN2:
		if (menu || back || left || (select && menusub == 4))
		{
			menustate = MENU_MINIMIG_MAIN1;
			menusub = 8;
		}
		else if ((select || plus || minus) && (menusub < minimig_floppy_active_count()))
		{
			uint16_t osdMask = spi_uio_cmd16(UIO_GET_OSDMASK, 0);
			uint8_t driveMask = 0x0F;  // all four are available by default
			if ((osdMask & 0xC0) == 0xC0) // MiSTer Floppy detected and in IBM PC Mode (2 drives)
				driveMask &= 0x03;

			if (df[menusub].status & DSK_INSERTED) // eject selected floppy
			{
				FileClose(&df[menusub].file);
				// We dont delete it, due to race conditions
				if (df[menusub].fluxFile) df[menusub].fluxFile->closeFile();
			}

			bool driveInUse = false;
			uint16_t loops = 0;

			do {
				if (plus || select)
					minimig_config.externalfloppy.exDrives[menusub] = (minimig_config.externalfloppy.exDrives[menusub] + 1) % 5;
				else
				{
					if (minimig_config.externalfloppy.exDrives[menusub] == 0) minimig_config.externalfloppy.exDrives[menusub] = 4;
					else minimig_config.externalfloppy.exDrives[menusub]--;
				}
				driveInUse = false;
				// Prevent the same external drive being selected twice
				if (minimig_config.externalfloppy.exDrives[menusub])
				{
					if ((driveMask & 1 << (minimig_config.externalfloppy.exDrives[menusub] - 1)) == 0)
						driveInUse = true;
					else
						for (uint32_t drive = 0; drive < 4; drive++)
							if ((drive != menusub) && (minimig_config.externalfloppy.exDrives[drive] == minimig_config.externalfloppy.exDrives[menusub]))
								driveInUse = true;
				}
				loops++;
			} while (driveInUse && (loops <= 4));

			if (driveInUse) minimig_config.externalfloppy.exDrives[menusub] = 0;

			df[menusub].status = 0;
			minimig_ConfigFloppy(minimig_config.floppy.drives, minimig_config.floppy.speed);
			minimig_ConfigFloppyExt(minimig_config.externalfloppy.exDrives[0], minimig_config.externalfloppy.exDrives[1], minimig_config.externalfloppy.exDrives[2], minimig_config.externalfloppy.exDrives[3]);
			menustate = MENU_MISTERFLOPPY_MAIN1;
		}
		break;


	case MENU_MT32PI_MAIN1:
		{
			parentstate = menustate;
			OsdSetTitle("MT32-pi");
			menumask = 0x7F;
			uint32_t mt32_cfg = is_minimig() ? minimig_get_extcfg() : tos_get_extctrl();

			m = 0;
			OsdWrite(m++);
			strcpy(s, " Use MT32-pi:            ");
			strcat(s, (mt32_cfg & 0x2) ? " No" : "Yes");
			OsdWrite(m++, s, menusub == 0);

			strcpy(s, " Show Info: ");
			switch ((mt32_cfg >> 8) & 3)
			{
			case 0:
				strcat(s, "              No");
				break;

			case 1:
				strcat(s, "             Yes");
				break;

			case 2:
				strcat(s, "  LCD-On(non-FB)");
				break;

			case 3:
				strcat(s, "LCD-Auto(non-FB)");
				break;
			}
			OsdWrite(m++, s, menusub == 1);

			OsdWrite(m++);
			OsdWrite(m++, " Default Config:");

			strcpy(s, " Synth:           ");
			strcat(s, (mt32_cfg & 0x4) ? "FluidSynth" : "      Munt");
			OsdWrite(m++, s, menusub == 2);

			strcpy(s, " Munt ROM:          ");
			switch ((mt32_cfg >> 3) & 3)
			{
			case 0:
				strcat(s, "MT-32 v1");
				break;

			case 1:
				strcat(s, "MT-32 v2");
				break;

			case 2:
				strcat(s, "  CM-32L");
				break;

			case 3:
				strcat(s, " Unknown");
				break;
			}
			OsdWrite(m++, s, menusub == 3);

			sprintf(s, " SoundFont:                %d", (mt32_cfg >> 5) & 7);
			OsdWrite(m++, s, menusub == 4);

			OsdWrite(m++);
			strcpy(s, " Current Config: ");
			hdmask = spi_uio_cmd16(UIO_GET_OSDMASK, 0);
			if (((hdmask >> 1) & 3) == 1)
			{
				switch ((hdmask >> 3) & 3)
				{
				case 0:
					strcat(s, "   MT-32 v1");
					break;

				case 1:
					strcat(s, "   MT-32 v2");
					break;

				case 2:
					strcat(s, "     CM-32L");
					break;

				default:
					strcat(s, "    Unknown");
					break;
				}
			}
			else if (((hdmask >> 1) & 3) == 2)
			{
				sprintf(s + strlen(s), "SoundFont %d", (hdmask >> 3) & 7);
			}
			else
			{
				strcat(s, "    Unknown");
			}
			OsdWrite(m++, s);

			OsdWrite(m++);
			OsdWrite(m++, " Reset Hanging Notes", menusub == 5);

			while (m < 15) OsdWrite(m++);
			OsdWrite(15, STD_BACK, menusub == 6, 0);

			menustate = MENU_MT32PI_MAIN2;
		}
		break;


	case MENU_MT32PI_MAIN2:
		if (menu || back || left || (select && menusub == 6))
		{
			if (is_minimig())
			{
				menustate = MENU_MINIMIG_MAIN1;
				menusub = 8;
			}
			else
			{
				menustate = MENU_ST_MAIN1;
				menusub = 8;
			}
		}
		else if (select || plus || minus)
		{
			uint32_t mt32_cfg = is_minimig() ? minimig_get_extcfg() : tos_get_extctrl();

			switch (menusub)
			{
			case 0:
				mt32_cfg ^= 0x2;
				menustate = MENU_MT32PI_MAIN1;
				break;

			case 1:
				m = (mt32_cfg >> 8) & 3;
				m = (m + (minus ? -1 : 1)) & 3;
				mt32_cfg = (mt32_cfg & ~0x300) | (m<<8);
				menustate = MENU_MT32PI_MAIN1;
				break;

			case 2:
				mt32_cfg ^= 0x4;
				menustate = MENU_MT32PI_MAIN1;
				break;

			case 3:
				m = (mt32_cfg >> 3) & 3;
				if (minus)
				{
					m = (m - 1) & 3;
					if (m == 3) m = 2;
				}
				else
				{
					m = (m + 1) & 3;
					if (m == 3) m = 0;
				}
				mt32_cfg = (mt32_cfg & ~0x18) | (m << 3);
				menustate = MENU_MT32PI_MAIN1;
				break;

			case 4:
				m = (mt32_cfg >> 5) & 7;
				m = (m + (minus ? -1 : 1)) & 7;
				mt32_cfg = (mt32_cfg & ~0xE0) | (m << 5);
				menustate = MENU_MT32PI_MAIN1;
				break;

			case 5:
				if (select)
				{
					if (is_minimig()) minimig_set_extcfg(mt32_cfg | 1);
					else tos_set_extctrl(mt32_cfg | 1);
					mt32_cfg &= ~1;
					menustate = MENU_MT32PI_MAIN1;
				}
				break;
			}

			if (is_minimig()) minimig_set_extcfg(mt32_cfg);
			else tos_set_extctrl(mt32_cfg);
		}
		else if (spi_uio_cmd16(UIO_GET_OSDMASK, 0) != hdmask)
		{
			menustate = MENU_MT32PI_MAIN1;
		}
		break;

		/******************************************************************/
		/* file selection menu                                            */
		/******************************************************************/
	case MENU_FILE_SELECT1:
		helptext_idx = (fs_Options & SCANO_UMOUNT) ? HELPTEXT_EJECT : (fs_Options & SCANO_CLEAR) ? HELPTEXT_CLEAR : 0;
		OsdSetTitle((fs_Options & SCANO_CORES) ? "Cores" : "Select", 0);
		PrintDirectory(hold_cnt<2);
		menustate = MENU_FILE_SELECT2;
		if (cfg.log_file_entry && flist_nDirEntries())
		{
			//Write out paths infos for external integration
			MakeFile("/tmp/CURRENTPATH", flist_SelectedItem()->altname);
			MakeFile("/tmp/FULLPATH", selPath);
			MakeFile("/tmp/FILESELECT", "active");
		}
		break;

	case MENU_FILE_SELECT2:
		menumask = 0;

		if (c == KEY_BACKSPACE && (fs_Options & (SCANO_UMOUNT | SCANO_CLEAR)) && !strlen(filter))
		{
			for (int i = 0; i < OsdGetSize(); i++) OsdWrite(i, "", 0, 0);
			if (fs_Options & SCANO_CLEAR)
			{
				int i = (OsdGetSize() / 2) - 2;
				OsdWrite(i++, "     Clearing the option");
				OsdWrite(i++);
				OsdWrite(i++, " You have to reload the core");
				OsdWrite(i++, "    to use default value.");
				OsdUpdate();
				sleep(2);
			}
			else
			{
				OsdWrite(OsdGetSize() / 2, "    Unmounting the image", 0, 0);
				OsdUpdate();
				sleep(1);
			}
			input_poll(0);
			menu_key_set(0);
			selPath[0] = 0;
			menustate = fs_MenuSelect;
			helptext_idx = 0;
			break;
		}

		if (menu)
		{
			if (flist_nDirEntries() && flist_SelectedItem()->de.d_type != DT_DIR)
			{
				SelectedDir[0] = 0;
				if (strlen(selPath))
				{
					strcpy(SelectedDir, selPath);
					strcat(selPath, "/");
				}
				strcat(selPath, flist_SelectedItem()->de.d_name);
			}

			if (!strcasecmp(fs_pFileExt, "RBF")) selPath[0] = 0;
			menustate = fs_MenuCancel;
			helptext_idx = 0;
		}

		if (recent && recent_init((fs_RecentIdx >= 0) ? fs_RecentIdx : (fs_Options & SCANO_CORES) ? -1 : (fs_Options & SCANO_UMOUNT) ? ioctl_index + 500 : ioctl_index))
		{
			menustate = MENU_RECENT1;
		}

		if (c == KEY_BACKSPACE)
		{
			filter[0] = 0;
			filter_typing_timer = 0;
			ScanDirectory(selPath, SCANF_INIT, fs_pFileExt, fs_Options);
			menustate = MENU_FILE_SELECT1;
		}

		if (flist_nDirEntries())
		{
			if (!helpstate || ((flist_iSelectedEntry() - flist_iFirstEntry() + 1) < OsdGetSize())) ScrollLongName(); // scrolls file name if longer than display line

			if (c == KEY_HOME || c == KEY_TAB)
			{
				filter_typing_timer = 0;
				ScanDirectory(selPath, SCANF_INIT, fs_pFileExt, fs_Options);
				menustate = MENU_FILE_SELECT1;
				select = (c == KEY_TAB && flist_SelectedItem()->de.d_type == DT_DIR && !strcmp(flist_SelectedItem()->de.d_name, ".."));
			}

			if (c == KEY_END)
			{
				filter_typing_timer = 0;
				ScanDirectory(selPath, SCANF_END, fs_pFileExt, fs_Options);
				menustate = MENU_FILE_SELECT1;
			}

			if ((c == KEY_PAGEUP) || (c == KEY_LEFT))
			{
				filter_typing_timer = 0;
				ScanDirectory(selPath, SCANF_PREV_PAGE, fs_pFileExt, fs_Options);
				menustate = MENU_FILE_SELECT1;
			}

			if ((c == KEY_PAGEDOWN) || (c == KEY_RIGHT))
			{
				filter_typing_timer = 0;
				ScanDirectory(selPath, SCANF_NEXT_PAGE, fs_pFileExt, fs_Options);
				menustate = MENU_FILE_SELECT1;
			}

			if (down) // scroll down one entry
			{
				filter_typing_timer = 0;
				ScanDirectory(selPath, SCANF_NEXT, fs_pFileExt, fs_Options);
				menustate = MENU_FILE_SELECT1;
			}

			if (up) // scroll up one entry
			{
				filter_typing_timer = 0;
				ScanDirectory(selPath, SCANF_PREV, fs_pFileExt, fs_Options);
				menustate = MENU_FILE_SELECT1;
			}

			if (plus || minus)
			{
				ScanDirectory(selPath, plus ? SCANF_NEXT_CHAR : SCANF_PREV_CHAR, fs_pFileExt, fs_Options);
				menustate = MENU_FILE_SELECT1;
			}

			{
				char i;
				if ((i = GetASCIIKey(c)) > 1)
				{
					int filter_len = strlen(filter);
					if (CheckTimer(filter_typing_timer))
					{
						filter[0] = i;
						filter[1] = 0;

						// You need both ScanDirectory calls here: the first
						// call "clears" the filter, the second one scrolls to
						// the right place in the list
						ScanDirectory(selPath, SCANF_INIT, fs_pFileExt, fs_Options);
						ScanDirectory(selPath, i, fs_pFileExt, fs_Options);
					}
					else if (filter_len < 255)
					{
						filter[filter_len++] = i;
						filter[filter_len] = 0;
						ScanDirectory(selPath, SCANF_INIT, fs_pFileExt, fs_Options, NULL, filter);
					}

					filter_typing_timer = GetTimer(2000);
					printf("filter is: %s\n", filter);

					menustate = MENU_FILE_SELECT1;
				}
			}

			if (select)
			{
				static char name[256];
				char type = flist_SelectedItem()->de.d_type;
				memcpy(name, flist_SelectedItem()->de.d_name, sizeof(name));

				if ((fs_Options & SCANO_UMOUNT) && (is_megacd() || is_pce() || is_cdi() || is_neogeo() || (is_psx() && !(fs_Options & SCANO_SAVES)) || is_saturn() || is_3do() || (is_marty() && ioctl_index == MARTY_SLOT_CD) || (is_pcfx() && ioctl_index == PCFX_SLOT_CD) || (is_playdia() && ioctl_index == PLAYDIA_SLOT_CD) || (is_nuon() && ioctl_index == NUON_SLOT_DISC)) && type == DT_DIR && strcmp(flist_SelectedItem()->de.d_name, ".."))
				{
					int len = strlen(selPath);
					strcat(selPath, "/");
					strcat(selPath, name);
					int num = ScanDirectory(selPath, SCANF_INIT, fs_pFileExt, 0);
					if (num != 1) selPath[len] = 0;
					else
					{
						type = flist_SelectedItem()->de.d_type;
						memcpy(name, flist_SelectedItem()->de.d_name, sizeof(name));
					}
				}

				if (type == DT_DIR)
				{
					changeDir(name);
					menustate = MENU_FILE_SELECT1;
				}
				else
				{
					if (flist_nDirEntries())
					{
						SelectedDir[0] = 0;
						if (strlen(selPath))
						{
							strcpy(SelectedDir, selPath);
							strcat(selPath, "/");
						}
						strcpy(SelectedLabel, flist_SelectedItem()->altname);
						if (fs_Options & SCANO_CORES)
						{
							int len = strlen(SelectedLabel);
							if (SelectedLabel[len - 4] == '.') SelectedLabel[len - 4] = 0;
							char *p = strstr(SelectedLabel, "_20");
							if (p) *p = 0;
						}
						strcat(selPath, name);
						menustate = fs_MenuSelect;
						helptext_idx = 0;
					}
				}
			}
		}

		if (c & UPSTROKE) PrintDirectory(1);
		break;

		/******************************************************************/
		/* cheats menu                                                    */
		/******************************************************************/
	case MENU_CHEATS1:
		helptext_idx = 0;
		sprintf(s, "Cheats (%d)", cheats_loaded());
		OsdSetTitle(s);
		cheats_print();
		menustate = MENU_CHEATS2;
		parentstate = menustate;
		break;

	case MENU_CHEATS2:
		menumask = 0;

		if (menu)
		{
			menustate = MENU_GENERIC_MAIN1;
			menusub = cheatsub;
			break;
		}

		cheats_scroll_name();

		if (c == KEY_HOME)
		{
			cheats_scan(SCANF_INIT);
			menustate = MENU_CHEATS1;
		}

		if (c == KEY_END)
		{
			cheats_scan(SCANF_END);
			menustate = MENU_CHEATS1;
		}

		if ((c == KEY_PAGEUP) || (c == KEY_LEFT))
		{
			cheats_scan(SCANF_PREV_PAGE);
			menustate = MENU_CHEATS1;
		}

		if ((c == KEY_PAGEDOWN) || (c == KEY_RIGHT))
		{
			cheats_scan(SCANF_NEXT_PAGE);
			menustate = MENU_CHEATS1;
		}

		if (down) // scroll down one entry
		{
			cheats_scan(SCANF_NEXT);
			menustate = MENU_CHEATS1;
		}

		if (up) // scroll up one entry
		{
			cheats_scan(SCANF_PREV);
			menustate = MENU_CHEATS1;
		}

		if (select)
		{
			cheats_toggle();
			menustate = MENU_CHEATS1;
		}
		break;

		/******************************************************************/
		/* last rom menu                                                    */
		/******************************************************************/
	case MENU_RECENT1:
		helptext_idx = 0;
		OsdSetTitle((fs_Options & SCANO_CORES) ? "Recent Cores" : "Recent Files");
		recent_print();
		menustate = MENU_RECENT2;
		parentstate = menustate;
		break;

	case MENU_RECENT2:
		menumask = 0;

		if (menu || recent)
		{
			menustate = fs_MenuCancel;
			if (is_menu()) menustate = MENU_FILE_SELECT1;
			break;
		}

		recent_scroll_name();

		if (c == KEY_HOME)
		{
			recent_scan(SCANF_INIT);
			menustate = MENU_RECENT1;
		}

		if (c == KEY_END)
		{
			recent_scan(SCANF_END);
			menustate = MENU_RECENT1;
		}

		if ((c == KEY_PAGEUP) || (c == KEY_LEFT))
		{
			recent_scan(SCANF_PREV_PAGE);
			menustate = MENU_RECENT1;
		}

		if ((c == KEY_PAGEDOWN) || (c == KEY_RIGHT))
		{
			recent_scan(SCANF_NEXT_PAGE);
			menustate = MENU_RECENT1;
		}

		if (c == KEY_BACKSPACE)
		{
			menusub_last = menusub;
			menusub = 0;
			menustate = MENU_RECENT3;
			break;
		}

		if (down) // scroll down one entry
		{
			recent_scan(SCANF_NEXT);
			menustate = MENU_RECENT1;
		}

		if (up) // scroll up one entry
		{
			recent_scan(SCANF_PREV);
			menustate = MENU_RECENT1;
		}

		if (select)
		{
			menustate = recent_select(SelectedDir, selPath, SelectedLabel) ? (enum MENU)fs_MenuSelect : MENU_RECENT1;
		}
		break;

	case MENU_RECENT3:
		menumask = 0x03;
		parentstate = menustate;
		m = 0;
		OsdWrite(m++);
		OsdWrite(m++);
		OsdWrite(m++);
		OsdWrite(m++);
		OsdWrite(m++);
		OsdWrite(m++);
		OsdWrite(m++, "        Clear the List?");
		OsdWrite(m++);
		OsdWrite(m++, "             No", menusub == 0);
		OsdWrite(m++, "             Yes", menusub == 1);
		while(m < OsdGetSize()) OsdWrite(m++);
		menustate = MENU_RECENT4;
		break;

	case MENU_RECENT4:
		if (select && menusub == 1)
		{
			for (int i = 0; i < OsdGetSize(); i++) OsdWrite(i, "", 0, 0);
			OsdWrite(OsdGetSize() / 2, "    Clearing the recents", 0, 0);
			OsdUpdate();
			sleep(1);
			recent_clear((fs_Options & SCANO_CORES) ? -1 : (fs_Options & SCANO_UMOUNT) ? ioctl_index + 500 : ioctl_index);
			menustate = fs_MenuCancel;
			menusub = menusub_last;
			if (is_menu()) menustate = MENU_FILE_SELECT1;

		}
		else if (select || menu || back)
		{
			menustate = fs_MenuCancel;
			menusub = menusub_last;
			if (is_menu()) menustate = MENU_FILE_SELECT1;
		}
		break;

		/******************************************************************/
		/* reset menu                                                     */
		/******************************************************************/
	case MENU_RESET1:
		m = 0;
		if (is_minimig()) m = 1;
		helptext_idx = 0;
		OsdSetTitle("Reset", 0);
		menumask = 0x03;	// Yes / No
		parentstate = menustate;

		OsdWrite(0, "", 0, 0);
		OsdWrite(1, m ? "       Reset Minimig?" : "       Reset settings?", 0, 0);
		OsdWrite(2, "", 0, 0);
		OsdWrite(3, "             yes", menusub == 0, 0);
		OsdWrite(4, "             no", menusub == 1, 0);
		OsdWrite(5, "", 0, 0);
		OsdWrite(6, "", 0, 0);
		for (int i = 7; i < OsdGetSize(); i++) OsdWrite(i, "", 0, 0);

		menustate = MENU_RESET2;
		break;

	case MENU_RESET2:
		m = 0;
		if (is_minimig()) m = 1;

		if (select && menusub == 0)
		{
			if (m)
			{
				menustate = MENU_NONE1;
				minimig_reset();
			}
			else
			{
				user_io_status_reset();
				pentium_reset_settings();
				char *filename = user_io_create_config_name(1);
				printf("Saving config to %s\n", filename);
				user_io_status_save(filename);
				menustate = MENU_GENERIC_MAIN1;
				if (arcade_sw()->dip_num)
				{
					arcade_sw()->dip_cur = arcade_sw()->dip_def;
					arcade_sw_send();
					user_io_status_set("[0]", 1);
					user_io_status_set("[0]", 0);
					arcade_sw_save();
				}
				menustate = MENU_NONE1;
				menusub = 0;
			}
		}

		if (menu || (select && (menusub == 1))) // exit menu
		{
			menustate = MENU_COMMON1;
			menusub = 11;
		}
		break;

		/******************************************************************/
		/* minimig main menu                                              */
		/******************************************************************/
	case MENU_MINIMIG_MAIN1:
		menumask = 0x1FEC0;
		OsdSetTitle("Minimig", OSD_ARROW_RIGHT | OSD_ARROW_LEFT);
		helptext_idx = HELPTEXT_MAIN;

		while (1)
		{
			if (!menusub) firstmenu = 0;
			adjvisible = 0;
			uint16_t osdMask = spi_uio_cmd16(UIO_GET_OSDMASK, 0);
			int requested_floppy_count = minimig_floppy_requested_count(minimig_config.floppy.drives);
			m = 0;
			// floppy drive info
			// We display a line for each drive that's active
			// in the config file, but grey out any that the FPGA doesn't think are active.
			// We also print a help text in place of the last drive if it's inactive.
			for (int i = 0; i < 4; i++)
			{
				if (i == requested_floppy_count)
				{
					MenuWrite(m++, " KP +/- to add/remove drives", (menusub == (uint32_t)i) && !requested_floppy_count, 1);
					menumask |= 1;
					break;
				}
				else
				{
					strcpy(s, " dfx: ");
					s[3] = i + '0';
					if (i < minimig_floppy_active_count() && i < requested_floppy_count)
					{
						menumask |= (1 << i);	// Make enabled drives selectable

						if (df[i].status & DSK_INSERTED) // floppy disk is inserted
						{
							char *p;
							if ((p = strrchr(df[i].name, '/')))
							{
								p++;
							}
							else
							{
								p = df[i].name;
							}

							int len = strlen(p);
							if (len > 22) len = 21;
							strncpy(&s[6], p, len);
							s[6 + len] = ' ';
							s[6 + len + 1] = 0;
							s[6 + len + 2] = 0;
							if (!(df[i].status & DSK_WRITABLE)) s[6 + len + 1] = '\x17'; // padlock icon for write-protected disks
						}
						else
						{
							switch (minimig_config.userport == mmup_misterfloppy ? minimig_config.externalfloppy.exDrives[i] : 0)
							{
								case 1:
									strcat(s, "External Drive ");
									if (osdMask & 64)
										strcat(s, (osdMask & 128) ? "A" : "0");
									else
										strcat(s, "0/A");
									break;
								case 2:
									strcat(s, "External Drive ");
									if (osdMask & 64)
										strcat(s, (osdMask & 128) ? "B" : "1");
									else
										strcat(s, "1/B");
									break;
								case 3: strcat(s, "External Drive 2"); break;
								case 4: strcat(s, "External Drive 3"); break;
								default: strcat(s, "* no disk *"); break; // no floppy disk
							}
						}
					}
					else if (i < requested_floppy_count)
					{
						strcat(s, "* active after reset *");
					}

					MenuWrite(m++, s, menusub == (uint32_t)i, ((i >= minimig_floppy_active_count()) || (i >= requested_floppy_count)));
				}
			}

			MenuWrite(m++);
			if (is_minimig() == 2)
			{
				if (minimig_cfg_available(CONFIG_PRESET_CD32)) menumask |= 0x10;
				if (minimig_cfg_available(CONFIG_PRESET_CDTV)) menumask |= 0x20;

				MenuWrite(m++, " Start CD32 Game", menusub == 4, !(menumask & 0x10));
				MenuWrite(m++, " Start CDTV Game", menusub == 5, !(menumask & 0x20));
				MenuWrite(m++);
			}

			strcpy(s,      " Joystick Swap:          ");
			strcat(s, (minimig_config.autofire & 0x8) ? " ON" : "OFF");
			MenuWrite(m++, s, menusub == 6, 0);
			strcpy(s, " User Port:    ");
			strcat(s, (minimig_config.userport == mmup_misterfloppy) ? "MiSTer Floppy" :
			          (minimig_config.userport == mmup_snac1) ? "   SNAC Joy 1" :
			          (minimig_config.userport == mmup_snac2) ? "   SNAC Joy 2" : "      MT32-Pi");
			MenuWrite(m++, s, menusub == 7, 0);

			if (minimig_config.userport == mmup_snac1 || minimig_config.userport == mmup_snac2)
			{
				strcpy(s, " SNAC Autofire:");
				strcat(s, (minimig_config.snac_autofire % 3 == 2) ? "         Fast" :
				          (minimig_config.snac_autofire % 3 == 1) ? "         Slow" : "          Off");
				menumask |= 0x100;
				MenuWrite(m++, s, menusub == 8, 0);
			}
			// Configure for MT32-Pi or MiSTer Floppy if detected
			else if ( ((minimig_config.userport == mmup_misterfloppy) && (osdMask & 64)) ||
				 ((minimig_config.userport == mmup_mp32pi) && (osdMask & 1)))
			{
				menumask |= 0x100;
				MenuWrite(m++, "                 Configure \x16", menusub == 8);
			} else
			{
				MenuWrite(m++, "                Not Detected", 0, 1);
			}

			MenuWrite(m++, " CD & HDD                  \x16", menusub == 9, 0);
			MenuWrite(m++, " System                    \x16", menusub == 10, 0);
			MenuWrite(m++, " Audio & Video             \x16", menusub == 11, 0);

			MenuWrite(m++);
			MenuWrite(m++, " Load preset               \x16", menusub == 12, 0);
			MenuWrite(m++, " Load configuration        \x16", menusub == 13, 0);
			MenuWrite(m++, " Save configuration        \x16", menusub == 14, 0);
			MenuWrite(m++);

			while (m < 15) MenuWrite(m++);
			MenuWrite(m++, " Reset", menusub == 15, 0);
			MenuWrite(m, STD_EXIT, menusub == 16, 0);

			if (!adjvisible) break;
			firstmenu += adjvisible;
		}

		menustate = MENU_MINIMIG_MAIN2;
		parentstate = MENU_MINIMIG_MAIN1;

		if (!mgl->done)
		{
			if (mgl->item[mgl->current].index < 4)
			{
				menusub = mgl->item[mgl->current].index;
				menustate = MENU_MINIMIG_ADFFILE_SELECTED;
				break;
			}
			else if (mgl->item[mgl->current].index == 4 && (menumask & 0x10))
			{
				menustate = MENU_MINIMIG_CD32FILE_START;
				break;
			}
			else if (mgl->item[mgl->current].index == 5 && (menumask & 0x20))
			{
				menustate = MENU_MINIMIG_CDTVFILE_START;
				break;
			}
			else
			{
				mgl->state = 3;
			}
		}
		break;

	case MENU_MINIMIG_MAIN2:
		if (menu) menustate = MENU_NONE1;
		else if (plus && menusub < 4 &&
		         minimig_floppy_step_drives(minimig_config.floppy.drives, 1) != minimig_config.floppy.drives)
		{
			minimig_config.floppy.drives = minimig_floppy_step_drives(minimig_config.floppy.drives, 1);
			minimig_ConfigFloppy(minimig_config.floppy.drives, minimig_config.floppy.speed);
			minimig_ConfigFloppyExt(minimig_config.externalfloppy.exDrives[0], minimig_config.externalfloppy.exDrives[1], minimig_config.externalfloppy.exDrives[2], minimig_config.externalfloppy.exDrives[3]);
			menustate = MENU_MINIMIG_MAIN1;
		}
		else if (minus && menusub < 4 &&
		         minimig_floppy_step_drives(minimig_config.floppy.drives, -1) != minimig_config.floppy.drives)
		{
			minimig_config.externalfloppy.exDrives[minimig_config.floppy.drives] = 0;  // disable before remove
			minimig_config.floppy.drives = minimig_floppy_step_drives(minimig_config.floppy.drives, -1);
			minimig_ConfigFloppy(minimig_config.floppy.drives, minimig_config.floppy.speed);
			minimig_ConfigFloppyExt(minimig_config.externalfloppy.exDrives[0], minimig_config.externalfloppy.exDrives[1], minimig_config.externalfloppy.exDrives[2], minimig_config.externalfloppy.exDrives[3]);
			menustate = MENU_MINIMIG_MAIN1;
			menusub = 0;
		}
		else if (select || recent)
		{
			if (menusub < 4 && minimig_config.floppy.drives < 4)
			{
				ioctl_index = 0;
				if (minimig_config.externalfloppy.exDrives[menusub]) {
					minimig_config.externalfloppy.exDrives[menusub] = 0;
					minimig_ConfigFloppyExt(minimig_config.externalfloppy.exDrives[0], minimig_config.externalfloppy.exDrives[1], minimig_config.externalfloppy.exDrives[2], minimig_config.externalfloppy.exDrives[3]);
					df[menusub].status = 0;
					menustate = MENU_MINIMIG_MAIN1;
				} else
				if (df[menusub].status & DSK_INSERTED) // eject selected floppy
				{
					df[menusub].status = 0;
					FileClose(&df[menusub].file);
					// Don't delete it, due to race conditions (will be cleaned up later)
					if (df[menusub].fluxFile) df[menusub].fluxFile->closeFile();
					menustate = MENU_MINIMIG_MAIN1;
				}
				else
				{
					df[menusub].status = 0;
					fs_Options = SCANO_DIR;
					fs_MenuSelect = MENU_MINIMIG_ADFFILE_SELECTED;
					fs_MenuCancel = MENU_MINIMIG_MAIN1;
					strcpy(fs_pFileExt, "ADF");
					if (select) SelectFile(Selected_F[menusub], caps_init() ? "ADFSCPIPF": "ADFSCP", fs_Options, fs_MenuSelect, fs_MenuCancel);
					else if (recent_init(0)) menustate = MENU_RECENT1;
				}
			}
			else if (menusub == 4 && (menumask & 0x10))
			{
				if (select || recent)
				{
					fs_Options = SCANO_DIR | SCANO_UMOUNT;
					fs_MenuSelect = MENU_MINIMIG_CD32FILE_START;
					fs_MenuCancel = MENU_MINIMIG_MAIN1;
					strcpy(fs_pFileExt, "ISOCUECHDIMG");
					if (select)
					{
						if (!Selected_CD32[0]) memcpy(Selected_CD32, minimig_config.cd32_drive.filename, sizeof(Selected_CD32));
						SelectFile(Selected_CD32, fs_pFileExt, fs_Options, fs_MenuSelect, fs_MenuCancel, 501);
					}
					else if (recent_init(501)) menustate = MENU_RECENT1;
					break;
				}
			}
			else if (menusub == 5 && (menumask & 0x20))
			{
				if (select || recent)
				{
					fs_Options = SCANO_DIR | SCANO_UMOUNT;
					fs_MenuSelect = MENU_MINIMIG_CDTVFILE_START;
					fs_MenuCancel = MENU_MINIMIG_MAIN1;
					strcpy(fs_pFileExt, "ISOCUECHDIMG");
					if (select)
					{
						if (!Selected_CDTV[0]) memcpy(Selected_CDTV, minimig_config.cdtv_drive.filename, sizeof(Selected_CDTV));
						SelectFile(Selected_CDTV, fs_pFileExt, fs_Options, fs_MenuSelect, fs_MenuCancel, 502);
					}
					else if (recent_init(502)) menustate = MENU_RECENT1;
					break;
				}
			}
			else if (menusub == 6)
			{
				minimig_config.autofire ^= 0x8;
				menustate = MENU_MINIMIG_CHIPSET1;
				minimig_ConfigAutofire(minimig_config.autofire, 0x8);
				menustate = MENU_MINIMIG_MAIN1;
			} else if (menusub == 7)
			{
				// Toggle
				minimig_config.userport = (mm_userportMode)((minimig_config.userport + 1) & 3);
				menustate = MENU_MINIMIG_CHIPSET1;
				minimig_ConfigUserPort(minimig_config.userport);
				usleep(300000);  // wait so it can be detected
				menustate = MENU_MINIMIG_MAIN1;
			}
			else if (select)
			{
				if (menusub == 9)
				{
					menustate = MENU_MINIMIG_DISK1;
					menusub = 0;
				}
				else if (menusub == 10)
				{
					menustate = MENU_MINIMIG_CHIPSET1;
					menusub = 0;
				}
				else if (menusub == 11)
				{
					menustate = MENU_MINIMIG_VIDEO1;
					menusub = 0;
				}
				else if (menusub == 8)
				{
					switch (minimig_config.userport)
					{
						case mmup_mp32pi: menustate = MENU_MT32PI_MAIN1; menusub = 0; break;
						case mmup_misterfloppy: menustate = MENU_MISTERFLOPPY_MAIN1; menusub = 0; break;
						case mmup_snac1:
						case mmup_snac2:
							minimig_config.snac_autofire = (minimig_config.snac_autofire + 1) % 3;
							minimig_ConfigUserPort(minimig_config.userport);
							menustate = MENU_MINIMIG_MAIN1;
							break;
					}
				}
				else if (menusub == 12)
				{
					menusub = 0;
					menustate = MENU_MINIMIG_PRESET1;
				}
				else if (menusub == 13)
				{
					menusub = 0;
					menustate = MENU_MINIMIG_LOADCONFIG1;
				}
				else if (menusub == 14)
				{
					menusub = 0;
					menustate = MENU_MINIMIG_SAVECONFIG1;
				}
				else if (menusub == 15)
				{
					menustate = MENU_NONE1;
					minimig_reset();
				}
				else if (menusub == 16)
				{
					menustate = MENU_NONE1;
				}
			}
		}
		else if (c == KEY_BACKSPACE) // eject all floppies
		{
			for (int i = 0; i < minimig_floppy_active_count(); i++)
			{
				df[i].status = 0;
				FileClose(&df[i].file);
				// We dont delete it, due to race conditions
				if (df[i].fluxFile) df[i].fluxFile->closeFile();
			}
			menustate = MENU_MINIMIG_MAIN1;
		}
		else if (right)
		{
			menustate = MENU_COMMON1;
			menusub = 0;
		}
		else if (left)
		{
			menustate = MENU_MISC1;
			menusub = 3;
		}
		break;

	case MENU_MINIMIG_ADFFILE_SELECTED:
		if (minimig_config.floppy.drives == 4)
		{
			menustate = MENU_MINIMIG_MAIN1;
			if (!mgl->done)
			{
				mgl->state = 3;
				menustate = MENU_NONE1;
			}
			break;
		}
		if (!mgl->done)
		{
			const char *p = mgl->item[mgl->current].path;
			if (p[0] == '/') snprintf(selPath, sizeof(selPath), "%s", p);
			else if (p[0] == '.' && p[1] == '.') snprintf(selPath, sizeof(selPath), "%s/%s", getRootDir(), p);
			else snprintf(selPath, sizeof(selPath), "%s/%s", HomeDir(), p);
			// Update /tmp/ files to reflect the actual file being loaded by MGL
			if (cfg.log_file_entry)
			{
				const char *fname = strrchr(selPath, '/');
				MakeFile("/tmp/FULLPATH", selPath);
				MakeFile("/tmp/CURRENTPATH", fname ? fname + 1 : selPath);
				MakeFile("/tmp/FILESELECT", "selected");
			}
		}
		memcpy(Selected_F[menusub], selPath, sizeof(Selected_F[menusub]));
		if (mgl->done) recent_update(SelectedDir, selPath, SelectedLabel, 0);
		InsertFloppy(&df[menusub], selPath);
		menustate = MENU_MINIMIG_MAIN1;
		if (!mgl->done)
		{
			mgl->state = 3;
			menustate = MENU_NONE1;
		}
		break;

	case MENU_MINIMIG_LOADCONFIG1:
		helptext_idx = 0;
		if (parentstate != menustate) menumask = 0x400;

		parentstate = menustate;
		OsdSetTitle("Load config", 0);

		m = 0;
		OsdWrite(m++, "", 0, 0);
		OsdWrite(m++, " Startup config:");
		for (uint i = 0; i < 10; i++)
		{
			const char *info = minimig_get_cfg_info(i, menusub != i);
			static char name[128];

			if (info)
			{
				menumask |= 1 << i;
				sprintf(name, "  %s", strlen(info) ? info : "NO INFO");
				char *p = strchr(name, '\n');
				if (p) *p = 0;
				OsdWrite(m++, name, menusub == i);

				if (menusub == i && p)
				{
					sprintf(name, "  %s", strchr(info, '\n') + 1);
					OsdWrite(m++, name, 1, !(menumask & (1 << i)));
				}
			}

			if (!i)
			{
				OsdWrite(m++, "", 0, 0);
				m = 4;
				OsdWrite(m++, " Other configs:");
			}
		}

		while (m < OsdGetSize() - 1) OsdWrite(m++);
		OsdWrite(OsdGetSize() - 1, STD_BACK, menusub == 10, 0);

		menustate = MENU_MINIMIG_LOADCONFIG2;
		break;

	case MENU_MINIMIG_LOADCONFIG2:
		if (down)
		{
			if (menusub < 9) menusub++;
			menustate = MENU_MINIMIG_LOADCONFIG1;
		}
		else if (select)
		{
			if (menusub < 10)
			{
				OsdDisable();
				minimig_cfg_load(menusub);
				menustate = MENU_NONE1;
			}
			else
			{
				menustate = MENU_MINIMIG_MAIN1;
				menusub = 13;
			}
		}
		if (menu || left)
		{
			menustate = MENU_MINIMIG_MAIN1;
			menusub = 13;
		}
		break;

	case MENU_MINIMIG_SAVECONFIG1:
		helptext_idx = 0;
		menumask = 0x7ff;
		parentstate = menustate;
		OsdSetTitle("Save config", 0);

		m = 0;
		OsdWrite(m++, "", 0, 0);
		OsdWrite(m++, " Startup config:");
		for (uint i = 0; i < 10; i++)
		{
			const char *info = minimig_get_cfg_info(i, menusub != i);
			static char name[128];

			if (info)
			{
				sprintf(name, "  %s", strlen(info) ? info : "NO INFO");
				char *p = strchr(name, '\n');
				if (p) *p = 0;
				OsdWrite(m++, name, menusub == i);
				if (menusub == i && p)
				{
					sprintf(name, "  %s", strchr(info, '\n') + 1);
					OsdWrite(m++, name, 1);
				}
			}
			else
			{
				OsdWrite(m++, "  < EMPTY >", menusub == i);
			}

			if (!i)
			{
				OsdWrite(m++, "", 0, 0);
				m = 4;
				OsdWrite(m++, " Other configs:");
			}
		}

		while (m < OsdGetSize() - 1) OsdWrite(m++);
		OsdWrite(OsdGetSize() - 1, STD_BACK, menusub == 10, 0);

		menustate = MENU_MINIMIG_SAVECONFIG2;
		break;

	case MENU_MINIMIG_SAVECONFIG2:
		if (select)
		{
			int fastcfg = ((minimig_config.memory >> 4) & 0x03) | ((minimig_config.memory & 0x80) >> 5);
			sprintf(minimig_config.info, "%s/%s/%s%s %s%s%s%s%s%s\n",
				config_cpu_msg[minimig_config.cpu & 0x03] + 2,
				config_chipset_msg[(minimig_config.chipset >> 2) & 7],
				minimig_config.chipset & CONFIG_NTSC ? "N" : "P",
				((minimig_config.ide_cfg & 1) && (minimig_config.hardfile[0].cfg ||
					minimig_config.hardfile[1].cfg ||
					minimig_config.hardfile[2].cfg ||
					minimig_config.hardfile[3].cfg)) ? "/HD" : "",
				config_memory_chip_msg[minimig_config.memory & 0x03],
				fastcfg ? "+" : "",
				fastcfg ? config_memory_fast_msg[((minimig_config.cpu & 0x23) != 0x23 && (minimig_config.cpu & 2)) ? 1 : 0][fastcfg] : "",
				((minimig_config.memory >> 2) & 0x03) ? "+" : "",
				((minimig_config.memory >> 2) & 0x03) ? config_memory_slow_msg[(minimig_config.memory >> 2) & 0x03] : "",
				(minimig_config.memory & 0x40) ? ((minimig_get_extcfg() & MINIMIG_EXTCFG_AR) ? " AR" : " HRT") : ""
			);

			char *p = strrchr(minimig_config.kickstart, '/');
			if (!p) p = minimig_config.kickstart;
			else p++;

			strncat(minimig_config.info, p, sizeof(minimig_config.info) - strlen(minimig_config.info) - 1);
			minimig_config.info[sizeof(minimig_config.info) - 1] = 0;

			if (menusub<10) minimig_cfg_save(menusub);
			menustate = MENU_MINIMIG_MAIN1;
			menusub = 14;
		}
		else
		if (menu || left) // exit menu
		{
			menustate = MENU_MINIMIG_MAIN1;
			menusub = 14;
		}
		break;

	case MENU_MINIMIG_PRESET1:
		helptext_idx = 0;
		menumask = 0x100;
		parentstate = menustate;
		OsdSetTitle("Load preset", 0);

		if (minimig_cfg_available(CONFIG_PRESET_A500)) menumask |= 1;
		if (minimig_cfg_available(CONFIG_PRESET_A600)) menumask |= 2;
		if (minimig_cfg_available(CONFIG_PRESET_A1200)) menumask |= 4;
		if (minimig_cfg_available(CONFIG_PRESET_CDTV)) menumask |= 8;
		if (minimig_cfg_available(CONFIG_PRESET_CD32)) menumask |= 16;

		m = 0;
		OsdWrite(m++, "", 0, 0);
		OsdWrite(m++, " A500  OCS ChipRAM 512KB", menusub == 0, !(menumask & 1));
		OsdWrite(m++, " A600  ECS ChipRAM 1MB", menusub == 1, !(menumask & 2));
		OsdWrite(m++, " A1200 AGA ChipRAM 2MB", menusub == 2, !(menumask & 4));
		OsdWrite(m++, "", 0, 0);
		OsdWrite(m++, " CDTV  ECS ChipRAM 1MB", menusub == 3, !(menumask & 8));
		OsdWrite(m++, " CD32  AGA ChipRAM 2MB", menusub == 4, !(menumask & 16));

		while (m < OsdGetSize() - 1) OsdWrite(m++);
		OsdWrite(OsdGetSize() - 1, STD_BACK, menusub == 8, 0);
		menustate = MENU_MINIMIG_PRESET2;
		break;

	case MENU_MINIMIG_PRESET2:
		if (select)
		{
			if (menusub < 8)
			{
				switch (menusub)
				{
				case 0:
					minimig_cfg_set(CONFIG_PRESET_A500);
					break;

				case 1:
					minimig_cfg_set(CONFIG_PRESET_A600);
					break;

				case 2:
					minimig_cfg_set(CONFIG_PRESET_A1200);
					break;

				case 3:
					minimig_cfg_set(CONFIG_PRESET_CDTV);
					break;

				case 4:
					minimig_cfg_set(CONFIG_PRESET_CD32);
					break;
				}
				minimig_reset();
				menustate = MENU_MINIMIG_MAIN1;
				menusub = 0;
			}
			else if (menusub == 8)
			{
				menustate = MENU_MINIMIG_MAIN1;
				menusub = 12;
			}
		}
		if (menu || left)
		{
			menustate = MENU_MINIMIG_MAIN1;
			menusub = 12;
		}
		break;

	case MENU_MINIMIG_CHIPSET1:
		helptext_idx = HELPTEXT_CHIPSET;
		menumask = 0x1FFF;
		OsdSetTitle("System");
		parentstate = menustate;

		m = 0;
		strcpy(s, " CPU      : ");
		strcat(s, ((minimig_config.cpu & 0x23) == 0x23) ? "68EC020" : ((minimig_config.cpu & 0x23) == 0x22) ? "68EC030" : config_cpu_msg[minimig_config.cpu & 0x03]);
		if ((minimig_config.cpu & 0x03) == 0x02 || (minimig_config.cpu & 0x23) == 0x03) strcat(s, ((minimig_config.cpu & 0xc0) == 0x40) ? " 40MHz" : ((minimig_config.cpu & 0xc0) == 0x80) ? " 50MHz" : " Max");
		OsdWrite(m++, s, menusub == 0, 0);

		OsdWrite(m++, "", 0, 0);
		strcpy(s, " Chipset  : ");
		strcat(s, config_chipset_msg[(minimig_config.chipset >> 2) & 7]);
		OsdWrite(m++, s, menusub == 1, 0);
		strcpy(s, " ChipRAM  : ");
		strcat(s, config_memory_chip_msg[minimig_config.memory & 0x03]);
		OsdWrite(m++, s, menusub == 2, 0);
		strcpy(s, " FastRAM  : ");
		strcat(s, config_memory_fast_msg[((minimig_config.cpu & 0x23) != 0x23 && (minimig_config.cpu & 2)) ? 1 : 0][((minimig_config.memory >> 4) & 0x03) | ((minimig_config.memory & 0x80) >> 5)]);
		OsdWrite(m++, s, menusub == 3, 0);
		strcpy(s, " SlowRAM  : ");
		strcat(s, config_memory_slow_msg[(minimig_config.memory >> 2) & 0x03]);
		OsdWrite(m++, s, menusub == 4, 0);

		OsdWrite(m++, "", 0, 0);
		strcpy(s, " ROM      : ");
		{
			char *path = HomeDir();
			int len = strlen(path);
			char *name = minimig_config.kickstart;
			if (!strncasecmp(name, path, len))  name += len + 1;
			strncat(s, name, 20);
		}
		OsdWrite(m++, s, menusub == 5, 0);
		strcpy(s, " Ext.ROM  : ");
		{
			char *path = HomeDir();
			int len = strlen(path);
			const char *name = minimig_get_extrom();
			if (!name[0]) {
				strcat(s, "<none>");
			} else {
				if (!strncasecmp(name, path, len)) name += len + 1;
				strncat(s, name, 20);
			}
		}
		OsdWrite(m++, s, menusub == 6, 0);
		// the cartridge: HRTmon or the Action Replay (AR5, DeMoN v2)
		strcpy(s, " Cartridge: ");
		strcat(s, !(minimig_config.memory & 0x40) ? "Off" :
			(minimig_get_extcfg() & MINIMIG_EXTCFG_AR) ? "Action Replay" : "HRTmon");
		OsdWrite(m++, s, menusub == 7, 0);

		OsdWrite(m++, "", 0, 0);
		strcpy(s, " Joystick : ");
		strcat(s, config_joystick_mode[(minimig_config.autofire & 6) >> 1]);
		OsdWrite(m++, s, menusub == 8, 0);
		strcpy(s, " Ethernet : ");
		strcat(s, a2065_iface_msg(a2065_get_iface()));
		OsdWrite(m++, s, menusub == 9, 0);
		sprintf(s, " Toccata  : %s", (minimig_get_extcfg() & MINIMIG_EXTCFG_NO_TOCCATA) ? "Off" : "On");
		OsdWrite(m++, s, menusub == 10, 0);
		sprintf(s, " FDD Turbo: %s", minimig_config.floppy.speed ? "On" : "Off");
		OsdWrite(m++, s, menusub == 11, 0);

		for (int i = m; i < OsdGetSize() - 1; i++) OsdWrite(i, "", 0, 0);
		OsdWrite(OsdGetSize() - 1, STD_BACK, menusub == 12, 0);

		menustate = MENU_MINIMIG_CHIPSET2;
		break;

	case MENU_MINIMIG_CHIPSET2:
		saved_menustate = MENU_MINIMIG_CHIPSET1;

		if (select || minus || plus)
		{
			if (menusub == 0)
			{
				static const unsigned char cpu_steps[10] = { 0, 1, 0x23, 3, 0x62, 0xa2, 0x22, 0x42, 0x82, 0x02 };
				int step = ((minimig_config.cpu & 3) == 0)       ? 0 :
				           ((minimig_config.cpu & 3) == 1)       ? 1 :
				           ((minimig_config.cpu & 0x23) == 0x23) ? 2 :
				           ((minimig_config.cpu & 0x23) == 3)    ? 3 :
				           ((minimig_config.cpu & 0xe3) == 0x62) ? 4 :
				           ((minimig_config.cpu & 0xe3) == 0xa2) ? 5 :
				           ((minimig_config.cpu & 0x23) == 0x22) ? 6 :
				           ((minimig_config.cpu & 0xc0) == 0x40) ? 7 :
				           ((minimig_config.cpu & 0xc0) == 0x80) ? 8 : 9;

				step = (step + (minus ? 9 : 1)) % 10;

				menustate = MENU_MINIMIG_CHIPSET1;
				minimig_config.cpu = (minimig_config.cpu & 0x1c) | cpu_steps[step];
				minimig_ConfigCPU(minimig_config.cpu);
			}
			else if (menusub == 1)
			{
				if (minus)
				{
					switch (minimig_config.chipset & 0x1c)
					{
					case (CONFIG_AGA | CONFIG_ECS):
						minimig_config.chipset = (minimig_config.chipset & 3) | CONFIG_ECS;
						break;
					case CONFIG_ECS:
						minimig_config.chipset = (minimig_config.chipset & 3) | CONFIG_A1000;
						break;
					case CONFIG_A1000:
						minimig_config.chipset = (minimig_config.chipset & 3) | 0;
						break;
					case 0:
						minimig_config.chipset = (minimig_config.chipset & 3) | CONFIG_AGA | CONFIG_ECS;
						break;
					}
				}
				else
				{
					switch (minimig_config.chipset & 0x1c)
					{
					case 0:
						minimig_config.chipset = (minimig_config.chipset & 3) | CONFIG_A1000;
						break;
					case CONFIG_A1000:
						minimig_config.chipset = (minimig_config.chipset & 3) | CONFIG_ECS;
						break;
					case CONFIG_ECS:
						minimig_config.chipset = (minimig_config.chipset & 3) | CONFIG_AGA | CONFIG_ECS;
						break;
					case (CONFIG_AGA | CONFIG_ECS):
						minimig_config.chipset = (minimig_config.chipset & 3) | 0;
						break;
					}
				}

				minimig_ConfigChipset(&minimig_config);
				menustate = MENU_MINIMIG_CHIPSET1;
			}
			else if (menusub == 2)
			{
				minimig_config.memory = ((minimig_config.memory + (minus ? -1 : 1)) & 0x03) | (minimig_config.memory & ~0x03);
				menustate = MENU_MINIMIG_CHIPSET1;
			}
			else if (menusub == 3)
			{
				int c = (((minimig_config.memory >> 4) & 0x03) | ((minimig_config.memory & 0x80) >> 5));
				if (minus)
				{
					c--;
					if (c < 0) c = 5;
					if (!((minimig_config.cpu & 0x23) != 0x23 && (minimig_config.cpu & 2)) && c > 3) c = 3;
				}
				else
				{
					c++;
					if (c > 5) c = 0;
					if (!((minimig_config.cpu & 0x23) != 0x23 && (minimig_config.cpu & 2)) && c > 3) c = 0;
				}
				minimig_config.memory = ((c << 4) & 0x30) | ((c << 5) & 0x80) | (minimig_config.memory & ~0xB0);
				menustate = MENU_MINIMIG_CHIPSET1;
			}
			else if (menusub == 4)
			{
				minimig_config.memory = ((minimig_config.memory + (minus ? -4 : 4)) & 0x0C) | (minimig_config.memory & ~0x0C);
				menustate = MENU_MINIMIG_CHIPSET1;
			}
			else if (menusub == 8)
			{
				uint8_t x = (minimig_config.autofire & 6) >> 1;
				if (minus)
				{
					x = (x - 1) & 3;
					if (x == 3) x = 2;
				}
				else
				{
					x = (x + 1) & 3;
					if (x == 3) x = 0;
				}

				minimig_config.autofire = (minimig_config.autofire & ~6) | (x << 1);
				menustate = MENU_MINIMIG_CHIPSET1;
				minimig_ConfigAutofire(minimig_config.autofire, 6);
			}
			else if (menusub == 5 && select)
			{
				ioctl_index = 1;
				strcpy(Selected_F[4], minimig_config.kickstart);
				SelectFile(Selected_F[4], "ROM", SCANO_DIR, MENU_MINIMIG_ROMFILE_SELECTED, MENU_MINIMIG_CHIPSET1);
			}
			else if (menusub == 6)
			{
				if (minus)
				{
					minimig_set_extrom((char *)"");
					menustate = MENU_MINIMIG_CHIPSET1;
				}
				else if (select)
				{
					ioctl_index = 1;
					strcpy(Selected_F[5], minimig_config.kickstart + strlen(minimig_config.kickstart) + 1);
					SelectFile(Selected_F[5], "ROM", SCANO_DIR | SCANO_UMOUNT, MENU_MINIMIG_EXTROMFILE_SELECTED, MENU_MINIMIG_CHIPSET1);
				}
			}
			else if (menusub == 7)
			{
				// Off -> HRTmon -> Action Replay -> Off; kept in the config and
				// sent to the core at the next reset, with the cartridge's image
				int c = !(minimig_config.memory & 0x40) ? 0 : (minimig_get_extcfg() & MINIMIG_EXTCFG_AR) ? 2 : 1;
				c = (c + (minus ? 2 : 1)) % 3;
				minimig_config.memory = (minimig_config.memory & ~0x40) | (c ? 0x40 : 0);
				if (c == 2) minimig_config.ext_cfg2 |= MINIMIG_EXTCFG_AR >> 16;
				else minimig_config.ext_cfg2 &= ~(MINIMIG_EXTCFG_AR >> 16);
				menustate = MENU_MINIMIG_CHIPSET1;
			}
			else if (menusub == 9)
			{
				// A2065 ethernet: OFF -> eth0 -> eth1 -> macvlan -> tap0,
				// skipping anything this box cannot support (no second NIC,
				// no tun driver, no macvlan). OFF and eth0 always qualify, so
				// the walk always lands somewhere.
				int m2 = a2065_get_iface();
				for (int i = 0; i < A2065_MODES; i++)
				{
					m2 = minus ? (m2 + A2065_MODES - 1) % A2065_MODES
					           : (m2 + 1) % A2065_MODES;
					if (a2065_mode_available(m2)) break;
				}
				a2065_set_iface(m2);
				menustate = MENU_MINIMIG_CHIPSET1;
			}
			else if (menusub == 10)
			{
				minimig_set_extcfg(minimig_get_extcfg() ^ MINIMIG_EXTCFG_NO_TOCCATA);
				menustate = MENU_MINIMIG_CHIPSET1;
			}
			else if (menusub == 11 && select)
			{
				minimig_config.floppy.speed ^= 1;
				minimig_ConfigFloppy(minimig_config.floppy.drives, minimig_config.floppy.speed);
				menustate = MENU_MINIMIG_CHIPSET1;
			}
			else if (menusub == 12)
			{
				menustate = MENU_MINIMIG_MAIN1;
				menusub = 10;
			}
		}

		if (menu)
		{
			menustate = MENU_NONE1;
		}
		else if (back || left)
		{
			menustate = MENU_MINIMIG_MAIN1;
			menusub = 10;
		}
		break;

	case MENU_MINIMIG_ROMFILE_SELECTED:
		memcpy(Selected_F[4], selPath, sizeof(Selected_F[4]));
		minimig_set_kickstart(selPath);
		menustate = MENU_MINIMIG_CHIPSET1;
		break;

	case MENU_MINIMIG_EXTROMFILE_SELECTED:
		memcpy(Selected_F[5], selPath, sizeof(Selected_F[5]));
		minimig_set_extrom(selPath);
		menustate = MENU_MINIMIG_CHIPSET1;
		break;

	case MENU_MINIMIG_DISK1:
		helptext_idx = HELPTEXT_HARDFILE;
		OsdSetTitle("Drives");
		parentstate = MENU_MINIMIG_DISK1;

		while (1)
		{
			m = 0;
			if (!menusub) firstmenu = 0;
			adjvisible = 0;
			menumask = 0x8020;

			MenuWrite(m++, "", 0, 0);

			if (is_minimig() == 2)
			{
				int cd32_on = minimig_config.cd32_drive.cfg ? 1 : 0;
				int cdtv_on = minimig_config.cdtv_drive.cfg ? 1 : 0;

				menumask |= 1;
				if (cd32_on) menumask |= 2;

				menumask |= 4;
				if (cdtv_on) menumask |= 8;

				if (cd32_on || cdtv_on) menumask |= 0x10;

				strcpy(s, " CD32 drive       : ");
				strcat(s, cd32_on ? "Enabled" : "Disabled");
				MenuWrite(m++, s, menusub == 0, 0);
				if (cd32_on)
				{
					if (minimig_config.cd32_drive.filename[0])
					{
						strcpy(s, "                                ");
						char *path = HomeDir();
						int len = strlen(path);
						char *name = minimig_config.cd32_drive.filename;
						if (!strncasecmp(name, path, len)) name += len + 1;
						strncpy(&s[3], name, 25);
					}
					else strcpy(s, "   ** not selected **");
					MenuWrite(m++, s, cd32_on ? (menusub == 1) : 0, !cd32_on);
					MenuWrite(m++);
				}

				strcpy(s, " CDTV drive       : ");
				strcat(s, cdtv_on ? "Enabled" : "Disabled");
				MenuWrite(m++, s, menusub == 2, 0);

				if (cdtv_on)
				{
					if (minimig_config.cdtv_drive.filename[0])
					{
						strcpy(s, "                                ");
						char *path = HomeDir();
						int len = strlen(path);
						char *name = minimig_config.cdtv_drive.filename;
						if (!strncasecmp(name, path, len)) name += len + 1;
						strncpy(&s[3], name, 25);
					}
					else strcpy(s, "   ** not selected **");
					MenuWrite(m++, s, cdtv_on ? (menusub == 3) : 0, !cdtv_on);
				}

				if (cd32_on || cdtv_on)
				{
					MenuWrite(m++);
					strcpy(s, " CD read speed    : ");
					strcat(s, config_cdspeed_msg[(minimig_get_extcfg() >> 21) & 3]);
					MenuWrite(m++, s, menusub == 4, 0);
				}

				MenuWrite(m++);
			}
			else
			{
				if (!menusub) menusub = 5;
			}

			int ide_on = (minimig_config.ide_cfg & 1) ? 1 : 0;
			if (ide_on)  menumask |= 0x2AC0;

			strcpy(s, " IDE A600/A1200   : ");
			strcat(s, ide_on ? "Enabled" : "Disabled");
			MenuWrite(m++, s, menusub == 5, 0);

			if (ide_on)
			{
				strcpy(s, " Fast-IDE (68020) : ");
				strcat(s, (minimig_config.ide_cfg & 0x20) ? "Off" : "On ");
				MenuWrite(m++, s, menusub == 6, !ide_on || !(minimig_config.cpu & 2));
				if (!(minimig_config.cpu & 2)) menumask &= ~0x40;

				uint n = 7, t = 0x100;
				for (uint i = 0; i < 4; i++)
				{
					strcpy(s, (i & 2) ? " \x1bSec. " : " \x1bPri. ");
					strcat(s, (i & 1) ? " Slave: " : "Master: ");
					strcat(s, (minimig_config.hardfile[i].cfg == 2) ? "Removable/CD" : minimig_config.hardfile[i].cfg ? "Fixed/HDD" : "Disabled");
					MenuWrite(m++, s, ide_on ? (menusub == n++) : 0, !ide_on);
					if (minimig_config.hardfile[i].filename[0])
					{
						strcpy(s, "                                ");
						char *path = HomeDir();
						int len = strlen(path);
						char *name = minimig_config.hardfile[i].filename;
						if (!strncasecmp(name, path, len))  name += len + 1;
						strncpy(&s[3], name, 25);
					}
					else
					{
						strcpy(s, "   ** not selected **");
					}
					enable = ide_on && minimig_config.hardfile[i].cfg;
					if (enable) menumask |= t;	// Make hardfile selectable
					MenuWrite(m++, s, menusub == n++, enable == 0);
					t <<= 2;
				}
			}

			while (m - firstmenu < OsdGetSize() - 1) MenuWrite(m++);
			MenuWrite(m++, STD_BACK, menusub == 15, 0);

			menustate = MENU_MINIMIG_DISK2;

			if (!adjvisible) break;
			firstmenu += adjvisible;
		}
		break;

	case MENU_MINIMIG_DISK2:
		saved_menustate = MENU_MINIMIG_DISK1;

		if (select || recent || minus || plus)
		{
			if (menusub == 0)
			{
				if (select || minus || plus)
				{
					minimig_config.cd32_drive.cfg = minimig_config.cd32_drive.cfg ? 0 : 1;
					minimig_cd_drive_open(0, minimig_config.cd32_drive.cfg ? minimig_config.cd32_drive.filename : "");
					menustate = MENU_MINIMIG_DISK1;
				}
			}
			else if (menusub == 1 && minimig_config.cd32_drive.cfg)
			{
				if (select || recent)
				{
					fs_Options = SCANO_DIR | SCANO_UMOUNT;
					fs_MenuSelect = MENU_MINIMIG_CD32FILE_SELECTED;
					fs_MenuCancel = MENU_MINIMIG_DISK1;
					strcpy(fs_pFileExt, "ISOCUECHDIMG");
					if (select)
					{
						if (!Selected_CD32[0]) memcpy(Selected_CD32, minimig_config.cd32_drive.filename, sizeof(Selected_CD32));
						SelectFile(Selected_CD32, fs_pFileExt, fs_Options, fs_MenuSelect, fs_MenuCancel, 501);
					}
					else if (recent_init(501)) menustate = MENU_RECENT1;
				}
			}
			else if (menusub == 2)
			{
				if (select || minus || plus)
				{
					minimig_config.cdtv_drive.cfg = minimig_config.cdtv_drive.cfg ? 0 : 1;
					minimig_cd_drive_open(1, minimig_config.cdtv_drive.cfg ? minimig_config.cdtv_drive.filename : "");
					menustate = MENU_MINIMIG_DISK1;
				}
			}
			else if (menusub == 3 && minimig_config.cdtv_drive.cfg)
			{
				if (select || recent)
				{
					fs_Options = SCANO_DIR | SCANO_UMOUNT;
					fs_MenuSelect = MENU_MINIMIG_CDTVFILE_SELECTED;
					fs_MenuCancel = MENU_MINIMIG_DISK1;
					strcpy(fs_pFileExt, "ISOCUECHDIMG");
					if (select)
					{
						if (!Selected_CDTV[0]) memcpy(Selected_CDTV, minimig_config.cdtv_drive.filename, sizeof(Selected_CDTV));
						SelectFile(Selected_CDTV, fs_pFileExt, fs_Options, fs_MenuSelect, fs_MenuCancel, 502);
					}
					else if (recent_init(502)) menustate = MENU_RECENT1;
				}
			}
			else if (menusub == 4 && (minimig_config.cd32_drive.cfg || minimig_config.cdtv_drive.cfg))
			{
				if (select || minus || plus)
				{
					int mode = (minimig_get_extcfg() >> 21) & 3;
					if (minus) mode = (mode <= 0) ? 3 : (mode - 1);
					else mode = (mode >= 3) ? 0 : (mode + 1);
					minimig_set_extcfg((minimig_get_extcfg() & ~0x600000) | (mode << 21));
					menustate = MENU_MINIMIG_DISK1;
				}
			}
			else if (menusub == 5)
			{
				if (select || minus || plus)
				{
					minimig_config.ide_cfg ^= 1;
					menustate = MENU_MINIMIG_DISK1;
				}
			}
			else if (menusub == 6)
			{
				if (select)
				{
					minimig_config.ide_cfg ^= 0x20;
					menustate = MENU_MINIMIG_DISK1;
				}
			}
			else if (menusub < 15)
			{
				if (menusub & 1)
				{
					if (select || minus || plus)
					{
						int idx = (menusub - 7) / 2;
						if (minus)
						{
							if (!minimig_config.hardfile[idx].cfg) minimig_config.hardfile[idx].cfg = 2;
							else minimig_config.hardfile[idx].cfg--;
						}
						else
						{
							minimig_config.hardfile[idx].cfg++;
							if (minimig_config.hardfile[idx].cfg > 2) minimig_config.hardfile[idx].cfg = 0;
						}
						menustate = MENU_MINIMIG_DISK1;
					}
				}
				else if(select || recent)
				{
					fs_Options = SCANO_DIR | SCANO_UMOUNT;
					fs_MenuSelect = MENU_MINIMIG_HDFFILE_SELECTED;
					fs_MenuCancel = MENU_MINIMIG_DISK1;
					int idx = (menusub - 8) / 2;
					strcpy(fs_pFileExt, (minimig_config.hardfile[idx].cfg == 2) ? "ISOCUECHDIMG" : "HDFVHDIMGDSK");
					if (select)
					{
						if (!Selected_S[idx][0]) memcpy(Selected_S[idx], minimig_config.hardfile[idx].filename, sizeof(Selected_S[idx]));
						SelectFile(Selected_S[idx], fs_pFileExt, fs_Options, fs_MenuSelect, fs_MenuCancel, 500);
					}
					else if (recent_init(500)) menustate = MENU_RECENT1;
				}
			}
			else if (menusub == 15 && select) // return to previous menu
			{
				firstmenu = 0;
				menustate = MENU_MINIMIG_MAIN1;
				menusub = 9;
			}
		}

		if (menu)
		{
			menustate = MENU_NONE1;
		}
		else if (back || left)
		{
			firstmenu = 0;
			menustate = MENU_MINIMIG_MAIN1;
			menusub = 9;
		}
		break;

	case MENU_MINIMIG_HDFFILE_SELECTED:
		{
			memcpy(Selected_S[(menusub - 8) / 2], selPath, sizeof(Selected_S[(menusub - 2) / 2]));
			recent_update(SelectedDir, selPath, SelectedLabel, 500);
			int num = (menusub - 8) / 2;
			uint len = strlen(selPath);
			if (len > sizeof(minimig_config.hardfile[num].filename) - 1) len = sizeof(minimig_config.hardfile[num].filename) - 1;
			if(len) memcpy(minimig_config.hardfile[num].filename, selPath, len);
			minimig_config.hardfile[num].filename[len] = 0;

			if (ide_is_placeholder(num))
			{
				ide_open(num, minimig_config.hardfile[num].filename);
			}

			menustate = MENU_MINIMIG_DISK1;
		}
		break;

	case MENU_MINIMIG_CD32FILE_SELECTED:
		{
			memcpy(Selected_CD32, selPath, sizeof(Selected_CD32));
			recent_update(SelectedDir, selPath, SelectedLabel, 501);

			uint len = strlen(selPath);
			if (len > sizeof(minimig_config.cd32_drive.filename) - 1) len = sizeof(minimig_config.cd32_drive.filename) - 1;
			if (len) memcpy(minimig_config.cd32_drive.filename, selPath, len);
			minimig_config.cd32_drive.filename[len] = 0;
			minimig_cd_drive_open(0, minimig_config.cd32_drive.filename);
			menustate = MENU_MINIMIG_DISK1;
		}
		break;

	case MENU_MINIMIG_CD32FILE_START:
		{
			if (!mgl->done)
			{
				const char *p = mgl->item[mgl->current].path;
				if (p[0] == '/') snprintf(selPath, sizeof(selPath), "%s", p);
				else if (p[0] == '.' && p[1] == '.') snprintf(selPath, sizeof(selPath), "%s/%s", getRootDir(), p);
				else snprintf(selPath, sizeof(selPath), "%s/%s", HomeDir(), p);
			}

			if (!selPath[0])
			{
				minimig_config.cd32_drive.filename[0] = 0;
				minimig_cd_drive_open(0, "");
				menustate = MENU_MINIMIG_MAIN1;

				break;
			}
			memcpy(Selected_CD32, selPath, sizeof(Selected_CD32));
			if (mgl->done) recent_update(SelectedDir, selPath, SelectedLabel, 501);

			uint len = strlen(selPath);
			if (len > sizeof(minimig_config.cd32_drive.filename) - 1) len = sizeof(minimig_config.cd32_drive.filename) - 1;
			if (len) memcpy(minimig_config.cd32_drive.filename, selPath, len);
			minimig_config.cd32_drive.filename[len] = 0;
			minimig_cfg_set(CONFIG_PRESET_CD32);
			minimig_cd_drive_open(0, minimig_config.cd32_drive.filename);
			menustate = MENU_NONE1;
			if (!mgl->done) mgl->state = 3;
			minimig_reset();
		}
		break;

	case MENU_MINIMIG_CDTVFILE_SELECTED:
		{
			memcpy(Selected_CDTV, selPath, sizeof(Selected_CDTV));
			recent_update(SelectedDir, selPath, SelectedLabel, 502);

			uint len = strlen(selPath);
			if (len > sizeof(minimig_config.cdtv_drive.filename) - 1) len = sizeof(minimig_config.cdtv_drive.filename) - 1;
			if (len) memcpy(minimig_config.cdtv_drive.filename, selPath, len);
			minimig_config.cdtv_drive.filename[len] = 0;
			minimig_cd_drive_open(1, minimig_config.cdtv_drive.filename);
			menustate = MENU_MINIMIG_DISK1;
		}
		break;

	case MENU_MINIMIG_CDTVFILE_START:
		{
			if (!mgl->done)
			{
				const char *p = mgl->item[mgl->current].path;
				if (p[0] == '/') snprintf(selPath, sizeof(selPath), "%s", p);
				else if (p[0] == '.' && p[1] == '.') snprintf(selPath, sizeof(selPath), "%s/%s", getRootDir(), p);
				else snprintf(selPath, sizeof(selPath), "%s/%s", HomeDir(), p);
			}

			if (!selPath[0])
			{
				minimig_config.cdtv_drive.filename[0] = 0;
				minimig_cd_drive_open(1, "");
				menustate = MENU_MINIMIG_MAIN1;

				break;
			}
			memcpy(Selected_CDTV, selPath, sizeof(Selected_CDTV));
			if (mgl->done) recent_update(SelectedDir, selPath, SelectedLabel, 502);

			uint len = strlen(selPath);
			if (len > sizeof(minimig_config.cdtv_drive.filename) - 1) len = sizeof(minimig_config.cdtv_drive.filename) - 1;
			if (len) memcpy(minimig_config.cdtv_drive.filename, selPath, len);
			minimig_config.cdtv_drive.filename[len] = 0;
			minimig_cfg_set(CONFIG_PRESET_CDTV);
			minimig_cd_drive_open(1, minimig_config.cdtv_drive.filename);
			menustate = MENU_NONE1;
			if (!mgl->done) mgl->state = 3;
			minimig_reset();
		}
		break;

	case MENU_MINIMIG_VIDEO1:
		menumask = 0x3fff;
		parentstate = menustate;
		helptext_idx = 0; // helptexts[HELPTEXT_VIDEO];

		m = 0;
		OsdSetTitle("Audio & Video");

		strcpy(s, " TV Standard   : ");
		strcat(s, minimig_config.chipset & CONFIG_NTSC ? "NTSC" : "PAL");
		OsdWrite(m++, s, menusub == 0, 0);
		OsdWrite(m++, "", 0, 0);
		strcpy(s, " Scandoubler FX: ");
		strcat(s, config_scanlines_msg[minimig_config.scanlines & 7]);
		OsdWrite(m++, s, menusub == 1, 0);
		strcpy(s, " Video area by : ");
		strcat(s, config_blank_msg[(minimig_config.scanlines >> 6) & 3]);
		OsdWrite(m++, s, menusub == 2, 0);
		strcpy(s, " Aspect Ratio  : ");
		minimig_config.scanlines = (get_ar_name((minimig_config.scanlines >> 4) & 3, s) << 4) | (minimig_config.scanlines & ~0x30);
		OsdWrite(m++, s, menusub == 3, 0);
		strcpy(s, " Pixel Clock   : ");
		strcat(s, (minimig_get_extcfg() & 0x400) ? "Adaptive" : "28MHz");
		OsdWrite(m++, s, menusub == 4, 0);
		strcpy(s, " Scaling       : ");
		strcat(s,config_scale[(minimig_get_extcfg() >> 11) & 7]);
		OsdWrite(m++, s, menusub == 5, 0);
		strcpy(s, " RTG Upscaling : ");
		strcat(s, (minimig_get_extcfg() & 0x4000) ? "HV-Integer" : "Normal");
		OsdWrite(m++, s, menusub == 6, 0);

		OsdWrite(m++);
		strcpy(s, " Stereo mix    : ");
		strcat(s, config_stereo_msg[minimig_config.audio & 3]);
		OsdWrite(m++, s, menusub == 7, 0);
		strcpy(s, " Audio Filter  : ");
		strcat(s, (~minimig_get_extcfg() & 0x10000) ? "Auto(LED)" : (minimig_get_extcfg() & 0x8000) ? "On" : "Off");
		OsdWrite(m++, s, menusub == 8, 0);
		strcpy(s, " Model         : ");
		strcat(s, (minimig_get_extcfg() & 0x20000) ? "A1200" : "A500");
		OsdWrite(m++, s, menusub == 9, 0);
		strcpy(s, " Paula Output  : ");
		strcat(s, (minimig_get_extcfg() & 0x40000) ? "PWM" : "Normal");
		OsdWrite(m++, s, menusub == 10, 0);
		strcpy(s, " Drive Sounds  : ");
		strcat(s, minimig_dsnd_loaded() ? config_dsnd_msg[(minimig_get_extcfg() >> 19) & 3] : "No file");
		OsdWrite(m++, s, menusub == 11, 0);

		OsdWrite(m++, minimig_get_adjust() ? " Finish screen adjustment" : " Adjust screen position", menusub == 12, 0);
		for (; m < OsdGetSize() - 1; m++) OsdWrite(m);
		OsdWrite(OsdGetSize() - 1, STD_BACK, menusub == 13, 0);

		menustate = MENU_MINIMIG_VIDEO2;
		break;

	case MENU_MINIMIG_VIDEO2:
		saved_menustate = MENU_MINIMIG_VIDEO1;
		if (select || minus || plus)
		{
			menustate = MENU_MINIMIG_VIDEO1;
			switch(menusub)
			{
			case 0:
				minimig_config.chipset ^= CONFIG_NTSC;
				minimig_ConfigChipset(&minimig_config);
				break;

			case 1:
				{
					int scanlines = minimig_config.scanlines & 7;
					if (minus)
					{
						scanlines--;
						if (scanlines < 0) scanlines = 4;
					}
					else
					{
						scanlines++;
						if (scanlines > 4) scanlines = 0;
					}
					minimig_config.scanlines = scanlines | (minimig_config.scanlines & 0xf8);
					minimig_ConfigVideo(minimig_config.scanlines);
				}
				break;

			case 2:
				minimig_config.scanlines &= ~0x80;
				minimig_config.scanlines ^= 0x40;
				minimig_ConfigVideo(minimig_config.scanlines);
				break;

			case 3:
				minimig_config.scanlines = (next_ar((minimig_config.scanlines >> 4) & 3, minus) << 4) | (minimig_config.scanlines & ~0x30);
				minimig_ConfigVideo(minimig_config.scanlines);
				break;

			case 4:
				minimig_set_extcfg(minimig_get_extcfg() ^ 0x400);
				break;

			case 5:
				{
					int mode = (minimig_get_extcfg() >> 11) & 7;
					if (minus) mode = (mode <= 0) ? 4 : (mode - 1);
					else mode = (mode >= 4) ? 0 : (mode + 1);
					minimig_set_extcfg((minimig_get_extcfg() & ~0x3800) | (mode << 11));
				}
				break;

			case 6:
				minimig_set_extcfg(minimig_get_extcfg() ^ 0x4000);
				break;

			case 7:
				minimig_config.audio = (minimig_config.audio + (minus ? -1 : 1)) & 3;
				minimig_ConfigAudio(minimig_config.audio);
				break;

			case 8:
				{
					int mode = (minimig_get_extcfg() >> 15) & 3;
					if (minus) mode = (mode == 2) ? 0 : (mode - 1);
					else mode = (mode == 0) ? 2 : (mode + 1);
					minimig_set_extcfg((minimig_get_extcfg() & ~0x18000) | ((mode & 3) << 15));
				}
				break;

			case 9:
				minimig_set_extcfg(minimig_get_extcfg() ^ 0x20000);
				break;

			case 10:
				minimig_set_extcfg(minimig_get_extcfg() ^ 0x40000);
				break;

			case 11:
				if (minimig_dsnd_loaded())
				{
					int mode = (minimig_get_extcfg() >> 19) & 3;
					mode = (mode + (minus ? 3 : 1)) & 3;
					minimig_set_extcfg((minimig_get_extcfg() & ~0x180000) | (mode << 19));
				}
				break;

			case 12:
				if (select)
				{
					menustate = MENU_NONE1;
					minimig_set_adjust(minimig_get_adjust() ? 0 : 1);
				}
				break;

			case 13:
				if (select)
				{
					menustate = MENU_MINIMIG_MAIN1;
					menusub = 11;
				}
				break;
			}
		}
		else if (menu)
		{
			menustate = MENU_NONE1;
		}
		else if (back || left)
		{
			menustate = MENU_MINIMIG_MAIN1;
			menusub = 11;
		}
		break;

		/******************************************************************/
		/* system menu */
		/******************************************************************/
	case MENU_SYSTEM1:
		if (video_fb_state())
		{
			menustate = MENU_NONE1;
			break;
		}

		OsdSetSize(16);
		helptext_idx = 0;
		parentstate = menustate;

		m = 0;
		OsdSetTitle("System Settings", OSD_ARROW_LEFT);
		menumask = (1 << (MENU_SYSTEM_SUB_EXIT + 1)) - 1;

		OsdWrite(m++);
		sprintf(s, "       MiSTer v%s", version + 5);
		{
			char str[8] = {};
			FILE *f = fopen("/MiSTer.version", "r");
			if (f)
			{
				if (fread(str, 6, 1, f)) sprintf(s, " MiSTer v%s,  OS v%s", version + 5, str);
				fclose(f);
			}
		}

		OsdWrite(m++, s);

		{
			uint64_t avail = 0;
			struct statvfs buf;
			memset(&buf, 0, sizeof(buf));
			if (!statvfs(getRootDir(), &buf)) avail = buf.f_bsize * buf.f_bavail;
			if(avail < (10ull*1024*1024*1024)) sprintf(s, "   Available space: %llumb", avail / (1024 * 1024));
			else sprintf(s, "   Available space: %llugb", avail / (1024 * 1024 * 1024));
			OsdWrite(m+2, s, 0, 0);
		}

		OsdWrite(m++, "");
		if (getStorage(0))
		{
			OsdWrite(m++, "        Storage: USB");
			m++;
			OsdWrite(m++, "      Switch to SD card", menusub == 0);
		}
		else
		{
			if (getStorage(1))
			{
				OsdWrite(m++, " No USB found, using SD card");
				m++;
				OsdWrite(m++, "      Switch to SD card", menusub == 0);
			}
			else
			{
				OsdWrite(m++, "      Storage: SD card");
				m++;
				OsdWrite(m++, "        Switch to USB", menusub == 0, !isUSBMounted());
			}
		}
		OsdWrite(m++, "");
		OsdWrite(m++, " Remap keyboard            \x16", menusub == MENU_SYSTEM_SUB_KBDMAP);
		OsdWrite(m++, " Define joypad buttons     \x16", menusub == MENU_SYSTEM_SUB_JOYPAD_MAP);
		OsdWrite(m++, " Define mouse buttons      \x16", menusub == MENU_SYSTEM_SUB_MOUSE_MAP);
		OsdWrite(m++, " Reset joypad/mouse buttons", menusub == MENU_SYSTEM_SUB_JOYPAD_RESET);
		OsdWrite(m++, " Scripts                   \x16", menusub == MENU_SYSTEM_SUB_SCRIPTS);
		OsdWrite(m++, " Help                      \x16", menusub == MENU_SYSTEM_SUB_HELP);
		OsdWrite(m++, "");
		cr = m;
		OsdWrite(m++, " Reboot (hold \x16 cold reboot)", menusub == MENU_SYSTEM_SUB_REBOOT);
		sysinfo_timer = 0;

		reboot_req = 0;

		while(m < OsdGetSize()-1) OsdWrite(m++, "");
		OsdWrite(15, STD_EXIT, menusub == MENU_SYSTEM_SUB_EXIT);
		menustate = MENU_SYSTEM2;
		break;

	case MENU_SYSTEM2:
		if (menu)
		{
			SelectFile("", 0, SCANO_CORES, MENU_CORE_FILE_SELECTED1, MENU_SYSTEM1);
			break;
		}
		else if (select)
		{
			switch (menusub)
			{
			case 0:
				if (getStorage(1) || isUSBMounted()) setStorage(!getStorage(1));
				break;

			case MENU_SYSTEM_SUB_KBDMAP:
				start_map_setting(0);
				menustate = MENU_KBDMAP;
				menusub = 0;
				break;

			case MENU_SYSTEM_SUB_JOYPAD_MAP:
				set_menu_mouse_map(0);
				menustate = MENU_JOYSYSMAP;
				break;

			case MENU_SYSTEM_SUB_MOUSE_MAP:
				set_menu_mouse_map(1);
				menustate = MENU_JOYSYSMAP;
				break;

			case MENU_SYSTEM_SUB_JOYPAD_RESET:
				set_menu_mouse_map(0);
				start_map_setting(SYS_MAP_GAMEPAD_BUTTON_COUNT + 4);
				menustate = MENU_JOYPICK;
				menusub = 0;
				break;

			case MENU_SYSTEM_SUB_SCRIPTS:
				{
					uint8_t confirm[32] = {};
					int match = 0;
					int fd = open("/sys/block/mmcblk0/device/cid", O_RDONLY);
					if (fd >= 0)
					{
						int ret = read(fd, card_cid, 32);
						close(fd);
						if (ret == 32)
						{
							if (FileLoadConfig("script_confirm", confirm, 32))
							{
								match = !memcmp(card_cid, confirm, 32);
							}
						}
					}

					if (match) SelectFile(Selected_F[0], "SH", SCANO_DIR, MENU_SCRIPTS_FB, MENU_SYSTEM1);
					else
					{
						menustate = MENU_SCRIPTS_PRE;
						menusub = 0;
					}
				}
				break;

			case MENU_SYSTEM_SUB_HELP:
				strcpy(Selected_tmp, DOCS_DIR);
				FileCreatePath(Selected_tmp);
				SelectFile(Selected_tmp, "PDFTXTMD ", SCANO_DIR | SCANO_TXT, MENU_DOC_FILE_SELECTED, MENU_NONE1);
				break;

			case MENU_SYSTEM_SUB_REBOOT:
				{
					reboot_req = 1;

					int off = hold_cnt / 3;
					if (off > 5) reboot(1);

					sprintf(s, " Cold Reboot");
					p = s + 5 - off;
					MenuWrite(cr, p, 1, 0);
				}
				break;

			case MENU_SYSTEM_SUB_EXIT:
				menustate = MENU_NONE1;
				break;
			}
		}
		else if (left)
		{
			menustate = MENU_MISC1;
		}

		if (!hold_cnt && reboot_req) fpga_load_rbf(0);
		break;

	case MENU_JOYSYSMAP:
		memset(joy_bnames, 0, sizeof(joy_bnames));
		if (get_menu_mouse_map())
		{
			strcpy(joy_bnames[0], "Mouse Move RIGHT");
			strcpy(joy_bnames[1], "Mouse Move LEFT");
			strcpy(joy_bnames[2], "Mouse Move DOWN");
			strcpy(joy_bnames[3], "Mouse Move UP");
			strcpy(joy_bnames[4], "Mouse Btn Left");
			strcpy(joy_bnames[5], "Mouse Btn Right");
			strcpy(joy_bnames[6], "Mouse Btn Middle");
			strcpy(joy_bnames[7], "Mouse Emu/Sniper");
			joy_bcount = 8;
			start_map_setting(joy_bcount + 4);
		}
		else
		{
			strcpy(joy_bnames[SYS_BTN_A - DPAD_NAMES], "A");
			strcpy(joy_bnames[SYS_BTN_B - DPAD_NAMES], "B");
			strcpy(joy_bnames[SYS_BTN_X - DPAD_NAMES], "X");
			strcpy(joy_bnames[SYS_BTN_Y - DPAD_NAMES], "Y");
			strcpy(joy_bnames[SYS_BTN_L - DPAD_NAMES], "L");
			strcpy(joy_bnames[SYS_BTN_R - DPAD_NAMES], "R");
			strcpy(joy_bnames[SYS_MAP_BTN_L2 - DPAD_NAMES], "L2");
			strcpy(joy_bnames[SYS_MAP_BTN_L2 - DPAD_NAMES + 1], "R2");
			strcpy(joy_bnames[SYS_MAP_BTN_L2 - DPAD_NAMES + 2], "L3");
			strcpy(joy_bnames[SYS_MAP_BTN_L2 - DPAD_NAMES + 3], "R3");
			strcpy(joy_bnames[SYS_MAP_BTN_SELECT - DPAD_NAMES], "Select");
			strcpy(joy_bnames[SYS_MAP_BTN_SELECT - DPAD_NAMES + 1], "Start");
			strcpy(joy_bnames[SYS_MAP_POS_OSD - DPAD_NAMES], "Menu");
			strcpy(joy_bnames[SYS_MAP_POS_OSD - DPAD_NAMES + 1], "Menu: OK");
			strcpy(joy_bnames[SYS_MAP_POS_OSD - DPAD_NAMES + 2], "Menu: Back");
			joy_bcount = SYS_MAP_GAMEPAD_BUTTON_COUNT;
			start_map_setting(joy_bcount + 4); // + dpad
		}
		menustate = MENU_JOYDIGMAP;
		menusub = 0;
		break;

	case MENU_LGCAL:
		helptext_idx = 0;
		OsdSetTitle("Lightgun Calibration", 0);
		for (int i = 0; i < OsdGetSize(); i++) OsdWrite(i);
		OsdWrite(9,  "     Point to the edge of");
		OsdWrite(10, "   screen and press trigger");
		OsdWrite(11, "         to confirm");
		OsdWrite(OsdGetSize() - 1, "           Cancel", menusub == 0, 0);
		gun_ok = 0;
		gun_side = 0;
		gun_y = 0;
		gun_x = 0;
		memset(gun_pos, 0, sizeof(gun_pos));
		menustate = MENU_LGCAL1;
		menusub = 0;
		break;

	case MENU_LGCAL1:
		{
			static int state = 0;
			static uint32_t blink = 0;
			if (!blink || CheckTimer(blink))
			{
				blink = GetTimer(300);
				state = !state;
			}

			m = !state;
		}

		if (gun_side < 4) gun_pos[gun_side] = (gun_side < 2) ? gun_y : gun_x;
		sprintf(s, "           %c%04d%c", (gun_side == 0 && m) ? 17 : 32, (gun_side == 0) ? gun_y : gun_pos[0], (gun_side == 0 && m) ? 16 : 32);
		OsdWrite(0, s);
		sprintf(s, "%c%04d%c                 %c%04d%c", (gun_side == 2 && m) ? 17 : 32, (gun_side == 2) ? gun_x : gun_pos[2], (gun_side == 2 && m) ? 16 : 32,
		                                                (gun_side == 3 && m) ? 17 : 32, (gun_side == 3) ? gun_x : gun_pos[3], (gun_side == 3 && m) ? 16 : 32);
		OsdWrite(7, s);
		sprintf(s, "           %c%04d%c", (gun_side == 1 && m) ? 17 : 32, (gun_side == 1) ? gun_y : gun_pos[1], (gun_side == 1 && m) ? 16 : 32);
		OsdWrite(13, s);
		if (menu || select) menustate = MENU_NONE1;

		if (gun_ok == 1)
		{
			gun_ok = 0;
			gun_side++;
		}

		if (gun_ok == 2)
		{
			gun_ok = 0;
			if (gun_side == 4)
			{
				input_lightgun_save(gun_idx, gun_pos);
				menustate = MENU_NONE1;
			}
		}
		break;

	case MENU_SCRIPTS_PRE:
		OsdSetTitle("Warning!!!", 0);
		helptext_idx = 0;
		menumask = 7;
		m = 0;
		OsdWrite(m++);
		OsdWrite(m++, "         Attention:");
		OsdWrite(m++, " This is dangerous operation!");
		OsdWrite(m++);
		OsdWrite(m++, " Script has control over the");
		OsdWrite(m++, " whole system and may damage");
		OsdWrite(m++, " the files or settings, then");
		OsdWrite(m++, " MiSTer won't boot, so you");
		OsdWrite(m++, " will have to re-format the");
		OsdWrite(m++, " SD card and fill with files");
		OsdWrite(m++, " in order to use it again.");
		OsdWrite(m++);
		OsdWrite(m++, "  Do you want to continue?");
		OsdWrite(m++, "            No", menusub == 0);
		OsdWrite(m++, "            Yes", menusub == 1);
		OsdWrite(m++, "  Yes, and don't ask again", menusub == 2);
		menustate = MENU_SCRIPTS_PRE1;
		parentstate = MENU_SCRIPTS_PRE;
		break;

	case MENU_SCRIPTS_PRE1:
		if (menu) menustate = MENU_SYSTEM1;
		else if (select)
		{
			switch (menusub)
			{
			case 0:
				menustate = MENU_SYSTEM1;
				break;

			case 2:
				FileSaveConfig("script_confirm", card_cid, 32);
				// fall through

			case 1:
				SelectFile(Selected_F[0], "SH", SCANO_DIR, MENU_SCRIPTS_FB, MENU_SYSTEM1);
				break;
			}
		}
		break;

	case MENU_SCRIPTS_FB:
		if (cfg.fb_terminal)
		{
			memcpy(Selected_F[0], selPath, sizeof(Selected_F[0]));
			static char cmd[1024 * 2];
			const char *path = getFullPath(selPath);
			menustate = MENU_SCRIPTS_FB2;
			video_chvt(2);
			video_fb_enable(1);
			vga_nag();
			sprintf(cmd, "#!/bin/bash\nexport LC_ALL=en_US.UTF-8\nexport HOME=/root\ncd $(dirname %s)\n%s\necho \"Press any key to continue\"\n", path, path);

			unlink("/tmp/script");
			FileSave("/tmp/script", cmd, strlen(cmd));
			ttystatus = 0;
			ttypid = fork();
			if (!ttypid)
			{
				execl("/sbin/agetty", "/sbin/agetty", "-a", "root", "-l", "/tmp/script", "--nohostname", "-L", "tty2", "linux", NULL);
				exit(0); //should never be reached
			}
		}
		else
		{
			menustate = MENU_SCRIPTS;
		}
		break;

	case MENU_SCRIPTS_FB2:
		if (ttypid)
		{
			if (waitpid(ttypid, 0, WNOHANG) > 0)
			{
				ttypid = 0;
				user_io_osd_key_enable(1);
			}
		}
		else
		{
			if (c & UPSTROKE)
			{
				video_menu_bg(user_io_status_get("[3:1]"));
				video_fb_enable(0);
				menustate = MENU_SYSTEM1;
				menusub = MENU_SYSTEM_SUB_SCRIPTS;
				OsdClear();
				OsdEnable(DISABLE_KEYBOARD);
			}
		}
		break;

	case MENU_BTPAIR2:
		if (select || menu)
		{
			menustate = MENU_NONE1;
		}
		break;

	case MENU_BTPAIR:
		OsdSetSize(16);
		OsdEnable(DISABLE_KEYBOARD);
		parentstate = MENU_BTPAIR;
		OsdSetTitle("BT Pairing");
		if (hci_get_route(0) < 0)
		{
			helptext_idx = 0;
			menumask = 1;
			menusub = 0;
			for (int i = 0; i < OsdGetSize() - 1; i++) OsdWrite(i);
			OsdWrite(7, "    No Bluetooth available");
			OsdWrite(OsdGetSize() - 1, STD_EXIT, menusub == 0);
			menustate = MENU_BTPAIR2;
			break;
		}
		//fall through

	case MENU_SCRIPTS:
		helptext_idx = 0;
		menumask = 0;
		menusub = 0;
		if(parentstate != MENU_BTPAIR) OsdSetTitle(flist_SelectedItem()->de.d_name);
		menustate = MENU_SCRIPTS1;
		if (parentstate != MENU_BTPAIR) parentstate = MENU_SCRIPTS;
		for (int i = 0; i < OsdGetSize() - 1; i++) OsdWrite(i);
		OsdWrite(OsdGetSize() - 1, (parentstate == MENU_BTPAIR) ? "           Finish" : "           Cancel", menusub == 0, 0);
		for (int i = 0; i < script_lines; i++) strcpy(script_output[i], "");
		script_line=0;
		script_finished = false;
		cpu_set_t set;
		CPU_ZERO(&set);
		CPU_SET(0, &set);
		CPU_SET(1, &set);
		sched_setaffinity(0, sizeof(set), &set);
		if (parentstate == MENU_BTPAIR)
		{
			bt_pairing = true;
			OsdUpdate();
			if(cfg.bt_reset_before_pair) system("hciconfig hci0 reset");
			script_pipe = popen("/usr/sbin/btpair", "r");
		}
		else
		{
			script_pipe = popen(getFullPath(selPath), "r");
		}
		script_file = fileno(script_pipe);
		fcntl(script_file, F_SETFL, O_NONBLOCK);
		break;

	case MENU_SCRIPTS1:
		if (!script_finished)
		{
			if (!feof(script_pipe)) {
				if (fgets(script_line_output, script_line_length, script_pipe) != NULL)
				{
					script_line_output[strcspn(script_line_output, "\n")] = 0;
					if (script_line < OsdGetSize() - 2)
					{
						strcpy(script_output[script_line++], script_line_output);
					}
					else
					{
						strcpy(script_output[script_line], script_line_output);
						for (int i = 0; i < script_line; i++) strcpy(script_output[i], script_output[i+1]);
					};
					for (int i = 0; i < OsdGetSize() - 2; i++) OsdWrite(i, script_output[i], 0, 0);
				};
			}
			else {
				pclose(script_pipe);
				cpu_set_t set;
				CPU_ZERO(&set);
				CPU_SET(1, &set);
				sched_setaffinity(0, sizeof(set), &set);
				script_finished=true;
				OsdWrite(OsdGetSize() - 1, "             OK", menusub == 0, 0);
			};
		};

		if (select || menu || script_finished || c == KEY_BACKSPACE)
		{
			if (!script_finished)
			{
				strcpy(script_command, "killall ");
				strcat(script_command, (parentstate == MENU_BTPAIR) ? "-SIGINT btpair btctl" : flist_SelectedItem()->de.d_name);
				system(script_command);
				FILE *p = script_pipe;
				script_pipe = NULL;
				pthread_t tid;
				if (!pthread_create(&tid, NULL, close_pipe_async, p)) pthread_detach(tid);
				else { printf("close_pipe_async: pthread_create failed\n"); pclose(p); }
				cpu_set_t set;
				CPU_ZERO(&set);
				CPU_SET(1, &set);
				sched_setaffinity(0, sizeof(set), &set);
				script_finished = true;
			};

			if (c == KEY_BACKSPACE && (parentstate == MENU_BTPAIR))
			{
				for (int i = 0; i < OsdGetSize() - 1; i++) OsdWrite(i);
				OsdWrite(7, "   Delete all pairings...");
				OsdUpdate();
				system("/bin/bluetoothd renew");
				menustate = MENU_BTPAIR;
			}
			else
			{
				if (parentstate == MENU_BTPAIR)
				{
					bt_pairing = false;
					menustate = MENU_NONE1;
				}
				else
				{
					menustate = MENU_SYSTEM1;
					menusub = MENU_SYSTEM_SUB_SCRIPTS;
				}
			}
		}
		break;

	case MENU_KBDMAP:
		helptext_idx = 0;
		menumask = 1;
		OsdSetTitle("Keyboard", 0);
		menustate = MENU_KBDMAP1;
		parentstate = MENU_KBDMAP;
		for (int i = 0; i < OsdGetSize() - 1; i++) OsdWrite(i, "", 0, 0);
		m = 8;
		OsdWrite(m++, info_top, 0, 0);
		infowrite(m++, "");
		infowrite(m++, "Enter \x16 Finish");
		infowrite(m++, " ESC \x16 Clear");
		infowrite(m++, "");
		OsdWrite(m++, info_bottom, 0, 0);
		break;

	case MENU_KBDMAP1:
		if(!get_map_button())
		{
			OsdWrite(3, "     Press key to change", 0, 0);
			s[0] = 0;
			if(get_map_vid())
			{
				sprintf(s, "    on keyboard %04x:%04x", get_map_vid(), get_map_pid());
			}
			OsdWrite(5, s, 0, 0);
			OsdWrite(OsdGetSize() - 1, "           finish", menusub == 0, 0);
		}
		else
		{
			sprintf(s, "  Press key to map 0x%02X to", get_map_button() & 0xFF);
			OsdWrite(3, s, 0, 0);
			OsdWrite(5, "      on any keyboard", 0, 0);
			OsdWrite(OsdGetSize() - 1);
		}

		if (select || menu)
		{
			if (!get_map_vid()) menu = 0;

			OsdWrite(3);
			OsdWrite(4, menu ? "          Clearing" : "          Finishing");
			OsdWrite(5);
			finish_map_setting(menu);
			menu_timeout = GetTimer(1000);
			menustate = MENU_KBDMAP2;
		}
		break;

	case MENU_KBDMAP2:
		if (CheckTimer(menu_timeout))
		{
			menustate = MENU_SYSTEM1;
			menusub = 1;
		}
		break;

	case MENU_CORE_FILE_SELECTED1:
		recent_update(SelectedDir, selPath, SelectedLabel, -1);
		menustate = MENU_NONE1;
		memcpy(Selected_tmp, selPath, sizeof(Selected_tmp));
		if (!getStorage(0)) // multiboot is only on SD card.
		{
			selPath[strlen(selPath) - 4] = 0;
			int off = strlen(SelectedDir);
			if (off) off++;
			int fnum = ScanDirectory(SelectedDir, SCANF_INIT, "TXT", 0, selPath + off);
			if (fnum)
			{
				if (fnum == 1)
				{
					//Check if the only choice is <core>.txt
					strcat(selPath, ".txt");
					if (FileLoad(selPath, 0, 0))
					{
						menustate = MENU_CORE_FILE_SELECTED2;
						break;
					}
				}

				strcpy(selPath, Selected_tmp);
				AdjustDirectory(selPath);
				cp_MenuCancel = fs_MenuCancel;
				strcpy(fs_pFileExt, "TXT");
				fs_ExtLen = 3;
				fs_Options = SCANO_CORES;
				fs_MenuSelect = MENU_CORE_FILE_SELECTED2;
				fs_MenuCancel = MENU_CORE_FILE_CANCELED;
				menustate = MENU_FILE_SELECT1;
				break;
			}
		}

		if (isXmlName(Selected_tmp))
		{
			// find the RBF file from the XML
			xml_load(getFullPath(Selected_tmp));
		}
		else
		{
			fpga_load_rbf(Selected_tmp);
		}
		break;

	case MENU_CORE_FILE_SELECTED2:
		fpga_load_rbf(Selected_tmp, selPath);
		menustate = MENU_NONE1;
		break;

	case MENU_CORE_FILE_CANCELED:
		SelectFile("", 0, SCANO_CORES, MENU_CORE_FILE_SELECTED1, cp_MenuCancel);
		break;

	case MENU_ADVANCED_MAP_LIST1:
	{
		OsdSetTitle("Advanced");
		menu_parse_buttons();
		menustate = MENU_ADVANCED_MAP_LIST2;
		parentstate = MENU_ADVANCED_MAP_LIST1;
		while (1)
		{
			if (!menusub) firstmenu = 0;
			adjvisible = 0;

			advancedButtonMap *abms = get_advanced_map_defs(abm_dev_num);
			menumask = 0x1;
			uint32_t menucnt = 1;
			MenuWrite(0, " New                       \x16", menusub == menucnt++, 0);

			int n = 1;
			size_t map_cnt = 0;
			for (size_t i = 0; i < ADVANCED_MAP_MAX; i++)
			{
				advancedButtonMap *abm = abms + i;
				if (!abm->input_codes[0]) break;
				map_cnt++;
				build_advanced_map_summary(abm, s, sizeof(s));
				s[27] = '\x16';
				s[28] = 0;
				menumask |= 1 << (i + 1);
				MenuWrite(n++, s, menusub == i + 1, 0);
			}
			MenuWrite(0, " New                       \x16", menusub == 0, map_cnt >= ADVANCED_MAP_MAX);
			if (map_cnt >= ADVANCED_MAP_MAX)
				menumask &= ~0x1;
			for (; n < OsdGetSize(); n++) MenuWrite(n, "", 0, 0);
			if (!adjvisible) break;
			firstmenu += adjvisible;
		}
		break;
	}

	case MENU_ADVANCED_MAP_LIST2:
	{
		if (select)
		{
			advancedButtonMap *abms = get_advanced_map_defs(abm_dev_num);
			memset(&abm_edit_map, 0, sizeof(abm_edit_map));
			menustate = MENU_ADVANCED_MAP_EDIT1;
			parentstate = MENU_ADVANCED_MAP_LIST1;
			if (menusub == 0) {
				abm_edit_ptr = &abm_edit_map;
			}
			else {
				abm_edit_ptr = &abms[menusub - 1];
			}
			menusub = 0;
		}

		if (left || back || menu)
		{
			menustate = MENU_COMMON1;
			input_advanced_save(abm_dev_num);
			parentstate = 0;
			menusub = 3;
		}
		break;
	}

	case MENU_ADVANCED_MAP_EDIT1:
	{
		menustate = MENU_ADVANCED_MAP_EDIT2;
		parentstate = MENU_ADVANCED_MAP_EDIT1;
		menumask = 0;
		firstmenu = 0;
		adjvisible = 0;
		bool dev_kbd = false;
		if (abm_edit_ptr->input_codes[0] && abm_edit_ptr->input_codes[0] <= 256)
			dev_kbd = true;
		menu_parse_buttons();

		char bname[32] = {};
		build_advanced_map_core_btn_str(abm_edit_ptr, bname, sizeof(bname));
		bool keyboard_only = dev_kbd && (user_io_get_kbdemu() == EMU_NONE);

		uint32_t n = 0;
		char code_str[256] = {};

		build_advanced_map_code_str(abm_edit_ptr->input_codes, sizeof(abm_edit_ptr->input_codes), code_str, sizeof(code_str));
		snprintf(s, sizeof(s), " Input Hotkey(s) %-20s\x16", code_str);
		MenuWrite(n, s, menusub == n, 0);
		menumask |= 1 << n++;

		code_str[0] = 0;
		snprintf(s, sizeof(s), " Core Button(s): %-17s\x10 \x11", bname);
		MenuWrite(n, s, keyboard_only ? 0 : menusub == n, keyboard_only);
		if (!keyboard_only) menumask |= 1 << n;
		n++;

		build_advanced_map_code_str(abm_edit_ptr->output_codes, sizeof(abm_edit_ptr->output_codes), code_str, sizeof(code_str));
		snprintf(s, sizeof(s), " Output(s): %-20s\x16", code_str);
		MenuWrite(n, s, menusub == n, 0);
		menumask |= 1 << n++;

		const char *af_label = get_autofire_rate_hz(abm_edit_ptr->autofire_idx);
		snprintf(s, sizeof(s), " Autofire : %-20s\x16", af_label);
		MenuWrite(n, s, menusub == n, 0);
		menumask |= 1 << n++;


		MenuWrite(n, " Delete", menusub == n, 0);
		menumask |= 1 << n++;
		MenuWrite(n, " Done", menusub == n, 0);
		menumask |= 1 << n++;
		for (int i = n; i < OsdGetSize(); i++) MenuWrite(i, "", 0, 0);
		break;
	}

	case MENU_ADVANCED_MAP_EDIT2:
	{
		if (select || left || right || plus || minus)
		{
			menustate = MENU_ADVANCED_MAP_EDIT1;
			char bname[32] = { 0 };
			switch (menusub)
			{
			case 1:
			{
				int mapped_button_cnt = 0;
				int first_map_idx = -1;
				for (uint bn = 0; bn < sizeof(abm_edit_ptr->button_mask) * 8; bn++)
				{
					if (abm_edit_ptr->button_mask & 1 << bn)
					{
						mapped_button_cnt++;
						if (first_map_idx == -1) first_map_idx = bn;
					}
				}
				if (select)
				{
					menustate = MENU_ADVANCED_MAP_EDIT3;
					menusub = 0;
				}
				else if (mapped_button_cnt <= 1 && (left || right)) {
					menu_button_name(first_map_idx, bname, sizeof(bname));
					do {
						if (right) first_map_idx++;
						if (left) first_map_idx--;
						if (first_map_idx < 0) first_map_idx = joy_bcount + 3;
						if (first_map_idx - 4 >= joy_bcount) first_map_idx = 0;
						menu_button_name(first_map_idx, bname, sizeof(bname));
					} while (!strncmp("-", bname, sizeof(bname)));
					abm_edit_ptr->button_mask = 1 << first_map_idx;
				}
				break;
			}
			case 0:
			case 2:
				if (select) {
					menustate = MENU_ADVANCED_MAP_CAPTURE1;
					start_map_setting(1, menusub ? 2 : 1, abm_edit_ptr);
				}
				break;

			case 3:
				if (select || plus)
				{
					abm_edit_ptr->autofire_idx++;
				}
				else if (minus) {
					abm_edit_ptr->autofire_idx--;
				}
				if (abm_edit_ptr->autofire_idx >= get_autofire_rate_count())
					abm_edit_ptr->autofire_idx = 0;
				if (abm_edit_ptr->autofire_idx < 0)
					abm_edit_ptr->autofire_idx = get_autofire_rate_count() - 1;
				break;
			case 4:
				if (select)
				{
					menustate = MENU_ADVANCED_MAP_LIST1;
					menusub = 0;
					input_advanced_delete(abm_edit_ptr, abm_dev_num);
				}
				break;
			}
		}

		if (back || menu || (menusub == 5 && select))
		{
			input_advanced_save_entry(abm_edit_ptr, abm_dev_num);
			menustate = MENU_ADVANCED_MAP_LIST1;
			menusub = 0;
		}
		break;
	}

	case MENU_ADVANCED_MAP_EDIT3:
	{
		menustate = MENU_ADVANCED_MAP_EDIT4;
		parentstate = MENU_ADVANCED_MAP_EDIT3;
		while (1) {
			menumask = 0;
			uint32_t n = 0;
			if (!menusub) firstmenu = 0;
			adjvisible = 0;
			for (int i = 0; i < joy_bcount + 4; i++)
			{
				char bname[32];
				menu_button_name(i, bname, sizeof(bname));
				if (!strcmp("-", bname)) continue;
				bool b_used = abm_edit_ptr->button_mask & 1 << i;
				sprintfz(s, "%s %s", b_used ? "*" : " ", bname);
				MenuWrite(n, s, menusub == n, 0);
				menumask |= 1 << n;
				n++;
			}
			if (!adjvisible) break;
			firstmenu += adjvisible;
		}
		break;
	}

	case MENU_ADVANCED_MAP_EDIT4:
	{
		if (back || menu)
		{
			menustate = MENU_ADVANCED_MAP_EDIT1;
			menusub = 1;
		}
		else if (select) {
			menustate = MENU_ADVANCED_MAP_EDIT3;
			uint32_t btn_cnt = 0;
			for (int i = 0; i < joy_bcount + 4; i++)
			{
				char bname[32];
				menu_button_name(i, bname, sizeof(bname));
				if (!strcmp("-", bname)) continue;
				if (menusub == btn_cnt)
				{
					abm_edit_ptr->button_mask ^= 1 << i;
					break;
				}
				btn_cnt++;
			}
		}
		break;
	}

	case MENU_ADVANCED_MAP_CAPTURE1:
	{
		OsdSetTitle("Set Hotkey", 0);
		for (int i = 0; i < 4; i++) OsdWrite(i, "", 0, 0);
		OsdWrite(4, info_top, 0, 0);
		if (get_map_set() == 1 || abm_edit_ptr->input_codes[0] > 256)
		{
			infowrite(5, "Press button(s) on joypad");
			infowrite(6, "or key(s) on keyboard");
		}
		else {
			infowrite(5, "");
			infowrite(6, "Press Keyboard key(s)");
		}
		infowrite(7, "");
		infowrite(8, "Esc \x16 Clear");
		infowrite(9, "Menu-hold \x16 Clear");
		OsdWrite(10, info_bottom, 0, 0);
		char code_str[256] = {};
		build_advanced_map_code_str((get_map_set() == 2) ? abm_edit_ptr->output_codes : abm_edit_ptr->input_codes, sizeof(abm_edit_ptr->input_codes), code_str, sizeof(code_str), 14);
		OsdWrite(11, get_map_cancel() ? "          Clearing" : code_str, 0, 0);

		if (get_map_finish() || get_map_cancel())
		{
			menustate = MENU_ADVANCED_MAP_EDIT1;
			finish_map_setting(get_map_cancel());
		}
		break;
	}

	case MENU_ATARI8BIT_CART1:
		helptext_idx = 0;
		menumask = 0;
		OsdSetSize(16);
		OsdSetTitle("Cartridge Type");
		menustate = MENU_ATARI8BIT_CART2;
		parentstate = MENU_ATARI8BIT_CART1;

		{
			int entry = 0;
			uint32_t selentry = 0;
			int a8bit_match_count = is_atari5200() ? atari5200_get_match_cart_count() : atari800_get_match_cart_count();
			for (int i = 0; i < a8bit_match_count; i++)
			{
				s[0] = ' ';
				strcpy(s + 1, is_atari5200() ? atari5200_get_cart_match_name(i) : atari800_get_cart_match_name(i));
				OsdWrite(entry, s, menusub == selentry);
				menumask = (menumask << 1) | 1;
				entry++;
				selentry++;
			}

			while (entry < OsdGetSize() - 1) OsdWrite(entry++);

			OsdWrite(entry, "           Cancel", menusub == selentry);
			menusub_last = selentry;
			menumask = (menumask << 1) | 1;
		}
		break;

	case MENU_ATARI8BIT_CART2:
		if (menu || left)
		{
			menustate = MENU_GENERIC_MAIN1;
			menusub = ioctl_index - 2;
		}
		else if (select)
		{
			menustate = MENU_NONE1;
			if (menusub != menusub_last)
			{
				int match_index = menusub;
				HandleUI(); // What MenuHide() would do...
				if(is_atari5200())
				{
					atari5200_open_cartridge_file(selPath, match_index);
				}
				else
				{
					atari800_open_cartridge_file(selPath, match_index);
				}
			}
		}
		break;

		/******************************************************************/
		/* we should never come here                                      */
		/******************************************************************/
	default:
		break;
	}

	if (is_menu())
	{
		static unsigned long rtc_timer = 0;
		static int init_wait = 0;

		if (!rtc_timer || CheckTimer(rtc_timer))
		{
			rtc_timer = GetTimer(cfg.bootcore[0] != '\0' ? 100 : 1000);
			char str[64] = { 0 };
			char straux[64];

			if (cfg.bootcore[0] != '\0')
			{
				if (btimeout > 0)
				{
					OsdWrite(12, "\x81\x81\x81\x81\x81\x81\x81\x81\x81\x81\x81\x81\x81\x81\x81\x81\x81\x81\x81\x81\x81\x81\x81\x81\x81\x81\x81\x81\x81");
					snprintf(str, sizeof(str), " Bootcore -> %s", bootcoretype);
					OsdWrite(13, str, 0, 0);
					strcpy(straux, cfg.bootcore);
					sprintf(str, " %s", get_rbf_name_bootcore(straux));

					char s[40];
					memset(s, ' ', 32); // clear line buffer
					s[32] = 0; // set temporary string length to OSD line length

					int len = strlen(str);
					if (len > 28)
					{
						len = 27; // trim display length if longer than 30 characters
						s[28] = 22;
					}

					strncpy(s + 1, str, len); // display only name
					OsdWrite(14, s, 1, 0, 0, (32 * btimeout) / cfg.bootcore_timeout);

					sprintf(str, "   Press any key to cancel");
					OsdWrite(15, str, 0, 0);
					btimeout--;
					if (!btimeout)
					{
						OsdWrite(13, "", 0, 0);
						OsdWrite(14, s, 1, 0, 0, 0);
						sprintf(str, "           Loading...");
						OsdWrite(15, str, 1, 0);
						isXmlName(cfg.bootcore) ? xml_load(getFullPath(cfg.bootcore)) : fpga_load_rbf(cfg.bootcore);
					}
				}
			}

			if (init_wait < 1)
			{
				sprintf(str, "       www.MiSTerFPGA.org       ");
				init_wait++;
			}
			else
			{
				sprintf(str, " MiSTer      ");

				time_t t = time(NULL);
				struct tm tm = *localtime(&t);
				if (tm.tm_year >= 117)
				{
					strftime(str + strlen(str), sizeof(str) - 1 - strlen(str), "%b %d %a%H:%M:%S", &tm);
				}

				int n = 8;
				if (getNet(2)) str[n++] = 0x1d;
				if (getNet(1)) str[n++] = 0x1c;
				if (bt_present) str[n++] = 4;
				if (user_io_get_sdram_cfg() & 0x8000)
				{
					switch (user_io_get_sdram_cfg() & 7)
					{
					case 7:
						str[n] = 0x95;
						break;
					case 3:
						str[n] = 0x94;
						break;
					case 1:
						str[n] = 0x93;
						break;
					default:
						str[n] = 0x92;
						break;
					}
				}

				str[22] = ' ';
			}

			OsdWrite(16, "", 1, 0);
			OsdWrite(17, str, 1, 0);
			OsdWrite(18, "", 1, 0);
		}
	}
}

void open_joystick_setup()
{
	OsdSetSize(16);
	menusub = 0;
	OsdClear();
	OsdEnable(DISABLE_KEYBOARD);
	start_map_setting(joy_bcount ? joy_bcount + 4 : 8);
	menustate = MENU_JOYDIGMAP;
	joymap_first = 1;
}

void ScrollLongName(void)
{
	// this function is called periodically when file selection window is displayed
	// it checks if predefined period of time has elapsed and scrolls the name if necessary

	int off = 0;
	int max_len;

	int len = strlen(flist_SelectedItem()->altname); // get name length

	max_len = 30; // number of file name characters to display (one more required for scrolling)
	if (flist_SelectedItem()->de.d_type == DT_DIR)
	{
		max_len = 23; // number of directory name characters to display
		if ((fs_Options & SCANO_CORES) && (flist_SelectedItem()->altname[0] == '_'))
		{
			off = 1;
			len--;
		}
	}

	if (flist_SelectedItem()->de.d_type != DT_DIR) // if a file
	{
		if (!cfg.rbf_hide_datecode && flist_SelectedItem()->datecode[0])
		{
			max_len = 20; // __.__.__ remove that from the end
		}
		else if (cfg.browse_expand && len < 55)
		{
			return;
		}
	}

	ScrollText(flist_iSelectedEntry() - flist_iFirstEntry(), flist_SelectedItem()->altname + off, 0, len, max_len, 1);
}

// print directory contents
void PrintDirectory(int expand)
{
	char s[40];
	ScrollReset();

	if (!cfg.browse_expand) expand = 0;

	if (expand)
	{
		int k = flist_iFirstEntry() + OsdGetSize() - 1;
		if (flist_nDirEntries() && k == flist_iSelectedEntry() && k < flist_nDirEntries()
			&& strlen(flist_DirItem(k)->altname) > 28 && !(!cfg.rbf_hide_datecode && flist_DirItem(k)->datecode[0])
			&& flist_DirItem(k)->de.d_type != DT_DIR && k < flist_nDirEntries() - 1)
		{
			//make room for last expanded line
			flist_iFirstEntryInc();
		}
	}

	int i = 0;
	int k = flist_iFirstEntry();
	while(i < OsdGetSize())
	{
		char leftchar = 0;
		memset(s, ' ', 32); // clear line buffer
		s[32] = 0;
		int len2 = 0;
		leftchar = 0;
		int len = 0;

		if (k < flist_nDirEntries())
		{
			len = strlen(flist_DirItem(k)->altname); // get name length
			if (len > 28)
			{
				len2 = len - 27;
				if (len2 > 27) len2 = 27;
				if (!expand) len2 = 0;

				len = 27; // trim display length if longer than 30 characters
				s[28] = 22;
			}

			if((flist_DirItem(k)->de.d_type == DT_DIR) && (fs_Options & SCANO_CORES) && (flist_DirItem(k)->altname[0] == '_'))
			{
				strncpy(s + 1, flist_DirItem(k)->altname+1, len-1);
			}
			else if (flist_DirItem(k)->flags & DT_EXT_ZIP)
			{
				strncpy(s + 1, flist_DirItem(k)->altname, len-4); // strip .zip extension, see below
			}
			else
			{
				strncpy(s + 1, flist_DirItem(k)->altname, len); // display only name
			}

			char *datecode = flist_DirItem(k)->datecode;
			if (flist_DirItem(k)->de.d_type == DT_DIR) // mark directory with suffix
			{
				if (!strcmp(flist_DirItem(k)->altname, ".."))
				{
					strcpy(&s[19], " <UP-DIR>");
				}
				else
				{
					if (flist_DirItem(k)->flags & DT_EXT_ZIP) // mark ZIP archive with different suffix
						strcpy(&s[22], " <ZIP>");
					else
						strcpy(&s[22], " <DIR>");
				}
				len2 = 0;
			}
			else if (!cfg.rbf_hide_datecode && datecode[0])
			{
				int n = 19;
				s[n++] = ' ';
				s[n++] = datecode[0];
				s[n++] = datecode[1];
				s[n++] = '.';
				s[n++] = datecode[2];
				s[n++] = datecode[3];
				s[n++] = '.';
				s[n++] = datecode[4];
				s[n++] = datecode[5];

				if (len >= 19)
				{
					s[19] = 22;
					s[28] = ' ';
				}
				len2 = 0;
			}

			if (!i && k) leftchar = 17;
			if (i && k < flist_nDirEntries() - 1) leftchar = 16;
		}
		else if(!flist_nDirEntries()) // selected directory is empty
		{
			if (!i) strcpy(s, "          No files!");
			if (home_dir && !filter[0])
			{
				if (i == 6) strcpy(s, "      Missing directory:");
				if (i == 8)
				{
					len = strlen(home_dir);
					if (len > 27) len = 27;
					strncpy(s + 1 + ((27 - len) / 2), home_dir, len);
				}
			}
		}

		int sel = (i == (flist_iSelectedEntry() - flist_iFirstEntry()));
		OsdWriteOffset(i, s, sel, 0, 0, leftchar);
		i++;

		if (sel && len2 && i < OsdGetSize())
		{
			len = strlen(flist_DirItem(k)->altname);
			strcpy(s+1, flist_DirItem(k)->altname + len - len2);
			OsdWriteOffset(i, s, sel, 0, 0, leftchar);
			i++;
		}

		k++;
	}
}

static void set_text(const char *message, unsigned char code)
{
	char s[40];
	int i = 0, l = 1;

	OsdWrite(0, "", 0, 0);

	do
	{
		s[i++] = *message;

		// line full or line break
		if ((i == 29) || (*message == '\n') || !*message)
		{
			s[--i] = 0;
			OsdWrite(l++, s, 0, 0);
			i = 0;  // start next line
		}
	} while (*message++);

	if (code && (l <= 7))
	{
		sprintf(s, " Code: #%d", code);
		OsdWrite(l++, s, 0, 0);
	}

	while (l <= 7) OsdWrite(l++, "", 0, 0);
}

void InfoMessage(const char *message, int timeout, const char *title)
{
	if (menustate <= MENU_INFO)
	{
		if (menustate != MENU_INFO)
		{
			OsdSetTitle(title, 0);
			OsdEnable(OSD_MSG); // do not disable keyboard
		}

		set_text(message, 0);

		menu_timer = GetTimer(timeout);
		menustate = MENU_INFO;
		HandleUI();
		OsdUpdate();
	}
}

void MenuHide()
{
	menustate = MENU_NONE1;
	HandleUI();
}

int menu_present()
{
	return (menustate != MENU_NONE1) && (menustate != MENU_NONE2);
}

void Info(const char *message, int timeout, int width, int height, int frame)
{
	if (menustate <= MENU_INFO)
	{
		OSD_PrintInfo(message, &width, &height, frame);
		InfoEnable(20, (cfg.direct_video && get_vga_fb()) ? 30 : 10, width, height);
		OsdSetSize(16);

		menu_timer = GetTimer(timeout);
		menustate = MENU_INFO;
		OsdUpdate();
	}
}

int menu_lightgun_cb(int idx, uint16_t type, uint16_t code, int value)
{
	if (type == EV_ABS)
	{
		if (code == 0 && value) gun_x = value;
		// Wiimote positions are now normalised sensor-bar coordinates; the
		// input path filters missing tracking before calling this callback.
		if (code == 1 && (value != 1023 || input[idx].quirk == QUIRK_WIIMOTE)) gun_y = value;
	}

	if (type == EV_KEY)
	{
		if ((code == 0x130 || code == 0x131 || code == 0x120 || code == 0x110) && menustate == MENU_LGCAL1)
		{
			gun_idx = idx;
			if (value == 1) gun_ok = 1;
			if (value == 0) gun_ok = 2;
			return 1;
		}
	}
	return 0;
}

int menu_allow_cfg_switch()
{
	if (user_io_osd_is_visible())
	{
		switch (menustate)
		{
		case MENU_ST_MAIN2:
		case MENU_ARCHIE_MAIN2:
		case MENU_MINIMIG_MAIN2:
		case MENU_COMMON2:
		case MENU_SYSTEM2:
			return 1;

		case MENU_FILE_SELECT2:
			if (is_menu() && (fs_Options & SCANO_CORES)) return 1;
			break;

		case MENU_GENERIC_MAIN3:
			if (!page) return 1;
			break;
		}
	}

	return 0;
}

void menu_process_save()
{
	menu_save_timer = GetTimer(500);
}

static char pchar[] = { 0x8C, 0x8E, 0x8F, 0x90, 0x91, 0x7F };


#define PROGRESS_CNT    28
#define PROGRESS_CHARS  (int)(sizeof(pchar)/sizeof(pchar[0]))
#define PROGRESS_MAX    ((PROGRESS_CHARS*PROGRESS_CNT)-1)

static void progress_boxes(char *out, int boxes, int value, int max)
{
	const int per_box = PROGRESS_CHARS - 1;
	int steps = (int)(((int64_t)value * boxes * per_box) / max);
	for (int i = 0; i < boxes; i++)
	{
		int n = steps - i * per_box;
		if (n < 0) n = 0;
		if (n > per_box) n = per_box;
		out[i] = pchar[n];
	}
	out[boxes] = 0;
}

void ProgressMessage(const char* title, const char* text, int current, int max)
{
	static int progress;
	if (!current && !max)
	{
		progress = -1;
		MenuHide();
		return;
	}

	int new_progress = (((uint64_t)current)*PROGRESS_MAX) / max;
	if (progress != new_progress)
	{
		progress = new_progress;
		static char progress_buf[128];
		memset(progress_buf, 0, sizeof(progress_buf));

		if (new_progress > PROGRESS_MAX) new_progress = PROGRESS_MAX;
		char c = pchar[new_progress % PROGRESS_CHARS];
		new_progress /= PROGRESS_CHARS;

		char *buf = progress_buf;
		sprintf(buf, "\n\n %.27s\n ", text);
		buf += strlen(buf);

		for (int i = 0; i <= new_progress; i++) buf[i] = (i < new_progress) ? 0x7F : c;
		buf[PROGRESS_CNT] = 0;

		InfoMessage(progress_buf, 2000, title);
	}
}
