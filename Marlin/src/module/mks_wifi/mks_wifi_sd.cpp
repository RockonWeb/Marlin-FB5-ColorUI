// GPL-3.0-or-later. Sergey1560 FB4S_WIFI USART1/DMA + FatFs transfer port.
// The original raw clock gating is deliberately NOT carried over.
#include "mks_wifi_sd.h"
#include <strings.h>
#include "sergey_port.h"
#include "../../libs/fatfs/ff.h"
#include "../../lcd/marlinui.h"
#include "../../lcd/tft/ui_common.h"
#include "../../libs/buzzer.h"
#include "../../module/temperature.h"
#include "../../module/planner.h"
#include "../../sd/cardreader.h"

#if ENABLED(SERGEY_MKS_WIFI)
#if !defined(STM32F103xE) || ENABLED(SERIAL_DMA)
  #error "Sergey port targets Robin Nano F103xE with IRQ-based normal serial"
#endif
namespace {
  constexpr uint16_t PACKET_BYTES=1024;
  constexpr uint32_t RX_TIMEOUT_MS=10000;
  constexpr char upload_tmp[]="0:/FB5UP.TMP", firmware_tmp[]="0:/FB5FW.TMP", firmware_name[]="0:/Robin_nano35.bin";
  // FB5 DMA ring v3: continuous RX, no disable/rearm gap between ESP frames.
  constexpr uint32_t HALF_BYTES=2*PACKET_BYTES, RING_BYTES=2*HALF_BYTES;
  alignas(4) uint8_t packets[4][PACKET_BYTES];
  volatile uint32_t dma_halves, dma_error_flags, dma_error_sr;
  volatile bool dma_fault, dma_paused;
  uint32_t consumed_bytes, peak_bytes;
  const char *dma_failure;
  bool dma_active;

  void pause_sender() {
    WRITE(WIFI_IO1_PIN,HIGH);
    dma_paused=true;
  }

  void latch_fault(const char *reason, uint32_t flags, uint32_t sr) {
    pause_sender();
    if (!dma_fault) {
      dma_failure=reason; dma_error_flags=flags; dma_error_sr=sr;
      dma_fault=true;
    }
  }

  // Called from the ISR or with its IRQ masked. Do not clear a DMA event
  // that was not observed: the hardware can reach the next boundary at any time.
  void account_events() {
    const uint32_t flags=DMA1->ISR;
    if (flags & DMA_ISR_TEIF5) {
      DMA1->IFCR=DMA_IFCR_CTEIF5;
      latch_fault("DMA transfer error",flags,USART1->SR);
      return;
    }
    const bool half=flags & DMA_ISR_HTIF5, full=flags & DMA_ISR_TCIF5;
    if (!half && !full) return;
    pause_sender();
    DMA1->IFCR=(half?DMA_IFCR_CHTIF5:0)|(full?DMA_IFCR_CTCIF5:0);
    // A missing boundary or two pending boundaries mean IRQ service was too
    // late to prove that the unread ring contents were not overwritten.
    if ((half && full) || (half != !(dma_halves & 1U))) {
      latch_fault("DMA boundary lost",flags,USART1->SR);
      return;
    }
    ++dma_halves;
  }

  // Snapshot the monotonic producer count. If a boundary races CNDTR,
  // account for it and retry. DMA stays enabled throughout the transfer.
  uint32_t produced_bytes() {
    uint32_t result=consumed_bytes;
    NVIC_DisableIRQ(DMA1_Channel5_IRQn);
    bool stable=false;
    for (uint16_t retry=0; retry<256 && !dma_fault; ++retry) {
      account_events();
      if (dma_fault) break;
      const uint32_t remaining=DMA1_Channel5->CNDTR;
      if (DMA1->ISR & (DMA_ISR_HTIF5|DMA_ISR_TCIF5|DMA_ISR_TEIF5)) continue;
      if (!remaining) continue; // circular reload in progress
      if (remaining>RING_BYTES) {
        latch_fault("DMA counter invalid",DMA1->ISR,USART1->SR); break;
      }
      const uint32_t offset=RING_BYTES-remaining;
      // Hardware sets its flag at the same boundary as CNDTR. Check parity
      // as well so a transient counter/flag mismatch is never counted twice.
      if ((offset/HALF_BYTES)!=(dma_halves&1U)) continue;
      result=dma_halves*HALF_BYTES+offset%HALF_BYTES;
      stable=true; break;
    }
    if (!stable && !dma_fault) latch_fault("DMA snapshot unstable",DMA1->ISR,USART1->SR);
    NVIC_EnableIRQ(DMA1_Channel5_IRQn);
    return result;
  }

