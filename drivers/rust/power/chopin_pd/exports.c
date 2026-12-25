// SPDX-License-Identifier: GPL-2.0-only
#include <linux/export.h>
#include <linux/chopin_pd.h>

EXPORT_SYMBOL_GPL(chopin_pd_register);
EXPORT_SYMBOL_GPL(chopin_pd_unregister);
EXPORT_SYMBOL_GPL(chopin_pd_shutdown);
EXPORT_SYMBOL_GPL(chopin_tcpm_session);
EXPORT_SYMBOL_GPL(chopin_tcpm_get_info);
EXPORT_SYMBOL_GPL(chopin_tcpm_get_source_cap_ext);
EXPORT_SYMBOL_GPL(chopin_tcpm_send_uvdm);
EXPORT_SYMBOL_GPL(chopin_tcpm_revoke_pps);
EXPORT_SYMBOL_GPL(chopin_tcpm_request_source_caps);
