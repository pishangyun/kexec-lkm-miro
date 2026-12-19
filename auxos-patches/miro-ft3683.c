// SPDX-License-Identifier: GPL-2.0-only
/*
 * Miro (Redmi K80 Pro, SM8750) FocalTech FT3683 SPI touchscreen for AuxiliaryOS.
 *
 * Hardware access is a port of PhorusYu/SunUEFI-miro uefi/components/miro-touch
 * (bit-banged TLMM GPIO SPI with direct rail/reset control).  Report decoding
 * follows PhorusYu/SunUEFI-miro tools/patches/miro-touch-ft3683-spi.patch,
 * the Linux FT3683 driver verified with ten simultaneous contacts on miro.
 *
 * AuxiliaryOS' GENI SPI controller enumerates the DT child as a spi_device;
 * this driver binds through that path but drives the pins itself (bit-banged)
 * and polls the controller from a kernel task.
 */
#define TAG "miro-touch"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/mmio.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/fault.h>
#include<kernel/power/regulator.h>
#include<kernel/task/task.h>
#include<kernel/time/timer.h>
#include<kernel/connections/spi.h>
#include<kernel/interaction/input/input.h>

#define MIRO_TLMM_PHYS        0x0F100000ULL
#define MIRO_TLMM_SIZE        0x100000U
#define MIRO_PIN_SET(p)       ((unsigned)(p))

#define MIRO_PIN_MISO         40U
#define MIRO_PIN_MOSI         41U
#define MIRO_PIN_CLK          42U
#define MIRO_PIN_CS           43U
#define MIRO_PIN_AVDD         114U
#define MIRO_PIN_RESET        161U
#define MIRO_PIN_IRQ          162U

#define MIRO_MAX_POINTS       10U
#define MIRO_MAX_X            1439U
#define MIRO_MAX_Y            3199U

#define MIRO_REG_TOUCH_DATA   0x01U
#define MIRO_REG_INT_ACK      0x9EU
#define MIRO_REG_CHIP_ID_L    0x9FU
#define MIRO_REG_CHIP_ID_H    0xA3U
#define MIRO_REG_POWER_MODE   0xA5U
#define MIRO_CHIP_ID_H        0x36U
#define MIRO_CHIP_ID_L        0x83U

#define MIRO_PKT_SIZE         84U
#define MIRO_HDR_LEN          7U
#define MIRO_CRC_LEN          2U

#define MIRO_EV_DOWN          0U
#define MIRO_EV_UP            1U
#define MIRO_EV_CONTACT       2U

typedef struct miro_touch{
	device devnode;
	device*dev;
	spi_device*spi;
	uint8_t*mmio;
	regulator*iovdd;
	bool iovdd_enabled;
	bool mmio_mapped;
	bool regs_saved;
	uint32_t saved_ctl[7];
	uint32_t saved_io[7];
	input_dev input;
	bool input_registered;
	task*worker;
	bool worker_started;
	bool stopping;
	uint32_t frames, events, bad, transfers;
	uint32_t nack_errs, crc_errs, edges, short_frames;
	uint8_t last_pkt[4];
	uint8_t last_rx[4];
	uint16_t active_mask;
}miro_touch;

static const unsigned miro_pins[7]={
	MIRO_PIN_MISO,MIRO_PIN_MOSI,MIRO_PIN_CLK,MIRO_PIN_CS,
	MIRO_PIN_AVDD,MIRO_PIN_RESET,MIRO_PIN_IRQ
};

static inline uint8_t*miro_reg(miro_touch*ts,unsigned pin,unsigned offset){
	return ts->mmio+(size_t)pin*0x1000U+offset;
}

static inline uint32_t miro_read_reg32(miro_touch*ts,unsigned pin,unsigned offset){
	return mmio_read32(miro_reg(ts,pin,offset));
}

static inline void miro_write_reg32(miro_touch*ts,unsigned pin,unsigned offset,uint32_t value){
	mmio_write32(miro_reg(ts,pin,offset),value);
}

static inline void miro_pin_drive(miro_touch*ts,unsigned pin,bool high){
	miro_write_reg32(ts,pin,4U,high?2U:0U);
}

