"""Test the K10A DMA translation checks with synthetic scatterlists."""
from pathlib import Path
import subprocess
import tempfile

src = (Path(__file__).resolve().parents[1]/'chopin/chopin-cam-dma.h').read_text()
prelude = r'''
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>
#include <assert.h>
#include <fcntl.h>
typedef uint64_t dma_addr_t, u64;
typedef uint32_t u32;
#define PAGE_SHIFT 12
#define PAGE_SIZE (1U<<PAGE_SHIFT)
#define SZ_16K 16384
#define SZ_8M (8U<<20)
#define SZ_64M (1U<<26)
#define DMA_BIDIRECTIONAL 0
#define IS_ALIGNED(x,s) (!((x)&((s)-1)))
#define IS_ERR(x) ((uintptr_t)(x)>UINTPTR_MAX-4096)
#define PTR_ERR(x) ((long)(x))
#define ERR_PTR(x) ((void *)(intptr_t)(x))
struct device {int state;};
struct platform_device {struct device dev;};
struct iommu_domain {
 struct {u64 aperture_start, aperture_end;bool force_aperture;} geometry;
 bool translated;
};
struct cam_mdp {
 struct platform_device *endpoint;
 void *r,*larb;
 bool bound,pm_on,allowed;
 u32 maps,stage,pages,tests;
};
struct dma_buf {size_t size;};
struct dma_heap {int id;};
struct dma_buf_attachment {struct dma_buf *dmabuf;};
struct scatterlist {u64 da,pa;u32 dma_len,length,offset;};
struct sg_table {struct scatterlist *sgl;u32 nents,orig_nents;};
static struct device bus;
static struct iommu_domain dom,ccu;
static struct device ctrl;
static struct platform_device endpoint;
static struct cam_mdp m;
static u32 larb[256];
static struct dma_heap heap;
static struct dma_buf buf;
static struct dma_buf_attachment a;
static struct sg_table table;
static struct scatterlist sglist[4];
static int fault,allocated,attached,mapped,checks;
static u64 base;
static struct iommu_domain *iommu_get_domain_for_dev(struct device *d){
 if(d==&ctrl)return &ccu;
 assert(d==&endpoint.dev);return fault==1?NULL:&dom;
}
static bool iommu_is_dma_domain(struct iommu_domain *d){return d->translated;}
static bool mdp_powered(void *r){return r==&bus && bus.state;}
static u32 readl(void *p){assert(p==&larb[0x380/4]);return *(u32*)p;}
static struct dma_heap *dma_heap_find(const char *n){assert(!strcmp(n,"system"));return fault==2?NULL:&heap;}
static void dma_heap_put(struct dma_heap *h){assert(h==&heap);}
static struct dma_buf *dma_heap_buffer_alloc(struct dma_heap *h,size_t n,u32 f,u64 x){
 assert(h==&heap&&n==SZ_16K&&f==(O_RDWR|O_CLOEXEC)&&!x);
 if(fault==3)return ERR_PTR(-ENOMEM);
 allocated++;buf.size=n;return &buf;
}
static void dma_buf_put(struct dma_buf *b){assert(b==&buf&&allocated==1&&!mapped&&!attached);allocated--;}
static struct dma_buf_attachment *dma_buf_attach(struct dma_buf *b,struct device *d){
 assert((d==&endpoint.dev||d==&ctrl)&&b==&buf&&allocated==1);
 if(fault==4)return ERR_PTR(-EIO);
 a.dmabuf=b;attached++;return &a;
}
static struct sg_table *dma_buf_map_attachment_unlocked(struct dma_buf_attachment *att,int dir){
 assert(att==&a&&!dir&&attached==1&&!mapped);
 if(fault==5)return ERR_PTR(-ERANGE);
 mapped=1;return &table;
}
static void dma_buf_unmap_attachment_unlocked(struct dma_buf_attachment *att,struct sg_table *s,int dir){
 assert(att==&a&&s==&table&&!dir&&mapped==1);mapped=0;
}
static void dma_buf_detach(struct dma_buf *b,struct dma_buf_attachment *att){
 assert(att==&a&&b==&buf&&attached==1&&!mapped);attached=0;
}
#define for_each_sgtable_dma_sg(t,s,i) for((i)=0,(s)=(t)->sgl;(i)<(t)->nents;(i)++,(s)++)
#define for_each_sgtable_sg(t,s,i) for((i)=0,(s)=(t)->sgl;(i)<(t)->orig_nents;(i)++,(s)++)
#define sg_dma_address(s) ((s)->da)
#define sg_dma_len(s) ((s)->dma_len)
#define sg_phys(s) ((s)->pa)
static u64 iommu_iova_to_phys(struct iommu_domain *d,u64 address){
 assert((d==&dom||d==&ccu)&&address>=base&&address<base+SZ_16K);
 if(fault==40 && d==&dom)return 0;
 unsigned int i=(address-base)>>PAGE_SHIFT;
 if(!mapped)return fault==7?1:0;
 return sglist[i].pa+(fault==6&&i==3?PAGE_SIZE:0);
}
'''
logic = src[src.index('#define CAM_DMA_START'):src.index('static int mdp_endpoint_probe(')]
logic += src[src.index('struct camera_mapping {'):src.index('#endif')]
checks=r'''
static void prep(void){
 fault=0;checks++;
 assert(!mapped&&!allocated&&!attached);
 base=0x2ff000000ULL;
 dom=(struct iommu_domain){{0x200000000ULL,0x2ff7fffffULL,true},true};
 bus.state=1;
 larb[0x380/4]=0xaa01;
 m=(struct cam_mdp){.endpoint=&endpoint,.r=&bus,.larb=larb,.bound=1,.allowed=1,.pm_on=1};
 table=(struct sg_table){sglist,4,4};
 for(int i=0;i<4;i++)sglist[i]=(struct scatterlist){
   base+PAGE_SIZE*i, 0x48000000ULL+3*PAGE_SIZE*i,PAGE_SIZE,PAGE_SIZE,0};
}
static void reject(void){
 assert(mdp_selftest(&m)<0 && !m.tests&&!allocated&&!mapped&&!attached);
}
int main(void){
 (void)mdp_map_buf;
 assert(!mdp_iova_ok(0x200000000ULL,0));
 assert(!mdp_iova_ok(0x200000001ULL,PAGE_SIZE));
 assert(!mdp_iova_ok(0x200000000ULL,PAGE_SIZE+1));
 assert(!mdp_iova_ok(UINT64_MAX-4095,8192));
 assert(!mdp_iova_ok(0x1fffff000ULL,PAGE_SIZE));
 assert(!mdp_iova_ok(0x240000000ULL,PAGE_SIZE));
 assert(!mdp_iova_ok(0x23ffff000ULL,8192));
 assert(!mdp_iova_ok(0x247fff000ULL,8192));
 assert(mdp_iova_ok(0x248000000ULL,PAGE_SIZE));
 assert(mdp_iova_ok(0x2ff7ff000ULL,PAGE_SIZE));
 assert(!mdp_iova_ok(0x2ff7ff000ULL,PAGE_SIZE*2));
 assert(!mdp_iova_ok(0x2ff800000ULL,PAGE_SIZE));
 assert(!mdp_iova_ok(0x2fffff000ULL,PAGE_SIZE));
 assert(!mdp_iova_ok(0x2fffff000ULL,8192));
 prep();assert(!mdp_selftest(&m)&&m.tests==1&&m.maps==1&&m.pages==4);
 prep();table.nents=1;sglist[0].dma_len=SZ_16K;assert(!mdp_selftest(&m));
 for(int i=1;i<=7;i++){prep();fault=i;reject();}
 prep();m.pm_on=0;reject();
 prep();bus.state=0;reject();
 prep();m.allowed=0;reject();
 prep();m.bound=0;reject();
 prep();larb[0x380/4]=1;reject();
 prep();dom.translated=0;reject();
 prep();dom.geometry.aperture_start=0;reject();
 prep();dom.geometry.aperture_end--;reject();
 prep();dom.geometry.aperture_end=0x2ffffffffULL;reject();
 prep();dom.geometry.force_aperture=false;reject();
 prep();table.nents=0;reject();
 prep();table.orig_nents=2;reject();
 prep();sglist[0].da=0x240000000ULL;reject();
 prep();sglist[2].da+=PAGE_SIZE;reject();
 prep();sglist[1].length--;reject();
 prep();sglist[3].dma_len++;reject();
 prep();sglist[2].offset=4;reject();
 for(int i=0;i<2;i++){
  u64 lo=i?CCU_CTRL_START:CCU_DDR_START;
  assert(camera_range_ok(lo,lo,SZ_64M)&&camera_range_ok(lo,lo+SZ_64M-PAGE_SIZE,PAGE_SIZE));
  assert(!camera_range_ok(lo,lo-1,PAGE_SIZE)&&!camera_range_ok(lo,lo+SZ_64M,PAGE_SIZE));
  assert(!camera_range_ok(lo,lo+PAGE_SIZE,SZ_64M)&&!camera_range_ok(lo,lo,PAGE_SIZE+1));
  assert(!camera_range_ok(lo,UINT64_MAX-PAGE_SIZE+1,PAGE_SIZE));
  for(int j=0;j<4;j++){
   prep();base=lo+SZ_64M-SZ_16K;
   for(int k=0;k<4;k++)sglist[k].da=base+k*PAGE_SIZE;
   ccu=(struct iommu_domain){{lo,lo+SZ_64M-1,true},true};
   if(j==1)fault=40;
   if(j==2)ccu.geometry.aperture_start+=PAGE_SIZE;
   if(j==3)sglist[0].da=lo-PAGE_SIZE;
   assert((camera_test_for(&m,&ctrl,lo)==0)==(j==0));
   assert(!mapped&&!allocated&&!attached);
  }
 }
 printf("Camera DMA: %d mapping and rollback checks plus 28 aperture checks passed\n",checks);
}
'''
with tempfile.TemporaryDirectory() as temp:
    exe = Path(temp)/'dma'
    subprocess.run(['cc','-std=gnu11','-Wall','-Werror','-O2','-fsanitize=undefined',
                    '-fno-sanitize-recover=all','-o',exe,'-xc','-'],input=prelude+logic+checks,text=True,check=True)
    subprocess.run([exe],check=True)
