// SPDX-License-Identifier: GPL-2.0-only
/* Simulate the two K10A child nodes and a single DSI host endpoint. */
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>

struct device_node {
	struct device_node *remote;
	unsigned int refs;
};

struct device { struct device_node *of_node; };
struct mipi_dsi_host { struct device *dev; };
struct mipi_dsi_device {
	struct mipi_dsi_host *host;
	struct device dev;
};

static struct device_node *get(struct device_node *n)
{
	if (n)
		n->refs++;
	return n;
}

static void of_node_put(struct device_node *n)
{
	if (n) {
		assert(n->refs);
		n->refs--;
	}
}

static struct device_node *of_graph_get_next_endpoint(struct device_node *host,
						     struct device_node *prev)
{
	assert(!prev);
	return get(host->remote);
}

static struct device_node *of_graph_get_remote_port_parent(struct device_node *ep)
{
	assert(ep && ep->refs);
	return get(ep->remote);
}

#include "../drivers/vendor/drm/panel/chopin_panel.h"

int main(void)
{
	struct device_node ep = {}, node = {}, a = { &ep }, b = { &ep };
	struct device dev = { &node };
	struct mipi_dsi_host host = { &dev };
	struct mipi_dsi_device first = { &host, { &a } }, second = { &host, { &b } };

	assert(!chopin_panel_connected(&first));
	node.remote = &ep;
	assert(!chopin_panel_connected(&second));
	assert(!ep.refs);
	ep.remote = &b;
	assert(!chopin_panel_connected(&first));
	assert(chopin_panel_connected(&second));
	ep.remote = &a;
	assert(chopin_panel_connected(&first));
	assert(!chopin_panel_connected(&second));
	assert(!a.refs && !b.refs && !ep.refs);
	return 0;
}