static void miro_delay_ns(uint32_t ns){
	uint64_t freq=timer_read_freq(),ticks,start;
	if(!freq){
		for(volatile uint32_t i=0;i<ns/50U;i++);
		return;
	}
	ticks=(freq*(uint64_t)ns)/1000000000ULL;
	if(!ticks)ticks=1;
	start=timer_read_tick();
	while(timer_read_tick()-start<ticks)__asm__ volatile("":::"memory");
}

static inline void miro_delay_us(uint32_t us){
	miro_delay_ns(us*1000U);
}

static uint32_t miro_gpio_mux(uint32_t orig,bool output,uint32_t pull){
	uint32_t value=(orig&~0x3FFU)|(2U<<6)|pull|(output?BIT(9):0U);
	if(value&BIT(11))value|=BIT(12);
	return value;
}

static uint8_t miro_spi_byte(miro_touch*ts,uint8_t tx){
	uint8_t rx=0;
	for(unsigned i=0;i<8U;i++){
		miro_pin_drive(ts,MIRO_PIN_MOSI,(tx&0x80U)!=0);
		tx<<=1;
		miro_delay_ns(500);
		miro_pin_drive(ts,MIRO_PIN_CLK,true);
		rx=(uint8_t)((rx<<1)|(miro_read_reg32(ts,MIRO_PIN_MISO,4U)&1U));
		miro_delay_ns(500);
		miro_pin_drive(ts,MIRO_PIN_CLK,false);
	}
	return rx;
}

static uint16_t miro_crc16(const uint8_t*data,size_t length){
	uint16_t crc=0xFFFFU;
	for(size_t i=0;i<length;i++){
		crc^=data[i];
		for(unsigned b=0;b<8U;b++){
			if(crc&1U)crc=(uint16_t)((crc>>1)^0x8408U);
			else crc>>=1;
		}
	}
	return crc;
}

/* Read FT3683 register: 7-byte header (addr, 0xA0, lenhi, lenlo, 3 dummy), data, CRC16. */
static int miro_read(miro_touch*ts,uint8_t addr,uint8_t*out,unsigned length){
	uint8_t rx[4];
	uint8_t crc_lo,crc_hi;
	uint16_t expected,actual;
	if(!out||!length||length>MIRO_PKT_SIZE)return EINVAL;
	for(unsigned attempt=0;attempt<3U;attempt++){
		miro_pin_drive(ts,MIRO_PIN_CS,false);
		miro_delay_us(2);
		rx[0]=miro_spi_byte(ts,addr);
		rx[1]=miro_spi_byte(ts,0xA0);
		rx[2]=miro_spi_byte(ts,(uint8_t)(length>>8));
		rx[3]=miro_spi_byte(ts,(uint8_t)(length&0xFFU));
		memcpy(ts->last_rx,rx,sizeof(rx));
		miro_spi_byte(ts,0);
		miro_spi_byte(ts,0);
		miro_spi_byte(ts,0);
		for(unsigned i=0;i<length;i++)out[i]=miro_spi_byte(ts,0);
		crc_lo=miro_spi_byte(ts,0);
		crc_hi=miro_spi_byte(ts,0);
		miro_delay_us(2);
		miro_pin_drive(ts,MIRO_PIN_CS,true);
		miro_delay_us(10);
		ts->transfers++;
		if((rx[3]&0xA0U)!=0){
			ts->nack_errs++;
		}else{
			expected=miro_crc16(out,length);
			actual=(uint16_t)crc_lo|((uint16_t)crc_hi<<8);
			if(expected==actual)return 0;
			ts->crc_errs++;
		}
		miro_delay_us(1000);
	}
	return EIO;
}

