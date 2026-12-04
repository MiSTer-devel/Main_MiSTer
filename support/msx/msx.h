#ifndef MSX_H
#define MSX_H

// MSX core: battery-backed SRAM images, named by the core (machine ID, ROM CRC32, cartridge)
void msx_init();
void msx_poll();
char is_msx();

#endif
