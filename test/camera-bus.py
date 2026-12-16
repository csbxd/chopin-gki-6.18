"""Exercise the compiled K10A AP-channel transfer rules with an in-memory FIFO."""
from pathlib import Path
import subprocess
import tempfile

src = (Path(__file__).resolve().parents[1]/'chopin/chopin-iic9.c').read_text()
code = r'''
#include <assert.h>
#include <stdbool.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#define __iomem
#define BIT(x) (1U<<(x))
#define ARRAY_SIZE(x) (sizeof(x)/sizeof(*(x)))
#define I2C_M_RD 1
#define I2C_M_DMA_SAFE 512
#define dev_err_ratelimited(...)
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
struct clk {int on;};
struct i2c_adapter {void *data;};
struct i2c_msg {u16 addr, flags, len; u8 *buf;};
#define i2c_get_adapdata(bus) ((bus)->data)
static int clk_enable(struct clk *c){assert(!c->on);c->on=1;return 0;}
static void clk_disable(struct clk *c){assert(c->on);c->on=0;}
static int tx,rx,pattern;
static bool read_zero;
static u8 txbuf[3];
static void writeb(u8 b,void *p){assert(tx<3);txbuf[tx++]=b;}
static u8 readb(void *p){assert(rx<4);rx++;return read_zero?0:pattern?pattern:rx;}
static void writew(u16 x,void *p){*(u16*)p=x;}
static u16 readw(void *p){return *(u16*)p;}
static int failure;
#define readw_poll_timeout(p,v,c,delay,deadline) ({(v)=failure?8:1;assert(c);0;})
''' + src[src.index('#define DATA'):src.index('static u32 iic9_caps')] + r'''
static u16 regs[128];
static struct clk clock;
static struct chopin_iic9 iic={.clk=&clock,.ap=regs,.camera=true};
static u8 addr[3],data[8];
static int cases;
static void test(int bus,int device,int reg,int wlen,int rlen,int n,int flags,int accepted){
 struct i2c_msg m[]={{.addr=device,.len=wlen,.buf=addr},
                     {.addr=device,.len=rlen,.buf=data,.flags=flags}};
 iic.index=bus;addr[0]=reg/256;addr[1]=reg&255;
 tx=rx=0;regs[START/2]=0;cases++;
 int result=iic9_xfer(&iic.bus,m,n);
 assert(!clock.on);
 if(!accepted){
  assert(result==-EOPNOTSUPP && !tx && !rx && !regs[START/2]);
  return;
 }
 assert(tx==wlen&&txbuf[0]==addr[0]&&(wlen<2||txbuf[1]==addr[1]));
 assert(regs[TARGET/2]==(device<<1)&&regs[TX_LEN/2]==wlen&&regs[COUNT/2]==n);
 assert(regs[RX_LEN/2]==(n==2?rlen:0));
 if(failure){assert(result==-EREMOTEIO && !rx);return;}
 assert(result==n&&rx==(n==2?rlen:0));
 for(int i=0;i<rx;i++)assert(data[i]==(read_zero?0:pattern?pattern:i+1));
}
int main(void){
 iic.bus.data=&iic;
 for(int bus=0;bus<=9;bus++)for(int dev=0x50;dev<=0x52;dev++){
  bool routed=((bus==2||bus==4)&&dev==0x51)||(bus==8&&(dev==0x50||dev==0x52));
  test(bus,dev,0,2,0,1,0,0);
  test(bus,dev,0,3,0,1,0,0);
  for(int i=0;i<6;i++){
   test(bus,dev,0,2,i,2,I2C_M_RD,routed&&i>0&&i<=4);
   test(bus,dev,16381,2,i,2,I2C_M_RD,routed&&i>0&&i<=3);
   test(bus,dev,16384,2,i,2,I2C_M_RD,0);
   test(bus,dev,0,2,i,2,0,0);
   test(bus,dev,0,1,i,2,I2C_M_RD,0);
  }
 }
 test(2,0x10,0x300b,2,1,2,I2C_M_RD,1);
 test(2,0x10,0x300b,2,2,2,I2C_M_RD,0);
 /* DW9800VAF VCM whitelist on I2C2 @ 0x0c only */
 addr[0]=0x02;addr[1]=0x01;test(2,0x0c,0x0201,2,0,1,0,1);
 addr[0]=0x06;addr[1]=0x80;test(2,0x0c,0x0680,2,0,1,0,1);
 addr[0]=0x07;addr[1]=0x66;test(2,0x0c,0x0766,2,0,1,0,1);
 addr[0]=0x05;addr[1]=0x00;test(2,0x0c,0x0500,2,0,1,0,0);
 addr[2]=0xfe;test(2,0x0c,0x0303,3,0,1,0,1);
 addr[2]=0x00;test(2,0x0c,0x0304,3,0,1,0,0);
 test(4,0x0c,0x0201,2,0,1,0,0);
 test(2,0x0c,0x0300,1,1,2,I2C_M_RD,1);
 test(2,0x0c,0x0400,1,1,2,I2C_M_RD,1);
 test(2,0x0c,0x0500,1,1,2,I2C_M_RD,0);
 test(9,0x5a,0,1,1,2,I2C_M_RD,1);
 test(9,0x5a,0,1,2,2,I2C_M_RD,0);
 test(9,0x28,0x0308,2,0,1,0,1);
 test(9,0x28,0x0408,2,0,1,0,0);
 test(9,0x28,0x0680,2,0,1,0,1);
 test(8,0x37,0xf000,1,1,2,I2C_M_RD,1);
 test(8,0x1a,0x16,2,1,2,I2C_M_RD,1);
 for(int index=2;index<=4;index+=2){
  int reg=index==2?0x50c1:0x5081;
  int value=index==2?1:9;
  test(index,0x10,0x100,2,1,2,I2C_M_RD,1);
  test(index,0x10,0x380f,2,1,2,I2C_M_RD,1);
  test(index,0x10,0x3810,2,1,2,I2C_M_RD,0);
  addr[2]=1;
  test(index,0x10,0x100,3,0,1,0,0);
  test(index,0x10,index==2?0x5081:0x50c1,2,1,2,I2C_M_RD,0);
  pattern=0x42;test(index,0x10,reg,2,1,2,I2C_M_RD,1);pattern=0;
  test(index,0x10,0x100,3,0,1,0,0);
  addr[2]=value;test(index,0x10,reg,3,0,1,0,1);
  addr[2]=1;test(index,0x10,0x100,3,0,1,0,0);
  pattern=value;test(index,0x10,reg,2,1,2,I2C_M_RD,1);pattern=0;
  test(index,0x10,0x100,3,0,1,0,1);
  test(index,0x10,0x100,3,0,1,0,0);
  addr[2]=0;test(index,0x10,reg,3,0,1,0,1);
  read_zero=true;test(index,0x10,reg,2,1,2,I2C_M_RD,1);read_zero=false;
  addr[2]=1;test(index,0x10,0x100,3,0,1,0,1);
  test(index,0x10,0x100,3,0,1,0,0);
  addr[2]=0;test(index,0x10,0x100,3,0,1,0,1);
  addr[2]=0xa0;test(index,0x10,0x3208,3,0,1,0,1);
  addr[2]=0xa1;test(index,0x10,0x3208,3,0,1,0,index==2);
  addr[2]=0x67;test(index,0x10,0x3208,3,0,1,0,0);
  test(index,0x10,0x3501,3,0,1,0,1);
  test(index,0x10,0x3509,3,0,1,0,1);
  test(index,0x51,0x3509,3,0,1,0,0);
  addr[2]=0x42;test(index,0x10,reg,3,0,1,0,0);
  addr[2]=1;test(index,0x10,0x0100,3,0,1,0,0);
  for(int k=0;k<11;k++){
   const struct ov_table *table=&ov_modes[index==4][k];
   for(int j=0;j<table->count;j++){
    addr[2]=table->regs[j];test(index,0x10,table->regs[j]>>8,3,0,1,0,1);
   }
  }
  addr[2]=1;
  test(index,0x10,0x103,3,0,1,0,1);
  test(index,0x10,0x5f80,3,0,1,0,index==2);
  test(index,0x10,0x624f,3,0,1,0,index==2);
  test(index,0x51,0x103,3,0,1,0,0);
  const u32 *rows=index==2?init_ov64b40sunny:init_ov16a1qofilm;
  int count=index==2?ARRAY_SIZE(init_ov64b40sunny):ARRAY_SIZE(init_ov16a1qofilm);
  for(int j=0;j<count;j++){
   addr[2]=rows[j];test(index,0x10,rows[j]>>8,3,0,1,0,1);
   assert(txbuf[2]==addr[2]);
  }
 }
 /* I2C8 @ 0x37 (GC02M1 8-bit macro) */
 test(8,0x37,0x3e00,2,0,1,0,1); /* standby */
 test(8,0x37,0x3e90,2,0,1,0,0); /* stream-on blocked without pattern readback */
 test(8,0x37,0x8c11,2,0,1,0,1); /* chart pattern */
 test(8,0x37,0x8c10,2,0,1,0,1); /* live pattern */
 test(8,0x37,0x8c42,2,0,1,0,0); /* arbitrary pattern blocked */
 pattern=0x11;test(8,0x37,0x8c00,1,1,2,I2C_M_RD,1);pattern=0;
 test(8,0x37,0xfe00,2,0,1,0,1); /* page-0 switch preserves pattern latch */
 test(8,0x37,0x3e90,2,0,1,0,1); /* stream-on allowed once */
 test(8,0x37,0x3e90,2,0,1,0,0); /* latch consumed */
 for(size_t j=0;j<ARRAY_SIZE(init_gc02m1sunny);j++)
  test(8,0x37,init_gc02m1sunny[j],2,0,1,0,1);
 /* I2C8 @ 0x1a (IMX355 16-bit wide) */
 addr[2]=1;test(8,0x1a,0x0100,3,0,1,0,0); /* stream-on blocked without pattern readback */
 addr[2]=2;test(8,0x1a,0x0601,3,0,1,0,1); /* chart pattern */
 pattern=2;test(8,0x1a,0x0601,2,1,2,I2C_M_RD,1);pattern=0;
 addr[2]=1;test(8,0x1a,0x0100,3,0,1,0,1); /* stream-on allowed once */
 test(8,0x1a,0x0100,3,0,1,0,0); /* latch consumed */
 addr[2]=0;test(8,0x1a,0x0100,3,0,1,0,1); /* standby */
 for(size_t j=0;j<ARRAY_SIZE(init_imx355sunny);j++){
  addr[2]=init_imx355sunny[j];test(8,0x1a,init_imx355sunny[j]>>8,3,0,1,0,1);
 }
 for(int k=0;k<8;k++){
  const struct ov_table *table=&ov_modes[3][k];
  for(size_t j=0;j<table->count;j++){
   addr[2]=table->regs[j];test(8,0x1a,table->regs[j]>>8,3,0,1,0,1);
  }
 }
 failure=1;test(2,0x51,0,2,4,2,I2C_M_RD,1);
 failure=0;iic.camera=false;
 test(4,0x51,0,2,4,2,I2C_M_RD,0);
 printf("%d AP I2C routing, length, direction and cleanup cases passed\n",cases);
}
'''
with tempfile.TemporaryDirectory() as directory:
    exe = Path(directory)/'iic'
    subprocess.run(['cc','-O2','-Wall','-Werror','-fsanitize=undefined','-fno-sanitize-recover=all',
                    '-I',Path(__file__).resolve().parents[1]/'chopin',
                    '-o',exe,'-xc','-'],input=code,text=True,check=True)
    subprocess.run([exe],check=True)