static int miro_write_reg(miro_touch*ts,uint8_t addr,uint8_t value){
	for(unsigned attempt=0;attempt<3U;attempt++){
		uint8_t ack;
		miro_pin_drive(ts,MIRO_PIN_CS,false);
		miro_delay_us(2);
		miro_spi_byte(ts,addr);
		miro_spi_byte(ts,0);
		miro_spi_byte(ts,0);
		ack=miro_spi_byte(ts,1);
		miro_spi_byte(ts,0);
		miro_spi_byte(ts,0);
		miro_spi_byte(ts,0);
		miro_spi_byte(ts,value);
		miro_delay_us(2);
		miro_pin_drive(ts,MIRO_PIN_CS,true);
		miro_delay_us(10);
		ts->transfers++;
		if((ack&0xA0U)==0)return 0;
		miro_delay_us(1000);
	}
	return EIO;
}

static int miro_read_reg(miro_touch*ts,uint8_t addr,uint8_t*value){
	return miro_read(ts,addr,value,1U);
}

static void miro_process(miro_touch*ts,const uint8_t*buf,unsigned length){
	uint8_t mode,points;
	unsigned records;
	uint16_t new_mask=0;
	if(length<2U)return;
	memcpy(ts->last_pkt,buf,sizeof(ts->last_pkt));
	if(buf[1]==0xFF&&buf[2]==0xFF&&buf[3]==0xFF&&buf[4]==0xFF){
		ts->bad++;
		return;
	}
	mode=buf[1]>>4;
	points=buf[1]&0x0FU;
	if((mode!=0&&mode!=2)||points>MIRO_MAX_POINTS){
		ts->bad++;
		return;
	}
	ts->frames++;
	/* V1 counts active fingers; its records can also include finger-up events. */
	records=(mode==2||!points)?points:MIRO_MAX_POINTS;
	if(!records&&!ts->active_mask)return;
	for(unsigned i=0;i<records;i++){
		unsigned off,px,py;
		uint8_t ev,id;
		bool down;
		if(mode==2){
			off=4U+8U*i;
			if(off+6U>=length)break;
			px=(((buf[off]&0x0FU)<<12)|((unsigned)buf[off+1U]<<4)|(buf[off+4U]>>4))>>4;
			py=(((buf[off+2U]&0x0FU)<<12)|((unsigned)buf[off+3U]<<4)|(buf[off+4U]&0x0FU))>>4;
		}else{
			off=2U+6U*i;
			if(off+3U>=length)break;
			if((buf[off+2U]>>4)>=MIRO_MAX_POINTS)break;
			if(off+5U>=length)break;
			px=(((buf[off]&0x0FU)<<11)|((unsigned)buf[off+1U]<<3)|((buf[off+4U]>>5)&0x07U))/10U;
			py=(((buf[off+2U]&0x0FU)<<11)|((unsigned)buf[off+3U]<<3)|((buf[off+4U]>>2)&0x07U))/10U;
		}
		ev=buf[off]>>6;
		id=buf[off+2U]>>4;
		if(id>=MIRO_MAX_POINTS)continue;
		down=(ev==MIRO_EV_DOWN||ev==MIRO_EV_CONTACT);
		if(px>MIRO_MAX_X)px=MIRO_MAX_X;
		if(py>MIRO_MAX_Y)py=MIRO_MAX_Y;
		input_mt_slot(&ts->input,id);
		input_mt_report_slot_state(&ts->input,MT_TOOL_FINGER,down);
		if(down){
			new_mask|=(uint16_t)BIT(id);
			input_report_abs(&ts->input,ABS_MT_POSITION_X,(int)px);
			input_report_abs(&ts->input,ABS_MT_POSITION_Y,(int)py);
			input_report_abs(&ts->input,ABS_MT_PRESSURE,1);
			ts->events++;
		}
	}
	input_mt_sync_frame(&ts->input);
	input_sync(&ts->input);
	ts->active_mask=new_mask;
}

