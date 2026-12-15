"""Run the board's actual CAM power code against a fault-injecting register model."""
from pathlib import Path
import subprocess
import tempfile

source = (Path(__file__).resolve().parents[1] / "chopin/chopin-receiver.h").read_text()
driver = source[source.index("struct cam_bus_gate {"):source.index("static bool camera_uid")]
driver += source[source.index("static bool sen_live(struct receiver *r)\n{"):source.index("static int sen_mmap")]
driver += (Path(__file__).resolve().parents[1] / "chopin/chopin-disp-bus.h").read_text()
stub = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
#define BIT(n) (1U << (n))
#define GENMASK(h,l) ((UINT32_MAX>>(31-(h))) & (UINT32_MAX<<(l)))
#define ARRAY_SIZE(a) (sizeof(a)/sizeof(*(a)))
#define __iomem
#define lockdep_assert_held(m) ((void)(m))
#define readl_poll_timeout(p,v,ok,gap,limit) ({ \
  assert((gap) > 0 && (limit) <= 20000); (v) = readl(p); (ok) ? 0 : -ETIMEDOUT; })
struct cam { u32 *top; bool fault; int lock; void *pll; };
struct receiver {
  struct cam *cam;
  struct cam_mdp *mdp;
  void *spm, *infra, *cg;
  bool domain_owned, gate_owned, proven;
  u32 owned_raw, raw_isolation;
  struct image_bus *images;
  struct cam_raw *raw;
  u32 image_isolation[3], owned_img;
  u32 cycles, stage, cam_gates;
  int domain_err;
};
static u32 spm[1024], infra[1024], cg[3], top[64];
static int hang, writes, top_fail, tests;
static struct cam cam;
static struct receiver r;
static int regmap_read(u32 *m, int reg, u32 *v) {
  assert(m == top && !(reg%4) && reg<256);
  *v = m[reg/4]; return reg == top_fail ? -EIO : 0;
}
static u32 readl(void *p) { return *(u32 *)p; }
static void writel(u32 val, void *p);
'''
tests = r'''
static void writel(u32 v, void *p) {
  writes++;
  if (p == spm + CAM_POWER_REG/4) {
    u32 *a = spm + 0x16c/4, *b = spm + 0x170/4;
    assert(!((*(u32 *)p ^ v) & ~0x11fU));
    if ((v & 12) == 12) {
      *a |= CAM_MAIN;
      if (hang != 2) *b |= CAM_MAIN;
    }
    if (!(v & 12)) {
      *a &= ~CAM_MAIN;
      if (hang != 25) *b &= ~CAM_MAIN;
    }
    if (hang != r.stage)
      v = (v & ~CAM_SRAM_ACK) | ((v & CAM_SRAM) << 4);
    *(u32 *)p = v;
    return;
  }
  if (p == cg+1 || p == cg+2) {
    assert(v == CAM_SEN_CG && r.domain_owned);
    if (hang != r.stage) cg[0] = p == cg+1 ? cg[0]|v : cg[0]&~v;
    return;
  }
  for (unsigned i=0; i<ARRAY_SIZE(cam_isolate); i++) {
    const struct cam_bus_gate *g = cam_isolate+i;
    if (v != g->mask) continue;
    assert(r.domain_owned && (p == infra+g->set/4 || p == infra+g->clear/4));
    if (hang == r.stage) return;
    if (p == infra+g->set/4) {
      assert(r.stage == 20+i);
      infra[g->reg/4] |= v; infra[g->ack/4] |= v;
    } else {
      const int order[] = {6,7,4,5};
      assert(r.stage == order[i]);
      infra[g->reg/4] &= ~v; infra[g->ack/4] &= ~v;
    }
    /* Check both intermediate and final CAM states while RDMA is live. */
    if (hang < 0)
      assert(!chopin_disp_mm_blocked(infra[0x2d0/4], infra[0x2ec/4]));
    return;
  }
  assert(!"unexpected register");
}
static void reset(void) {
  tests++;
  cam = (struct cam){.top=top};
  r = (struct receiver){.spm=spm, .infra=infra, .cg=cg, .cam=&cam};
  top_fail = hang = -1; writes=0;
  memset(infra, 0, sizeof(infra));
  spm[0x16c/4] = spm[0x170/4] = 0x10580fff;
  spm[CAM_POWER_REG/4] = 0x1112;
  top[8]=8<<8; top[12]=3<<16; top[44]=0x505<<16; top[48]=0x505;
  infra[0x710/4] = BIT(4) | BIT(1);
  infra[0x250/4] = BIT(22);
  infra[0x2d0/4] = BIT(18) | 63;
  cg[0]=0x3ffff;
}
int main(void) {
  const u32 disp1=BIT(0)|BIT(6)|BIT(8)|BIT(10)|BIT(12)|BIT(14)|BIT(16)|BIT(20)|BIT(24)|BIT(26);
  const u32 disp2=BIT(1)|BIT(7)|BIT(9)|BIT(15)|BIT(17)|BIT(21)|BIT(25)|BIT(27);
  assert((disp1|disp2)==CHOPIN_DISP_MM_MASK);
  /* Replay ROM 158 before and after the UI stopped updating. */
  assert(!chopin_disp_mm_blocked(0,0x55554815));
  assert(!chopin_disp_mm_blocked(0x3f,0x5555483f));
  assert(!chopin_disp_mm_blocked(0x15,0x55554815));
  for (unsigned int i=0; i<4; i++) {
    u32 bits=i<<14;
    assert(chopin_disp_img_blocked(bits,0,0x300,0x1112)==(i==2));
    assert(chopin_disp_img_blocked(bits,0,0,0x1112)==(i!=0));
    assert(chopin_disp_img_blocked(bits,0,0x300,0xd)==(i!=0));
    assert(chopin_disp_img_blocked(bits,0,0x301,0x1112)==(i!=0));
    assert(chopin_disp_img_blocked(bits|BIT(6),0,0x300,0x1112));
    assert(chopin_disp_img_blocked(bits,CHOPIN_DISP_MM_MASK,0x300,0x1112));
    assert(chopin_disp_img_blocked(bits|0xfc003f,0,0x300,0x1112)==(i==2));
  }
  for(u32 raw=0;raw<64;raw++) {
    bool safe=!(raw&12) || raw==7 || raw==15 || raw==31 || raw==63;
    assert(chopin_disp_mm_blocked(raw<<18,0)==!safe);
    assert(chopin_disp_mm_blocked((raw<<18)|63,0)==!safe);
    assert(chopin_disp_mm_blocked((raw<<18)|BIT(6),0));
    assert(chopin_disp_mm_blocked((raw<<18)|63,disp1|disp2));
  }
  for(u32 x=0; x<64; x++) {
    assert(chopin_disp_mm_blocked(x,0) == ((x&3) && x!=21 && x!=63));
    assert(chopin_disp_mm_blocked(x,disp1|disp2));
    for (int j=6; j<32; j++)
      if (BIT(j)&(disp1|disp2))
        assert(chopin_disp_mm_blocked(x|BIT(j),0));
  }
  for (int gate=0; gate<=1; gate++) {
    reset();
    if (!gate) cg[0] &= ~CAM_SEN_CG;
    u32 init=cg[0];
    for (int cycle=1; cycle<=5; cycle++) {
      assert(!receiver_vote(&r,true) && sen_live(&r));
      assert(cg[0]==(init & ~CAM_SEN_CG) && r.gate_owned==gate);
      assert(!receiver_vote(&r,false) && !sen_live(&r));
      assert(cg[0]==init && !r.domain_owned && !r.gate_owned && !cam.fault);
      assert(spm[0x16c/4]==0x10580fff && spm[0x170/4]==0x10580fff);
      assert(spm[CAM_POWER_REG/4]==0x1112 && r.cycles==cycle);
      assert(infra[0x710/4]==18 && infra[0x250/4]==BIT(22));
      assert(infra[0x2d0/4]==(BIT(18)|63));
    }
  }
  for (int i=19;i<=26;i++) {
    if (i==21 || i==22) continue;
    for (int j=0;j<2;j++) {
      reset(); spm[0x16c/4+j]^=BIT(i);
      assert(receiver_vote(&r,true)==-EBUSY && !writes);
    }
  }
  reset(); spm[CAM_POWER_REG/4]^=1;
  assert(receiver_vote(&r,true)==-EBUSY && !writes);
  const int muxes[]={0x20,0x30,0xb0,0xc0}, bits[]={15,23,31,15};
  for (int i=0;i<4;i++) {
    reset(); top_fail=muxes[i];
    assert(receiver_vote(&r,true)==-EIO && !writes);
    reset(); top[muxes[i]/4]^=BIT(bits[i]);
    assert(receiver_vote(&r,true)==-ERANGE && !writes);
  }
  for (int i=2;i<=8;i++) {
    reset(); hang=i;
    assert(receiver_vote(&r,true)==-ETIMEDOUT);
    assert(!cam.fault && !r.domain_owned && spm[CAM_POWER_REG/4]==0x1112);
    assert(spm[0x16c/4]==0x10580fff && spm[0x170/4]==0x10580fff);
  }
  for (int i=19;i<=25;i++) {
    reset(); assert(!receiver_vote(&r,true)); hang=i==19 ? 9 : i;
    assert(receiver_vote(&r,false)==-ETIMEDOUT);
    assert(cam.fault && !r.cycles && r.domain_owned);
  }
  reset(); assert(!receiver_vote(&r,true));
  spm[0x170/4] |= BIT(24); writes=0;
  assert(receiver_vote(&r,false)==-EBUSY && cam.fault && !writes);
  printf("CAM domain: %d cases, including 10 successful round trips\n",tests);
}
'''
def run(text):
    with tempfile.TemporaryDirectory() as temp:
        exe = Path(temp) / "cam-domain"
        subprocess.run(["cc", "-std=gnu11", "-Wall", "-Werror", "-O2", "-fsanitize=undefined",
                        "-fno-sanitize-recover=all", "-o", exe, "-xc", "-"],
                       text=True, input=text, check=True)
        subprocess.run([exe], check=True)


if __name__=='__main__':
    run(stub + driver + tests)
