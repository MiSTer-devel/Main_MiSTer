
#ifndef __MINIMIG_CONFIG_H__
#define __MINIMIG_CONFIG_H__

#include "../../file_io.h"
#include "../../ide.h"

#define CONFIG_TURBO     1
#define CONFIG_NTSC      2
#define CONFIG_A1000     4
#define CONFIG_ECS       8
#define CONFIG_AGA       16
#define CONFIG_CDTV      32
#define CONFIG_CD32      64

// the cartridge (memory bit 6) is the Action Replay (AR5.ROM, the DeMoN v2
// build at $A80000), not HRTmon: the core's status bit 55
#define MINIMIG_EXTCFG_AR 0x800000

#define MINIMIG_EXTCFG_NO_A2065   0x1000000
#define MINIMIG_EXTCFG_NO_TOCCATA 0x2000000

#define CONFIG_FLOPPY1X  0
#define CONFIG_FLOPPY2X  1

#define CONFIG_PRESET_CD32  1
#define CONFIG_PRESET_CDTV  2
#define CONFIG_PRESET_A500  3
#define CONFIG_PRESET_A600  4
#define CONFIG_PRESET_A1200 5

extern const char *config_memory_chip_msg[];
extern const char *config_memory_slow_msg[];
extern const char *config_memory_fast_msg[][8];
extern const char *config_cpu_msg[];
extern const char *config_chipset_msg[];

typedef struct
{
	unsigned char lores;
	unsigned char hires;
} mm_filterTYPE;

typedef struct
{
	unsigned char speed;
	unsigned char drives;
} mm_floppyTYPE;

typedef struct
{
	unsigned char exDrives[4];	
} mm_floppyexTYPE;

enum mm_userportMode {
	mmup_mp32pi = 0,
	mmup_misterfloppy = 1,
	mmup_snac1 = 2,
	mmup_snac2 = 3
};

typedef struct
{
	unsigned char cfg;
	unsigned char reserved;
	char filename[1024];
} mm_hardfileTYPE;

typedef struct
{
	char            id[8];
	unsigned short  version;
	unsigned short  ext_cfg2;
	char            kickstart[992];
	char            label[32];
	unsigned short  ext_cfg;
	unsigned char   memory;
	unsigned char   chipset;
	mm_floppyTYPE   floppy;
	unsigned char   disable_ar3;
	unsigned char   ide_cfg;
	unsigned char   scanlines;
	unsigned char   audio;
	mm_hardfileTYPE hardfile[4];
	unsigned char   cpu;
	unsigned char   autofire;
	char            info[64];
	mm_hardfileTYPE cd32_drive;
	mm_hardfileTYPE cdtv_drive;
	uint8_t         a2065_mode;

	mm_userportMode userport;
	mm_floppyexTYPE externalfloppy;
	unsigned char   snac_autofire;
} mm_configTYPE;

extern mm_configTYPE minimig_config;

void minimig_cfg_set(int preset);
bool minimig_cfg_available(int preset);

int minimig_cfg_load(int num);
int minimig_cfg_save(int num);
const char* minimig_get_cfg_info(int num, int label);

void minimig_reset();
void minimig_set_kickstart(const char *name);
void minimig_set_extrom(const char *name);
const char* minimig_get_extrom();

void minimig_set_adjust(char n);
char minimig_get_adjust();
void minimig_adjust_vsize(char force);

void minimig_ConfigVideo(unsigned char scanlines);
void minimig_ConfigAudio(unsigned char audio);
void minimig_ConfigMemory(unsigned char memory);
void minimig_ConfigCPU(unsigned char cpu);
void minimig_ConfigChipset(mm_configTYPE *config);
void minimig_ConfigFloppy(unsigned char drives, unsigned char speed);
void minimig_ConfigFloppyExt(unsigned char drive0, unsigned char drive1, unsigned char drive2, unsigned char drive3);
void minimig_ConfigAutofire(unsigned char autofire, unsigned char mask);
void minimig_ConfigUserPort(mm_userportMode mode);

void minimig_set_extcfg(unsigned int ext_cfg);
unsigned int minimig_get_extcfg();
unsigned int minimig_core_extcfg();
void minimig_dsnd_load();
int minimig_dsnd_loaded();

// slot: 0 = cd32_drive, 1 = cdtv_drive
int minimig_cd_drive_open(int slot, const char *filename);
drive_t* minimig_cd_drive_get(int slot);

#endif