static int miro_worker(void*arg){
	miro_touch*ts=arg;
	uint8_t buf[MIRO_PKT_SIZE];
	unsigned long polls=0,asserted_polls=0;
	unsigned printed=0;
	bool was_asserted=false;
	bool first_stat=true;
	dev_info(ts->dev,"miro-touch polling worker started");
	while(!__atomic_load_n(&ts->stopping,__ATOMIC_ACQUIRE)){
		uint32_t io=miro_read_reg32(ts,MIRO_PIN_IRQ,4U);
		uint32_t irq_status=miro_read_reg32(ts,MIRO_PIN_IRQ,12U);
		bool asserted=(io&1U)==0U;
		bool edge=(irq_status&1U)!=0U;
		bool do_read;
		if(asserted)asserted_polls++;
		if(edge){
			ts->edges++;
			miro_write_reg32(ts,MIRO_PIN_IRQ,12U,0U);
		}
		if(asserted!=was_asserted||edge){
			dev_info(ts->dev,"irq line %s (io=%#x, status=%#x, poll=%lu, edges=%u)",
				asserted?"asserted":"released",io,irq_status,polls,ts->edges);
			was_asserted=asserted;
		}
		/* Read on level or latched edge; keep a slow heartbeat read when idle. */
		do_read=asserted||edge||(polls%20U)==0U;
		if(do_read){
			int r=miro_read(ts,MIRO_REG_TOUCH_DATA,buf,sizeof(buf));
			if(!r){
				ts->bad=0;
				if(printed<24U){
					dev_info(ts->dev,"touch frame: %02x %02x %02x %02x %02x %02x %02x %02x mode=%u pts=%u",
						buf[0],buf[1],buf[2],buf[3],buf[4],buf[5],buf[6],buf[7],
						buf[1]>>4,buf[1]&0x0FU);
					printed++;
				}
				miro_process(ts,buf,sizeof(buf));
			}else{
				ts->bad++;
				if(asserted&&ts->bad<=3U)
					dev_info(ts->dev,"asserted read failed: %s rx=%02x %02x %02x %02x",
						strerror(r),ts->last_rx[0],ts->last_rx[1],ts->last_rx[2],ts->last_rx[3]);
				if(ts->bad==1U||(ts->bad&(ts->bad-1U))==0U)
					dev_warn(ts->dev,"touch data read failed: %s (count %u)",strerror(r),ts->bad);
				/* UEFI's working single-touch path reads 14 bytes from 0x01. */
				{
					int r14=miro_read(ts,MIRO_REG_TOUCH_DATA,buf,14U);
					if(!r14){
						ts->short_frames++;
						if(ts->short_frames<=24U)
							dev_info(ts->dev,"short touch frame: %02x %02x %02x %02x %02x %02x %02x %02x mode=%u pts=%u",
								buf[0],buf[1],buf[2],buf[3],buf[4],buf[5],buf[6],buf[7],
								buf[1]>>4,buf[1]&0x0FU);
						ts->bad=0;
						miro_process(ts,buf,14U);
					}
				}
			}
		}
		if(polls%500U==0U&&(!first_stat||polls>0U)){
			dev_info(ts->dev,"stat poll=%lu asserted=%lu edges=%u transfers=%u frames=%u short=%u events=%u bad=%u nack=%u crc=%u io=%#x rx=%02x %02x %02x %02x",
				polls,asserted_polls,ts->edges,ts->transfers,ts->frames,ts->short_frames,ts->events,ts->bad,
				ts->nack_errs,ts->crc_errs,io,
				ts->last_rx[0],ts->last_rx[1],ts->last_rx[2],ts->last_rx[3]);
			first_stat=false;
		}
		polls++;
		msleep(5);
	}
	dev_info(ts->dev,"miro-touch polling worker stopped");
	return 0;
}

static void miro_restore_regs(miro_touch*ts){
	if(!ts->regs_saved||!ts->mmio_mapped)return;
	miro_pin_drive(ts,MIRO_PIN_CS,true);
	miro_pin_drive(ts,MIRO_PIN_CLK,false);
	for(unsigned i=0;i<ARRAY_SIZE(miro_pins);i++){
		miro_write_reg32(ts,miro_pins[i],4U,ts->saved_io[i]);
		miro_write_reg32(ts,miro_pins[i],0U,ts->saved_ctl[i]);
	}
	ts->regs_saved=false;
}

