"""Check ISP6s event delivery without a device. No frame is fabricated on timeout."""
from pathlib import Path
import runpy

here=Path(__file__).resolve()
run=runpy.run_path(str(here.with_name('camera-domain.py')))['run']
path=here.parents[1]/'chopin/chopin-cam-event.h'
pre=r'''
#include <assert.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <sys/ioctl.h>
typedef uint32_t u32;
typedef uint32_t atomic_t;
typedef int wait_queue_head_t;
#define BIT(n) (1U<<(n))
#define init_waitqueue_head(p) (*(p)=0)
#define wake_up_interruptible_all(p) (++*(p))
#define atomic_inc(p) (++*(p))
#define atomic_dec(p) (--*(p))
#define atomic_read(p) (*(p))
#define atomic_set(p,v) (*(p)=(v))
#define atomic_or(v,p) (*(p)|=(v))
#define atomic_andnot(v,p) (*(p)&=~(v))
#define atomic_fetch_andnot(v,p) __atomic_fetch_and((p),~(v),__ATOMIC_SEQ_CST)
#define msecs_to_jiffies(v) (v)
static int intr;
#define wait_event_interruptible_timeout(q,event,t) ((event)?1:intr)
'''
tests=r'''
int main(void){
 _Static_assert(ISP6S_WAIT==0x40386b03 && ISP6S_CLEAR==0x40106b04 && ISP6S_NAME==0x80246b0e,"ISP6s");
 struct isp_event_queue q;
 struct cam_event_wait req={.mask=1,.timeout_ms=1};
 isp_event_init(&q);
 assert(isp_event_consume(&q,&req)==-EFAULT && q.timeouts==1 && !q.waiters && !q.wait);
 intr=-EINTR;assert(isp_event_consume(&q,&req)==-EINTR&&!q.waiters);intr=0;
 isp_event_post(&q,BIT(4),0,false);assert(!q.wait);
 isp_event_post(&q,BIT(0)|BIT(6)|BIT(11)|BIT(16),BIT(5),false);
 assert(q.sof==1&&q.vsync==1&&q.wait==1);
 for(req.key=0;req.key<32;req.key++){
  req.mask=BIT(0)|BIT(6);req.kind=0;
  assert(!isp_event_consume(&q,&req));assert(q.status[0][req.key]==BIT(16));
  req.mask=BIT(5);req.kind=1;assert(!isp_event_consume(&q,&req));
  assert(!q.status[1][req.key]);
 }
 assert(isp_event_consume(&q,&req)==-EINVAL);
 req.key=7;req.kind=0;req.mask=BIT(16);req.clear=2;
 assert(!isp_event_consume(&q,&req)&&!q.status[0][7]&&q.status[0][6]==BIT(16));
 isp_event_post(&q,BIT(11)|BIT(16),0,true);assert(q.status[0][7]==BIT(11));
 req.mask=BIT(11);req.clear=1;
 assert(isp_event_consume(&q,&req)==-EFAULT&&!q.status[0][7]);
 req.key=6;req.clear=3;
 assert(isp_event_consume(&q,&req)==-EFAULT&&!q.status[0][6]);
 req.kind=2;assert(isp_event_consume(&q,&req)==-EINVAL);
 req.kind=1;req.mask=0;assert(isp_event_consume(&q,&req)==-EINVAL);
 puts("32 ISP clients, signal and DMA delivery, clear, timeout and interruption passed");
}
'''
fixture=pre+path.read_text()
if __name__=='__main__':
    run(fixture+tests)
