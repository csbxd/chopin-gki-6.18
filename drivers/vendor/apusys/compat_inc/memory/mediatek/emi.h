#ifndef CHOPIN_EMI_STUB_H
#define CHOPIN_EMI_STUB_H
struct emimpu_region_t { int start, end, rg_num; };
#define EMIMPU_SET_APC(r, d, a) do {} while (0)
#define EMIMPU_NO_PROTECTION 0
#define EMIMPU_FORBIDDEN 1
#define EMIMPU_SEC_RW 2
static inline int mtk_emimpu_init_region(struct emimpu_region_t *r, int n) { return 0; }
static inline int mtk_emimpu_set_addr(struct emimpu_region_t *r, unsigned long long s, unsigned long long e) { return 0; }
static inline int mtk_emimpu_set_apc(struct emimpu_region_t *r, int d, int a) { return 0; }
static inline int mtk_emimpu_set_protection(struct emimpu_region_t *r) { return 0; }
static inline int mtk_emimpu_free_region(struct emimpu_region_t *r) { return 0; }
#endif
