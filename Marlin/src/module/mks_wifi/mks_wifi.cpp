#include "mks_wifi.h"
#include "sergey_port.h"
#define SERGEY_DEBUG(...) do {} while (0)
#define SERGEY_ERROR(...) do {} while (0)


#ifdef MKS_WIFI

#include "../../lcd/marlinui.h"
#include "mks_wifi_sd.h"

volatile uint8_t mks_in_buffer[MKS_IN_BUFF_SIZE];
uint8_t mks_out_buffer[MKS_OUT_BUFF_SIZE];

volatile uint8_t esp_packet[MKS_TOTAL_PACKET_SIZE];


void mks_wifi_init(void){
    sergey_wifi_ready = false;

	SERIAL_ECHO_MSG("Init MKS WIFI");	
    SERGEY_DEBUG("Init MKS WIFI");
	
	// SET_OUTPUT(WIFI_IO0_PIN);
	// WRITE(WIFI_IO0_PIN, HIGH);

	SET_OUTPUT(WIFI_IO1_PIN);
	WRITE(WIFI_IO1_PIN, HIGH);

	SET_OUTPUT(WIFI_RESET_PIN);
	WRITE(WIFI_RESET_PIN, LOW);

	ui.set_status((const char *)"WIFI: waiting... ",false);

	safe_delay(200);	
	WRITE(WIFI_RESET_PIN, HIGH);
	
	safe_delay(200);	

    WRITE(WIFI_IO1_PIN, LOW);
    sergey_wifi_ready = true;
}


void mks_wifi_set_param(void) {
  #ifdef MKS_WIFI_ENABLED_WIFI_CONFIG
    strlcpy((char*)mks_wifi.ssid,MKS_WIFI_SSID,sizeof(mks_wifi.ssid));
    strlcpy((char*)mks_wifi.key,MKS_WIFI_KEY,sizeof(mks_wifi.key));
    mks_wifi.mode=STA_MODEL;
    mks_wifi_apply_settings();
  #endif
}

/*
Получает данные из всех функций, как только
есть перевод строки 0x0A, формирует пакет для
ESP и отправляет
*/
void mks_wifi_out_add(uint8_t *data, uint32_t size) {
  // Donor's line-to-frame transport, with bounded writes and no ISR serial waits.
  static uint16_t line_index=0;
  static bool overflow=false;
  if (!sergey_wifi_ready || sergey_transfer_active || __get_IPSR()) { line_index=0; overflow=false; return; }
  while (size--) {
    const uint8_t c=*data++;
    if (c=='\n') {
      if (!overflow) {
        ESP_PROTOC_FRAME frame;
        frame.type=ESP_TYPE_FILE_FIRST; frame.dataLen=line_index; frame.data=mks_out_buffer;
        const uint16_t n=mks_wifi_build_packet((uint8_t*)esp_packet,&frame);
        if(n) mks_wifi_send((uint8_t*)esp_packet,n);
      }
      line_index=0; overflow=false;
    }
    else if (c!='\r') {
      if(line_index < MKS_OUT_BUFF_SIZE-2 && !overflow) mks_out_buffer[line_index++]=c;
      else overflow=true;
    }
  }
}

