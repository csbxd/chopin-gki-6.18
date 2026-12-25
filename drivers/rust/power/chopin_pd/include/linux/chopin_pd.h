/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _LINUX_CHOPIN_PD_H
#define _LINUX_CHOPIN_PD_H
#include <linux/types.h>

struct i2c_client;
struct chopin_tcpm_pd_info {
	bool attached;
	bool pd_ready;
	bool is_sink;
	bool uvdm_connected;
	u8 nr_source_caps;
	u32 source_caps[7];
	u16 partner_vid;
	u16 partner_pid;
	u32 session_seq;
};

/* One PMU. All calls except session() may sleep. Keep the callback and
 * client live through unregister/shutdown. set_vbus returns 0 or -errno;
 * it can read session/info but must not initiate PD transactions.
 */
int chopin_pd_register(struct i2c_client *pmu,
		       int (*set_vbus)(bool source, bool sink));
void chopin_pd_unregister(void);
void chopin_pd_shutdown(void);
u32 chopin_tcpm_session(void);
int chopin_tcpm_get_info(struct chopin_tcpm_pd_info *info);
int chopin_tcpm_get_source_cap_ext(u16 *vid, u16 *pid);
/* cnt excludes hdr. *resp_cnt is capacity on entry, words incl. hdr on exit. */
int chopin_tcpm_send_uvdm(u32 hdr, const u32 *data, int cnt, u32 *resp,
			   int *resp_cnt, u32 seq);
void chopin_tcpm_revoke_pps(u32 seq);
int chopin_tcpm_request_source_caps(u32 seq, bool mi_adapter);
#endif