static int miro_cleanup(miro_touch*ts){
	int r=0,rc;
	if(ts->worker_started){
		__atomic_store_n(&ts->stopping,true,__ATOMIC_RELEASE);
		do{
			rc=task_join(ts->worker,NULL);
		}while(rc==EINTR);
		ts->worker=NULL;
		ts->worker_started=false;
		if(rc&&!r)r=rc;
	}else if(ts->worker){
		task_free(ts->worker);
		ts->worker=NULL;
	}
	if(ts->input_registered){
		rc=input_unregister_device(&ts->input);
		ts->input_registered=false;
		if(rc&&!r)r=rc;
	}
	if(ts->iovdd_enabled){
		rc=regulator_disable(ts->iovdd);
		ts->iovdd_enabled=false;
		if(rc&&!r)r=rc;
	}
	if(ts->iovdd){
		regulator_put(ts->iovdd);
		ts->iovdd=NULL;
	}
	miro_restore_regs(ts);
	if(ts->mmio_mapped){
		vfree(ts->mmio);
		ts->mmio=NULL;
		ts->mmio_mapped=false;
	}
	return r;
}

static int miro_hw_init(miro_touch*ts){
	uint8_t id_h=0,id_l=0,value=0;
	int r=0;
	/* Save the TLMM state of every pin we touch so removal can undo it. */
	for(unsigned i=0;i<ARRAY_SIZE(miro_pins);i++){
		ts->saved_ctl[i]=miro_read_reg32(ts,miro_pins[i],0U);
		ts->saved_io[i]=miro_read_reg32(ts,miro_pins[i],4U);
	}
	ts->regs_saved=true;

	/* IOVDD: pm_humu_l12 (1.8 V) through the upstream RPMh regulator stack. */
	errno=0;
	ts->iovdd=regulator_get(ts->dev,"iovdd");
	if(ts->iovdd){
		int rc=regulator_set_voltage(ts->iovdd,1800000,1800000);
		if(rc)dev_warn(ts->dev,"set iovdd voltage failed: %s",strerror(rc));
		rc=regulator_enable(ts->iovdd);
		if(!rc){
			ts->iovdd_enabled=true;
			dev_info(ts->dev,"iovdd enabled");
		}else dev_warn(ts->dev,"enable iovdd failed: %s (continuing)",strerror(rc));
	}else dev_warn(ts->dev,"iovdd regulator unavailable: %s (continuing)",strerror(errno));
	msleep(5);

	dev_info(ts->dev,"saved TLMM ctl: %08x %08x %08x %08x %08x %08x %08x",
		ts->saved_ctl[0],ts->saved_ctl[1],ts->saved_ctl[2],ts->saved_ctl[3],
		ts->saved_ctl[4],ts->saved_ctl[5],ts->saved_ctl[6]);

	/* IRQ line: input with pull-up and falling-edge raw latch (UEFI driver). */
	{
		uint32_t irq_ctl=(ts->saved_ctl[6]&~(0x3CU|BIT(9)))|3U;
		uint32_t irq_cfg=miro_read_reg32(ts,MIRO_PIN_IRQ,8U);
		if(irq_ctl&BIT(11))irq_ctl|=BIT(12);
		miro_write_reg32(ts,MIRO_PIN_IRQ,8U,irq_cfg&~(BIT(0)|BIT(7)));
		miro_write_reg32(ts,MIRO_PIN_IRQ,0U,irq_ctl);
		miro_write_reg32(ts,MIRO_PIN_IRQ,8U,(irq_cfg&~0x8FU)|BIT(4)|BIT(3));
		miro_write_reg32(ts,MIRO_PIN_IRQ,12U,0U);
	}

	/* AVDD (fixed touch rail, active high on GPIO 114). */
	miro_write_reg32(ts,MIRO_PIN_AVDD,0U,miro_gpio_mux(ts->saved_ctl[4],true,0));
	miro_pin_drive(ts,MIRO_PIN_AVDD,true);
	msleep(10);

	/* Reset is active low: hold it low, mux the SPI pins, then release it. */
	miro_write_reg32(ts,MIRO_PIN_RESET,0U,miro_gpio_mux(ts->saved_ctl[5],true,0));
	miro_pin_drive(ts,MIRO_PIN_RESET,false);

	/* SPI pins as TLMM function 2 GPIOs (MISO input, the rest outputs). */
	miro_write_reg32(ts,MIRO_PIN_MISO,0U,miro_gpio_mux(ts->saved_ctl[0],false,0));
	miro_write_reg32(ts,MIRO_PIN_MOSI,0U,miro_gpio_mux(ts->saved_ctl[1],true,0));
	miro_write_reg32(ts,MIRO_PIN_CLK,0U,miro_gpio_mux(ts->saved_ctl[2],true,0));
	miro_write_reg32(ts,MIRO_PIN_CS,0U,miro_gpio_mux(ts->saved_ctl[3],true,0));
	miro_pin_drive(ts,MIRO_PIN_CS,true);
	miro_pin_drive(ts,MIRO_PIN_CLK,false);
	miro_pin_drive(ts,MIRO_PIN_MOSI,false);
	msleep(10);
	miro_pin_drive(ts,MIRO_PIN_RESET,true);
	msleep(200);
	dev_info(ts->dev,"muxed TLMM ctl: %08x %08x %08x %08x",
		miro_read_reg32(ts,MIRO_PIN_MISO,0U),miro_read_reg32(ts,MIRO_PIN_MOSI,0U),
		miro_read_reg32(ts,MIRO_PIN_CLK,0U),miro_read_reg32(ts,MIRO_PIN_CS,0U));

	for(unsigned retry=0;retry<5U;retry++){
		r=miro_read_reg(ts,MIRO_REG_CHIP_ID_H,&id_h);
		if(!r)r=miro_read_reg(ts,MIRO_REG_CHIP_ID_L,&id_l);
		if(!r&&id_h==MIRO_CHIP_ID_H&&id_l==MIRO_CHIP_ID_L)break;
		msleep(20);
	}
	dev_info(ts->dev,"chip id read: %02x %02x (r=%d, hdr=%02x %02x %02x %02x)",
		id_h,id_l,r,ts->last_rx[0],ts->last_rx[1],ts->last_rx[2],ts->last_rx[3]);
	if(r||id_h!=MIRO_CHIP_ID_H||id_l!=MIRO_CHIP_ID_L)return r?r:ENODEV;

	{
		uint8_t ack_val=0,pwr_val=0;
		int rr;
		rr=miro_read_reg(ts,MIRO_REG_INT_ACK,&ack_val);
		dev_info(ts->dev,"init INT_ACK read: %02x (r=%d)",ack_val,rr);
		if(!rr&&ack_val!=0){
			r=miro_write_reg(ts,MIRO_REG_INT_ACK,0);
			if(r)dev_warn(ts->dev,"clear INT_ACK failed: %s",strerror(r));
			msleep(20);
		}
		rr=miro_read_reg(ts,MIRO_REG_POWER_MODE,&pwr_val);
		dev_info(ts->dev,"init POWER_MODE read: %02x (r=%d)",pwr_val,rr);
		if(!rr&&pwr_val!=0){
			r=miro_write_reg(ts,MIRO_REG_POWER_MODE,0);
			if(r)dev_warn(ts->dev,"clear POWER_MODE failed: %s",strerror(r));
			msleep(20);
		}
		/* Make sure the sensing engine and interrupt output are enabled. */
		rr=miro_read_reg(ts,0xEAU,&ack_val);
		dev_info(ts->dev,"init FTS_REG_SENSE_ONOFF read: %02x (r=%d)",ack_val,rr);
		if(!rr){
			rr=miro_write_reg(ts,0xEAU,1);
			dev_info(ts->dev,"enable sensing (0xEA=1): r=%d",rr);
			msleep(10);
		}
		rr=miro_read_reg(ts,0xEBU,&ack_val);
		dev_info(ts->dev,"init FTS_REG_IRQ_ONOFF read: %02x (r=%d)",ack_val,rr);
		if(!rr){
			rr=miro_write_reg(ts,0xEBU,1);
			dev_info(ts->dev,"enable irq output (0xEB=1): r=%d",rr);
			msleep(10);
		}
	}
	(void)value;
	dev_info(ts->dev,"FocalTech FT3683 detected (ID 0x%02x%02x)",id_h,id_l);
	return 0;
}