uint8_t mks_wifi_input(uint8_t data){
	ESP_PROTOC_FRAME esp_frame;
	#ifdef MKS_WIFI_ENABLED_WIFI_CONFIG 
	static uint8_t get_packet_from_esp=0;
	#endif
	static uint8_t packet_start_flag=0;
	static uint8_t packet_type=0;
	static uint16_t packet_index=0;
	static uint16_t payload_size=ESP_PACKET_DATA_MAX_SIZE;
    static millis_t last_byte=0;
    const millis_t now=millis();
    if(packet_start_flag && ELAPSED(now,last_byte+500UL)) { packet_start_flag=0; packet_index=0; }
    last_byte=now;
	uint8_t ret_val=1;

	//Не отдавать данные в очередь команд, если идет печать
	// if (CardReader::isPrinting()){
	// 	SERGEY_DEBUG("No input while printing");
	// 	return 1;
	// }	
	
	if(!packet_start_flag && data == ESP_PROTOC_HEAD){
		payload_size = ESP_PACKET_DATA_MAX_SIZE;
		packet_start_flag=1;
		packet_index=0;
		memset((uint8_t*)mks_in_buffer,0,MKS_IN_BUFF_SIZE);
	}else if(!packet_start_flag){
		SERGEY_DEBUG("Byte not in packet %0X - [%c]",data,data);
		return 1;
	}

	if(packet_start_flag){
		mks_in_buffer[packet_index]=data;
	}

	if(packet_index == 1){
		packet_type = mks_in_buffer[1];
	}

	if(packet_index == 3){
		payload_size = uint16_t(mks_in_buffer[3] << 8) | mks_in_buffer[2];

		if(payload_size > ESP_PACKET_DATA_MAX_SIZE){
			SERGEY_ERROR("Payload size too big");
			packet_start_flag=0;
			packet_index=0;
			memset((uint8_t*)mks_in_buffer,0,MKS_IN_BUFF_SIZE);
			return 1;
		}

	}

	if(packet_index >= payload_size+4){

		if(mks_wifi_check_packet((uint8_t *)mks_in_buffer)){
			SERGEY_ERROR("Packet check failed");
			packet_start_flag=0;
			packet_index=0;
			return 1;
		}


		esp_frame.type = packet_type;
		esp_frame.dataLen = payload_size;
		esp_frame.data = (uint8_t*)&mks_in_buffer[4];

		mks_wifi_parse_packet(&esp_frame);

		#ifdef MKS_WIFI_ENABLED_WIFI_CONFIG 
		if(!get_packet_from_esp){
			SERGEY_DEBUG("Fisrt packet from ESP, send config");
		
			mks_wifi_set_param();
			get_packet_from_esp=1;
		}
		#endif
		packet_start_flag=0;
		packet_index=0;
	}

	if(packet_start_flag){
		packet_index++;
	}

	return ret_val;
}

/*
Проверяет, что символы из текстового диапазона
для G-code команд
*/
uint8_t check_char_allowed(char data){

	if( data == 0x0a || data == 0x0d){
		return 0;
	}

	if( (data >= 0x20) && (data <= 0x7E) ){
		return 0;
	}

	return 1;

}

/*
Проверяет пакет на корректность:
наличие заголовка
наличие "хвоста"
длина пакета
*/
uint8_t mks_wifi_check_packet(uint8_t *in_data){
	uint16_t payload_size;
	uint16_t tail_index;

	if(in_data[0] != ESP_PROTOC_HEAD){
		SERGEY_ERROR("Packet head mismatch");
		return 1;
	}

	payload_size = uint16_t(in_data[3] << 8) | in_data[2];
	
	if(payload_size > ESP_PACKET_DATA_MAX_SIZE){
		SERGEY_ERROR("Payload size mismatch");
		return 1;
	}
	
	tail_index = payload_size + 4;

	if(in_data[tail_index] != ESP_PROTOC_TAIL ){
		SERGEY_ERROR("Packet tail mismatch");
		return 1;
	}

	return 0;
}


// Packet dispatch moved to sergey_protocol.cpp for current Marlin APIs.

uint16_t mks_wifi_build_packet(uint8_t *packet, ESP_PROTOC_FRAME *esp_frame) {
  // FB4S_WIFI A5 / type / length LE / payload / optional CRLF / FC.
  const uint16_t extra=esp_frame->type==ESP_TYPE_NET?0:2;
  if (esp_frame->dataLen>ESP_PACKET_DATA_MAX_SIZE-extra) return 0;
  const uint16_t len=esp_frame->dataLen+extra;
  packet[0]=ESP_PROTOC_HEAD; packet[1]=esp_frame->type;
  packet[2]=uint8_t(len); packet[3]=uint8_t(len>>8);
  memcpy(packet+4,esp_frame->data,esp_frame->dataLen);
  if(extra) { packet[4+len-2]='\r'; packet[4+len-1]='\n'; }
  packet[4+len]=ESP_PROTOC_TAIL;
  return 4+len; // Inclusive tail index, as in the donor.
}


void mks_wifi_send(uint8_t *packet, uint16_t size) {
  if (!sergey_wifi_ready || sergey_transfer_active || __get_IPSR() || size>=MKS_TOTAL_PACKET_SIZE) return;
  const millis_t deadline=millis()+500;
  for(uint16_t i=0;i<=size;++i) {
    while(MYSERIAL2.availableForWrite()==0) if(ELAPSED(millis(),deadline)) return;
    MYSERIAL2.write(packet[i]);
  }
}
#endif