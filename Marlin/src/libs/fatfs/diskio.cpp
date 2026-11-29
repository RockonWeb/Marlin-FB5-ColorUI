// GPL-3.0-or-later. Use the current Marlin SDIO HAL with the donor FatFs.
// Do not bring in a second raw SDIO driver or disable system timers.
#include "../../inc/MarlinConfig.h"
#if ENABLED(SERGEY_MKS_WIFI)
#include "ff.h"
#include "diskio.h"
#include "../../sd/Sd2Card_sdio.h"
#include "../../module/temperature.h"
namespace { alignas(4) uint8_t sector_buffer[512]; bool initialized=false; }
DSTATUS disk_initialize(BYTE pdrv) { if(pdrv) return STA_NOINIT; initialized=SDIO_Init(); return initialized?0:STA_NOINIT; }
DSTATUS disk_status(BYTE pdrv) { return !pdrv && initialized?0:STA_NOINIT; }
DRESULT disk_read(BYTE pdrv,BYTE *buff,DWORD sector,UINT count) {
  if(pdrv || !buff || !count) return RES_PARERR;
  if(!initialized) return RES_NOTRDY;
  while(count--) {
    const bool aligned=(uintptr_t(buff)&3)==0;
    if(!SDIO_ReadBlock(sector++,aligned?buff:sector_buffer)) return RES_ERROR;
    if(!aligned) memcpy(buff,sector_buffer,512);
    buff+=512; thermalManager.task(); hal.watchdog_refresh();
  }
  return RES_OK;
}
DRESULT disk_write(BYTE pdrv,const BYTE *buff,DWORD sector,UINT count) {
  if(pdrv || !buff || !count) return RES_PARERR;
  if(!initialized) return RES_NOTRDY;
  while(count--) {
    const bool aligned=(uintptr_t(buff)&3)==0;
    if(!aligned) memcpy(sector_buffer,buff,512);
    if(!SDIO_WriteBlock(sector++,aligned?buff:sector_buffer)) return RES_ERROR;
    buff+=512; thermalManager.task(); hal.watchdog_refresh();
  }
  return RES_OK;
}
DRESULT disk_ioctl(BYTE pdrv,BYTE cmd,void *buff) {
  if(pdrv) return RES_PARERR;
  if(!initialized) return RES_NOTRDY;
  switch(cmd) {
    case CTRL_SYNC: return SDIO_IsReady()?RES_OK:RES_ERROR;
    case GET_SECTOR_COUNT: if(buff) { *(DWORD*)buff=SDIO_GetCardSize(); return RES_OK; } break;
    case GET_SECTOR_SIZE: if(buff) { *(WORD*)buff=512; return RES_OK; } break;
    case GET_BLOCK_SIZE: if(buff) { *(DWORD*)buff=1; return RES_OK; } break;
  }
  return RES_PARERR;
}
#endif
