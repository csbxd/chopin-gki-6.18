/* Host substitutes for credentials and the LSM context API. Policy lives in
 * chopin-cam-iova.h. SID 0, out-of-range and 6 exercise distinct failures. */
static struct cred { u32 uid, sid; } caller = { 20000, 4 };
static const char *const contexts[] = {
 NULL, "u:r:surfaceflinger:s0", "u:r:hal_graphics_composer_default:s0",
 "u:r:mtk_hal_mms:s0", "u:r:system_server:s0", "u:r:surfaceflinger:s0:c1", NULL
};
#define current_cred() (&caller)
#define current_euid() caller.uid
#define KUIDT_INIT(x) (x)
#define uid_eq(a,b) ((a)==(b))
struct lsm_context { const char *context; };
static int contexts_held;
static void security_cred_getsecid(const struct cred *c,u32 *sid){*sid=c->sid;}
static int security_secid_to_secctx(u32 sid,struct lsm_context *ctx){
 if(sid>=ARRAY_SIZE(contexts))return -EINVAL;
 ctx->context=contexts[sid];contexts_held++;return ctx->context ? (int)strlen(ctx->context) + 1 : 0;
}
static void security_release_secctx(struct lsm_context *ctx){
 assert(contexts_held>0);contexts_held--;ctx->context=NULL;
}