  bool check_ring(uint32_t produced) {
    if (dma_fault) return false;
    const uint32_t backlog=produced-consumed_bytes;
    if (backlog>peak_bytes) peak_bytes=backlog;
    if (backlog>=RING_BYTES) {
      latch_fault("DMA ring overrun",DMA1->ISR,USART1->SR); return false;
    }
    if (USART1->SR & USART_SR_ORE) {
      latch_fault("UART overrun",DMA1->ISR,USART1->SR); return false;
    }
    return true;
  }

  void begin_dma() {
    pause_sender();
    MYSERIAL2.end();
    __HAL_RCC_USART1_CLK_ENABLE(); __HAL_RCC_DMA1_CLK_ENABLE();
    SET_INPUT_PULLUP(PA10);
    NVIC_DisableIRQ(USART1_IRQn);
    NVIC_DisableIRQ(DMA1_Channel5_IRQn);
    // SPI2 TX shares DMA1 channel 5 on the F103. No SPI DMA during upload.
    if (RCC->APB1ENR & RCC_APB1ENR_SPI2EN)
      SPI2->CR2 &= ~(SPI_CR2_TXDMAEN|SPI_CR2_RXDMAEN);
    USART1->CR1=0; USART1->CR2=0; USART1->CR3=0;
    // Donor uses BRR=0x25 at 72MHz. ESP baud is 1958400.
    USART1->BRR=(HAL_RCC_GetPCLK2Freq()+979200UL)/1958400UL;
    (void)USART1->SR; (void)USART1->DR;
    dma_halves=dma_error_flags=dma_error_sr=0;
    consumed_bytes=peak_bytes=0; dma_fault=false; dma_failure=nullptr;
    DMA1_Channel5->CCR=0; DMA1->IFCR=DMA_IFCR_CGIF5;
    DMA1_Channel5->CPAR=uintptr_t(&USART1->DR);
    DMA1_Channel5->CMAR=uintptr_t(packets);
    DMA1_Channel5->CNDTR=RING_BYTES;
    NVIC_ClearPendingIRQ(DMA1_Channel5_IRQn);
    NVIC_SetPriority(DMA1_Channel5_IRQn,1);
    DMA1_Channel5->CCR=DMA_CCR_PL_1|DMA_CCR_PL_0|DMA_CCR_MINC|DMA_CCR_CIRC|DMA_CCR_HTIE|DMA_CCR_TCIE|DMA_CCR_TEIE|DMA_CCR_EN;
    USART1->CR3=USART_CR3_DMAR;
    USART1->CR1=USART_CR1_RE|USART_CR1_UE;
    dma_active=true;
    NVIC_EnableIRQ(DMA1_Channel5_IRQn);
    dma_paused=false; WRITE(WIFI_IO1_PIN,LOW);
  }

  void stop_dma() {
    pause_sender();
    NVIC_DisableIRQ(DMA1_Channel5_IRQn);
    USART1->CR3=0; USART1->CR1=0;
    DMA1_Channel5->CCR=0; DMA1->IFCR=DMA_IFCR_CGIF5;
    NVIC_ClearPendingIRQ(DMA1_Channel5_IRQn);
    dma_active=false;
    MYSERIAL2.begin(BAUDRATE_2);
  }

  void release_packet() {
    consumed_bytes+=PACKET_BYTES;
    const uint32_t produced=produced_bytes();
    if (!check_ring(produced)) return;
    // Resume with enough free space for frames already in flight. If the
    // next boundary occurs after the test, its ISR will assert HIGH again.
    NVIC_DisableIRQ(DMA1_Channel5_IRQn);
    if (dma_paused && !dma_fault && produced-consumed_bytes<PACKET_BYTES
        && !(DMA1->ISR & (DMA_ISR_HTIF5|DMA_ISR_TCIF5|DMA_ISR_TEIF5))) {
      dma_paused=false; WRITE(WIFI_IO1_PIN,LOW);
    }
    NVIC_EnableIRQ(DMA1_Channel5_IRQn);
  }

