#ifndef NUON_FRAMES_H
#define NUON_FRAMES_H

// Raw disc frames as the DVD-N501's drive delivers them. The core streams these
// bytes unchanged (it only scrambles CD data when the player asks for it).
// No dependencies: the core's benches compile this file too.

#include <stdint.h>

#define NUON_DVD_FRAME  2064
#define NUON_CD_FRAME   2352
#define NUON_PSN_DATA   0x030000U     // first data sector of a DVD

typedef void (*nuon_read2048_fn)(void *ctx, uint32_t lba, uint8_t out[2048]);

// The frame at physical sector number psn: ID, IED, copyright bytes, data, EDC.
// Lead-in holds the physical format information; sectors off the disc are empty.
void nuon_dvd_frame(uint8_t out[NUON_DVD_FRAME], uint32_t psn, uint32_t sectors,
                    nuon_read2048_fn read, void *ctx);

// A CD frame around 2048, 2336 or 2324 bytes of payload (0: an empty data frame)
void nuon_cd_frame(uint8_t out[NUON_CD_FRAME], uint32_t abs_frame, bool mode2, const uint8_t *payload, uint32_t payload_size);

#endif
