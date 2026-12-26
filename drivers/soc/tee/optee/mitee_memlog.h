/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef CHOPIN_MITEE_MEMLOG_H
#define CHOPIN_MITEE_MEMLOG_H

struct optee;

int mitee_memlog_probe(struct optee *optee);
void mitee_memlog_returned(struct optee *optee);
void mitee_memlog_remove(struct optee *optee);

#endif