  uint32_t get_u32(const uint8_t *p) {
    return uint32_t(p[0]) | uint32_t(p[1])<<8 | uint32_t(p[2])<<16 | uint32_t(p[3])<<24;
  }

  // Root files only. Protect the bootloader, work files and Marlin EEPROM.
  bool make_path(const char *name, char *out, size_t cap) {
    if (!name) return false;
    if ((name[0]=='0'||name[0]=='1') && name[1]==':') name+=2;
    if (*name=='/') ++name;
    const size_t n=strlen(name);
    if (!n || n>65 || n+4>cap || name[0]=='.' || name[n-1]=='.' || name[n-1]==' ') return false;
    for (size_t i=0;i<n;++i) {
      const unsigned char c=name[i];
      if (c<32 || c>126 || strchr("\\/:*?\"<>|",c)) return false;
    }
    if (!strcasecmp(name,"FB5UP.TMP") || !strcasecmp(name,"FB5FW.TMP")) return false;
    snprintf(out,cap,"0:/%s",name); return true;
  }
  bool is_gcode(const char *name) {
    const char *dot=strrchr(name,'.');
    return dot && (!strcasecmp(dot,".gcode") || !strcasecmp(dot,".gco") || !strcasecmp(dot,".g"));
  }

  struct FatSession {
    FATFS fs;
    bool taken=false, ok=false;
    FRESULT mount_result=FR_OK;
    bool open() {
      card.release(); taken=true;
      mount_result=f_mount(&fs,"0:",1);
      ok=mount_result==FR_OK;
      return ok;
    }
    void close() {
      if (!taken) return;
      f_mount(nullptr,"0:",0);
      taken=false; ok=false;
      card.mount();
    }
    ~FatSession() { close(); }
  };

  void upload_screen(const char *name,uint32_t received,uint32_t total) {
    ui.clear_for_drawing();
    tft.canvas(0,0,TFT_WIDTH,TFT_HEIGHT);
    tft.set_background(COLOR_BACKGROUND);
    tft_string.set("Uploading via WiFi");
    tft.add_text(tft_string.center(TFT_WIDTH),24,COLOR_WHITE,tft_string);
    tft_string.set(name);
    tft.add_text(12,80,COLOR_WHITE,tft_string,TFT_WIDTH-24);
    const uint32_t percent=total?uint32_t(uint64_t(received)*100/total):0;
    char progress[48]; snprintf(progress,sizeof(progress),"%lu%%   %lu / %lu bytes",(unsigned long)percent,(unsigned long)received,(unsigned long)total);
    tft_string.set(progress);
    tft.add_text(tft_string.center(TFT_WIDTH),132,COLOR_WHITE,tft_string);
    const uint16_t width=TFT_WIDTH-32;
    tft.add_bar(16,185,width,20,COLOR_DARKGREY);
    if (percent) tft.add_bar(16,185,uint16_t(width*percent/100),20,COLOR_WHITE);
    tft.queue.sync();
  }
  void cool_task() { thermalManager.task(); hal.watchdog_refresh(); TERN_(HAS_BEEPER, buzzer.tick()); }
  void reset_esp() {
    WRITE(WIFI_IO1_PIN,HIGH); WRITE(WIFI_RESET_PIN,LOW);
    const millis_t until=millis()+200;
    while (PENDING(millis(),until)) cool_task();
    WRITE(WIFI_RESET_PIN,HIGH); WRITE(WIFI_IO1_PIN,LOW);
    wifi_link_state=WIFI_NOT_CONFIG;
  }
}

extern "C" void DMA1_Channel5_IRQHandler() {
  account_events();
}

bool sergey_wifi_cold_idle(bool require_empty_queue) {
  return !sergey_transfer_active && !marlin.printingIsActive() && !marlin.printingIsPaused()
    && !card.isFileOpen() && !planner.has_blocks_queued()
    && (!require_empty_queue || (queue.ring_buffer.empty() && !queue.injected_commands_P && !queue.injected_commands[0]))
    && thermalManager.degTargetHotend(0)==0 && thermalManager.degHotend(0)<=50
    && thermalManager.degTargetBed()==0 && thermalManager.degBed()<=50;
}

void sergey_wifi_reject(const char *reason) {
  { PORT_REDIRECT(SERIAL_PORTMASK(0)); SERIAL_ECHOLNPGM("[WiFi upload] rejected: ",reason); }
  ui.set_status(reason,true);
  reset_esp();
  if (FB5_SOUND_ENABLED(FB5_SOUND_UPLOAD_ERROR)) BUZZ(100,300);
}