static int miro_probe(spi_device*spi,const spi_device_id*id){
	miro_touch*ts;
	int r,cleanup;
	(void)id;
	if(!spi||!spi->controller||!spi->controller->dev||spi->data)return EINVAL;
	ts=zalloc(sizeof(*ts));
	if(!ts)return ENOMEM;
	ts->spi=spi;
	ts->dev=&ts->devnode;
	strncpy(ts->dev->id,"miro-ft3683-touchscreen",sizeof(ts->dev->id)-1);
	ts->dev->id[sizeof(ts->dev->id)-1]=0;
	ts->dev->parent=spi->controller->dev;
	ts->dev->of=spi->of_node;
	ts->dev->status=DEVICE_STARTED;
	spi->data=ts;
	dev_info(ts->dev,"Miro FocalTech touch probe (bound as SPI device %s)",spi->name);
	ts->mmio=vmap_phys(MIRO_TLMM_PHYS,MIRO_TLMM_SIZE,MEM_MMIO,(memory_map_flags){.num=MEM_FLAG_RW});
	if(!ts->mmio){
		r=errno?:ENOMEM;
		dev_warn(ts->dev,"vmap TLMM failed: %s",strerror(r));
		spi->data=NULL;
		free(ts);
		return r;
	}
	ts->mmio_mapped=true;
	r=miro_hw_init(ts);
	if(r)goto fail;

	memzero(&ts->input,sizeof(ts->input));
	ts->input.name="FocalTech FT3683 Touchscreen";
	ts->input.phys="input/ts";
	ts->input.dev=ts->dev;
	ts->input.id.bustype=BUS_SPI;
	ts->input.kind=INPUT_DEVICE_TOUCHSCREEN;
	if((r=input_set_abs_params(&ts->input,ABS_MT_POSITION_X,0,(int)MIRO_MAX_X,0,0,0))!=0)goto fail;
	if((r=input_set_abs_params(&ts->input,ABS_MT_POSITION_Y,0,(int)MIRO_MAX_Y,0,0,0))!=0)goto fail;
	if((r=input_set_abs_params(&ts->input,ABS_MT_PRESSURE,0,255,0,0,0))!=0)goto fail;
	if((r=input_mt_init_slots(&ts->input,MIRO_MAX_POINTS,INPUT_MT_DIRECT|INPUT_MT_DROP_UNUSED))!=0)goto fail;
	if((r=input_register_device(&ts->input))!=0)goto fail;
	ts->input_registered=true;
	ts->worker=task_create_kernel_ex("miro-touch",miro_worker,ts,TASK_PRIORITY_DEFAULT,false);
	if(!ts->worker){r=errno?:ENOMEM;goto fail;}
	if((r=task_start(ts->worker))!=0)goto fail;
	ts->worker_started=true;
	dev_info(ts->dev,"FocalTech FT3683 touchscreen registered: 1440x3200, 10 contacts, polling");
	return 0;
fail:
	dev_warn(ts->dev,"miro touch probe failed: %s",strerror(r));
	cleanup=miro_cleanup(ts);
	if(!cleanup)free(ts);
	spi->data=NULL;
	return cleanup?:r;
}

static int miro_remove(spi_device*spi){
	miro_touch*ts=spi?spi->data:NULL;
	int r;
	if(!ts)return 0;
	r=miro_cleanup(ts);
	spi->data=NULL;
	if(!r)free(ts);
	return r;
}

static const spi_device_id miro_ids[]={{.name="focaltech_ts"},{}};
static const of_match miro_matches[]={
	{.compatible="focal,touch-spi"},
	{},
};

static spi_driver miro_spi_driver={
	.name="miro-ft3683",
	.id_table=miro_ids,
	.of_match_table=miro_matches,
	.probe=miro_probe,
	.remove=miro_remove,
};

static void miro_touch_init(void){
	int r=spi_register_driver(&miro_spi_driver);
	if(r&&r!=EEXIST)log_warn("miro FT3683 driver registration failed: %s",strerror(r));
}
KERNEL_CONSTRUCTOR(miro_touch_init);
INITDATA(miro_touch_driver,INITDATA_SPI_DRIVER,&miro_spi_driver);
