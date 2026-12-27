/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef CHOPIN_PANEL_H
#define CHOPIN_PANEL_H

#include <linux/of_graph.h>

/*
 * Both K10A children point back to the same host endpoint. Only the
 * forward link identifies the installed panel. Follow the same endpoint
 * as mtk_dsi_probe() before touching shared GPIOs or taking a rail vote.
 */
static inline bool chopin_panel_connected(struct mipi_dsi_device *dsi)
{
	struct device_node *endpoint, *panel;
	bool connected;

	endpoint = of_graph_get_next_endpoint(dsi->host->dev->of_node, NULL);
	if (!endpoint)
		return false;
	panel = of_graph_get_remote_port_parent(endpoint);
	of_node_put(endpoint);
	connected = panel && panel == dsi->dev.of_node;
	of_node_put(panel);
	return connected;
}

#endif