bool sergey_wifi_lookup(const char *name,char *sfn,size_t cap) {
  char path[70];
  if (cap<13 || !make_path(name,path,sizeof(path)) || !is_gcode(path) || card.isFileOpen()) return false;
  sergey_transfer_active=true;
  FatSession session; FILINFO info;
  bool ok=session.open() && f_stat(path,&info)==FR_OK && !(info.fattrib&AM_DIR);
  if (ok) {
    const char *short_name=info.altname[0]?info.altname:info.fname;
    ok=strlen(short_name)<cap;
    if(ok) strlcpy(sfn,short_name,cap);
  }
  session.close(); sergey_transfer_active=false;
  return ok && card.isMounted();
}

void sergey_wifi_delete(const char *name) {
  char path[70];
  if(!make_path(name,path,sizeof(path)) || !is_gcode(path) || card.isFileOpen()) { SERIAL_ECHO_MSG("WiFi: invalid filename"); return; }
  sergey_transfer_active=true;
  FatSession session;
  const bool ok=session.open() && f_unlink(path)==FR_OK;
  session.close(); sergey_transfer_active=false;
  SERIAL_ECHOLN(ok?"WiFi: file deleted":"WiFi: delete failed");
}

// FB5 WiFi preheat upload v1: do not relax the firmware-install guard.
// Limits for starting / resuming a G-code upload, not thermal safety limits.
static bool sergey_wifi_preheated_idle() {
  constexpr celsius_t hotend_limit = 240, bed_limit = 100;
  const float hotend = thermalManager.degHotend(0), bed = thermalManager.degBed();
  const celsius_t hotend_target = thermalManager.degTargetHotend(0), bed_target = thermalManager.degTargetBed();
  return marlin.isRunning() && !sergey_transfer_active
    && !marlin.printingIsActive() && !marlin.printingIsPaused()
    && !card.isFileOpen() && !planner.has_blocks_queued()
    && queue.ring_buffer.empty() && !queue.injected_commands_P && !queue.injected_commands[0]
    && hotend >= 0 && hotend <= hotend_limit && bed >= 0 && bed <= bed_limit
    && hotend_target >= 0 && hotend_target <= hotend_limit
    && bed_target >= 0 && bed_target <= bed_limit;
}

void mks_wifi_start_file_upload(ESP_PROTOC_FRAME *packet) {
  // G-code may be uploaded while manually preheating; firmware remains cold-only.
  if (!sergey_wifi_preheated_idle()) { sergey_wifi_reject("WiFi: idle first / max 240C 100C"); return; }
  const uint8_t *p=packet->data; const uint16_t n=packet->dataLen;
  if(n<6 || p[0]!=n-5 || p[0]>65 || memchr(p+5,0,p[0])) { sergey_wifi_reject("WiFi: invalid file header"); return; }
  char name[66], path[70]; memcpy(name,p+5,p[0]); name[p[0]]=0;
  const uint32_t total=get_u32(p+1);
  const bool firmware=!strcasecmp(name,"Robin_nano35.bin");
  if(!make_path(name,path,sizeof(path)) || (!firmware && !is_gcode(path)) || !total || (firmware && (total<1024 || total>495616UL))) {
    sergey_wifi_reject("WiFi: unsupported file"); return;
  }
  if (firmware && !sergey_wifi_cold_idle()) {
    sergey_wifi_reject("WiFi firmware: cool / idle first"); return;
  }
  const char *target=firmware?firmware_tmp:path;
  WRITE(WIFI_IO1_PIN,HIGH);
  sergey_transfer_active=true; wifi_link_state=WIFI_TRANS_FILE;
  // Snapshot only the normal manual temperature targets. Heater outputs must
  // actually be off (including the current PWM), not merely have zero targets.
  const celsius_t saved_hotend = thermalManager.degTargetHotend(0);
  const celsius_t saved_bed = thermalManager.degTargetBed();
  thermalManager.disable_all_heaters();
  cool_task();
  FatSession session; FIL file; FILINFO stat;
  // FB5 recent WiFi uploads v1: record SFN only after a committed rename.
  char recent_sfn[FILENAME_LENGTH] = {};
  bool ok=false, created=false, opened=false, finished=false;
  uint32_t received=0, expected=0;
  const char *failure="SD mount failed";
  FRESULT fr=FR_OK;
  uint32_t dma_remaining=0, uart_sr=0, seq_seen=0;
  uint16_t len_seen=0;
  uint8_t head_seen=0, type_seen=0, tail_seen=0;
  const bool mounted=session.open();
  fr=session.mount_result;
  if(mounted) {
    fr=f_stat(target,&stat);
    failure=fr==FR_OK?"Target exists":"SD stat failed";
    if(fr==FR_NO_FILE) {
      fr=f_open(&file,upload_tmp,FA_WRITE|FA_CREATE_NEW);
      failure=fr==FR_EXIST?"FB5UP.TMP exists":"SD open failed";
      if(fr==FR_OK) opened=created=true;
    }
  }
  if(opened) {
    if (FB5_SOUND_ENABLED(FB5_SOUND_UPLOAD_START)) { BUZZ(100,500); TERN_(HAS_BEEPER, buzzer.tick()); }
    upload_screen(name,0,total);
    failure="DMA timeout";
    begin_dma();
    millis_t deadline=millis()+RX_TIMEOUT_MS, next_draw=millis()+250;
    while(!dma_fault && PENDING(millis(),deadline)) {
      cool_task();
      const uint32_t produced=produced_bytes();
      if(!check_ring(produced)) break;
      if(produced-consumed_bytes<PACKET_BYTES) continue;
      pause_sender();
      const uint8_t *data=packets[(consumed_bytes/PACKET_BYTES)%4];
      const uint16_t len=uint16_t(data[2])|uint16_t(data[3])<<8;
      head_seen=data[0]; type_seen=data[1]; len_seen=len;
      tail_seen=len<=PACKET_BYTES-5?data[4+len]:0;
      if(head_seen!=ESP_PROTOC_HEAD || type_seen!=ESP_TYPE_FILE_FRAGMENT || len<4 || len>PACKET_BYTES-5 || tail_seen!=ESP_PROTOC_TAIL) { failure="Bad DMA frame"; break; }
      const uint32_t seq=get_u32(data+4); const uint16_t size=len-4;
      seq_seen=seq;
      const bool last=(seq&0x80000000UL)!=0;
      if((seq&0x7FFFFFFFUL)!=expected) { failure="Bad fragment sequence"; break; }
      if(size>total-received || (!size && !last)) { failure="Bad fragment size"; break; }
      if(last && received+size!=total) { failure="Final size mismatch"; break; }
      // Verify that the ring has not lapped the consumer. On the validated
      // final frame stop high-speed RX before the ESP switches to 115200.
      if(!check_ring(produced_bytes())) break;
      if(last) {
        dma_remaining=DMA1_Channel5->CNDTR; uart_sr=USART1->SR;
        stop_dma();
      }
      // Makerbase can send an empty final fragment after the declared size.
      if(size) {
        UINT written=0;
        fr=f_write(&file,data+8,size,&written);
        if(fr!=FR_OK || written!=size) { failure="SD write failed"; break; }
      }
      if(!last && !check_ring(produced_bytes())) break;
      received+=size; ++expected;
      if(last) { finished=true; break; }
      failure="DMA timeout"; // Keep waiting for the explicit final marker. 
      release_packet();
      deadline=millis()+RX_TIMEOUT_MS;
      if(ELAPSED(millis(),next_draw)) { upload_screen(name,received,total); next_draw=millis()+250; }
    }
    if(dma_active) {
      dma_remaining=DMA1_Channel5->CNDTR; uart_sr=USART1->SR;
      stop_dma();
    }
    if(dma_fault) failure=dma_failure?dma_failure:"DMA unknown fault";
    ok=finished && !dma_fault && received==total;
    if(ok) { fr=f_sync(&file); ok=fr==FR_OK; if(!ok) failure="SD sync failed"; }
    const FRESULT closed=f_close(&file); opened=false;
    if(ok && closed!=FR_OK) { fr=closed; ok=false; failure="SD close failed"; }
    if(ok) { fr=f_rename(upload_tmp,target); ok=fr==FR_OK; if(!ok) failure="SD rename failed"; }
  }
  if(dma_active) stop_dma();
  if(opened) f_close(&file);
  if(created && !ok) f_unlink(upload_tmp);
  if (ok && !firmware && f_stat(target, &stat) == FR_OK) {
    const char *sfn = stat.altname[0] ? stat.altname : stat.fname;
    if (strlen(sfn) < sizeof(recent_sfn)) strcpy(recent_sfn, sfn);
  }
  session.close();
  if(ok && !card.isMounted()) { ok=false; failure="SD remount failed"; }
  if (ok && recent_sfn[0]) card.fb5_note_upload(recent_sfn);
  // USB only: never insert debug traffic into the ESP high-speed transfer.
  {
    PORT_REDIRECT(SERIAL_PORTMASK(0));
    SERIAL_ECHOLNPGM("[WiFi upload] ",ok?"OK":failure," FAT result=",int(fr));
    SERIAL_ECHOLNPGM("[WiFi upload] bytes=",received,"/",total," packets=",expected," seq=",seq_seen);
    SERIAL_ECHOLNPGM("[WiFi upload] frame head=",int(head_seen)," type=",int(type_seen)," len=",len_seen," tail=",int(tail_seen));
    SERIAL_ECHOLNPGM("[WiFi upload] DMA remaining=",dma_remaining," UART SR=",uart_sr);
    if(created) {
      SERIAL_ECHOLNPGM("[WiFi DMA ring] halves=",uint32_t(dma_halves)," peak=",peak_bytes,"/",RING_BYTES);
      SERIAL_ECHOLNPGM("[WiFi DMA ring] fault flags=",uint32_t(dma_error_flags)," fault SR=",uint32_t(dma_error_sr));
    }
  }
  sergey_transfer_active=false;
  if(!ok) reset_esp();
  else { wifi_link_state=WIFI_CONNECTED; WRITE(WIFI_IO1_PIN,LOW); }
  // Resume only after the DMA is stopped and the SD card is back in Marlin.
  // On a transfer error, stop or abnormal temperature, leave heaters off.
  cool_task();
  const bool wanted_heat = !firmware && (saved_hotend > 0 || saved_bed > 0);
  const bool resume_heat = ok && wanted_heat && sergey_wifi_preheated_idle();
  if (resume_heat) {
    thermalManager.setTargetHotend(saved_hotend, 0);
    thermalManager.setTargetBed(saved_bed);
  }
  ui.return_to_status(); ui.set_status(ok?(firmware?"Firmware staged; open WiFi menu":"WiFi upload complete"):failure,true); ui.refresh();
  if (ok && wanted_heat && !resume_heat) { ui.set_status("Upload OK; preheat not resumed",true); ui.refresh(); }
  if(ok) { if (FB5_SOUND_ENABLED(FB5_SOUND_UPLOAD_OK)) BUZZ(100,800); }
  else if (FB5_SOUND_ENABLED(FB5_SOUND_UPLOAD_ERROR)) { BUZZ(100,300); BUZZ(100,0); BUZZ(100,300); BUZZ(100,0); BUZZ(100,300); }
}

bool sergey_wifi_install_staged() {
  if(!sergey_wifi_cold_idle()) { ui.set_status("Cool / idle printer first",true); return false; }
  sergey_transfer_active=true;
  FatSession session; FIL file; FILINFO info;
  bool ok=false;
  if(session.open() && f_stat(firmware_name,&info)==FR_NO_FILE && f_stat(firmware_tmp,&info)==FR_OK && info.fsize>=1024 && info.fsize<=495616UL && f_open(&file,firmware_tmp,FA_READ)==FR_OK) {
    uint8_t vector[8]; UINT got=0;
    const bool read_ok=f_read(&file,vector,sizeof(vector),&got)==FR_OK && got==sizeof(vector);
    const bool closed=f_close(&file)==FR_OK;
    if(read_ok && closed) {
      const uint32_t sp=get_u32(vector), pc=get_u32(vector+4);
      // The MKS encoder leaves the vector table unencrypted. Basic target sanity only,
      // not authentication or a proof the image was built for this printer.
      if(sp>=0x20000000UL && sp<=0x20010000UL && !(sp&3) && (pc&1) && (pc&~1UL)>=0x08007000UL && (pc&~1UL)<0x08007000UL+info.fsize)
        ok=f_rename(firmware_tmp,firmware_name)==FR_OK;
    }
  }
  session.close(); sergey_transfer_active=false;
  if(ok && card.isMounted()) { ui.set_status("Installing staged Marlin",true); NVIC_SystemReset(); }
  ui.set_status("No valid staged firmware / BIN exists",true);
  return false;
}
#endif
