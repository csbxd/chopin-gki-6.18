/* SPDX-License-Identifier: GPL-2.0-only */
/* Non-secure video jobs. The camera path retains its sensor-specific
 * ordering. The GCE-M client never accepts user command packets.
 */
#ifndef CHOPIN_CAM_ASYNC_H
#define CHOPIN_CAM_ASYNC_H

struct mdp_async_job {
	struct work_struct work;
	struct mdp_discovery *m;
	struct cam_heap *maps;
	struct cmdq_pkt *pkt;
	u32 count, events;
	int result;
	bool claimed;
};

/* ops is the kernel snapshot, already resolved through DMA-BUFs and
 * mdp_validate_job(). The engine table and token map belong to K10A.
 */
static int mdp_build_packet(struct mdp_async_job *job, const struct mdp_op *ops)
{
	struct preview_link *l = job->m->r->link;
	const struct chopin_mdp_gce_ops *q = l->queue;
	u32 cleared[2] = {};
	u32 i;
	int rc;

	for (i = 0; i < job->count; i++) {
		u32 id = ops[i].offset;

		if (ops[i].op < 3 || ops[i].op > 5)
			continue;
		if (id > 61 || !mdp_event_allowed(id))
			return -EINVAL;
		if (cleared[id >> 5] & BIT(id & 31))
			continue;
		rc = q->clear(job->pkt, chopin_gce_data.event[id]);
		if (rc)
			return rc;
		cleared[id >> 5] |= BIT(id & 31);
	}
	for (i = 0; i < job->count; ++i) {
		const struct mdp_op *op = ops + i;
		u32 addr, id = op->offset;
		u16 ev;

		switch (op->op) {
		case 0:
		case 2:
			if (op->engine > 31 || !l->unit[op->engine] ||
			    !l->bases[op->engine] || id >= 0x1000 || (id & 3))
				return -EINVAL;
			addr = l->bases[op->engine] + id;
			if (!op->op)
				rc = q->write(job->pkt, addr, op->value, op->mask);
			else
				rc = q->poll(job->pkt, addr, op->value, op->mask);
			break;
		case 3:
		case 4:
		case 5:
			ev = chopin_gce_data.event[id];
			if (op->op == 5)
				rc = q->clear(job->pkt, ev);
			else {
				rc = op->op == 3 ? q->wait(job->pkt, ev) :
						   q->wait_no_clear(job->pkt, ev);
				if (mdp_event_is_eof(id))
					job->events++;
			}
			break;
		case 14:
			continue;
		default:
			return -EOPNOTSUPP;
		}
		if (rc)
			return rc;
	}
	return job->events ? 0 : -EINVAL;
}

static void mdp_async_work(struct work_struct *work)
{
	struct mdp_async_job *job = container_of(work, struct mdp_async_job, work);
	struct mdp_discovery *m = job->m;
	struct receiver *r = m->r;
	struct preview_link *l = r->link;
	struct mutex *(*get_lock)(void), *transition;
	u32 busy;
	int rc = -EHOSTDOWN;

	guard(mutex)(&r->cam->lock);
	if (!r->live || !r->armed || !r->execute || r->cam->fault ||
	    m->aborted || l->on || r->held || r->cam->pm_suspended_live)
		goto done;
	get_lock = symbol_get(chopin_codec_transition_mutex);
	if (!get_lock)
		goto done;
	transition = get_lock();
	mutex_lock(transition);
	rc = preview_open(l);
	if (rc)
		goto unlock;

	/* The paired mailbox implements flush via async submit and an IRQ
	 * completion. Keep its clock reference across the final idle check:
	 * completion can fire just before the ISR disables the thread.
	 */
	m->started++;
	m->phase = 4;
	rc = l->queue->flush(job->pkt);
	if (readl_poll_timeout(l->gce + 0x104 + 12 * 0x80, busy,
			       !(busy & 1), 5, 10000) || preview_state(l)) {
		/* No owner may release DMA or the packet while GCE is live. */
		m->stalled_codec = job->maps;
		m->stalled_job = job;
		m->aborted++;
		r->cam->fault = true;
		rc = -EIO;
		goto unlock;
	}
	if (rc) {
		/* Do not admit a second job after a transport failure. */
		m->aborted++;
	} else {
		m->executed = job->count;
		m->presented += job->events;
		m->phase = 7;
	}
	if (preview_close(l))
		rc = -EIO;
unlock:
	mutex_unlock(transition);
	symbol_put(chopin_codec_transition_mutex);
done:
	job->result = rc;
	m->status = rc;
	m->async_done++;
	if (rc) {
		m->async_failed++;
		dev_err_ratelimited(r->cam->dev, "GCE-M job failed rc=%d phase=%u count=%u\n",
				    rc, m->phase, job->count);
	}
}

static int mdp_async_submit(struct mdp_file *f, struct mdp_submit __user *u,
			    const struct mdp_op *ops, u32 count, unsigned int slot)
{
	struct mdp_discovery *m = f->m;
	struct preview_link *l = m->r->link;
	struct mdp_async_job *job;
	u64 id;
	int rc;

	lockdep_assert_held(&m->r->cam->lock);
	if (m->r->cam->suspend_preparing)
		return -EAGAIN;
	if (m->async_live >= 32)
		return -EAGAIN;
	job = kzalloc(sizeof(*job), GFP_KERNEL);
	if (!job)
		return -ENOMEM;
	INIT_WORK(&job->work, mdp_async_work);
	job->m = m;
	job->count = count;
	job->pkt = l->queue->alloc(l->client);
	if (IS_ERR_OR_NULL(job->pkt)) {
		rc = job->pkt ? PTR_ERR(job->pkt) : -ENOMEM;
		goto free;
	}
	rc = mdp_build_packet(job, ops);
	if (rc)
		goto destroy;
	id = ++m->sequence;
	if (!id)
		id = ++m->sequence;
	if (put_user(id, &u->job)) {
		rc = -EFAULT;
		goto destroy;
	}
	/* Publishing the ID, transfer of the mappings and queue insertion
	 * are serialized with WAIT. Each job owns a fresh work item.
	 */
	job->maps = f->codec_job;
	f->codec_job = NULL;
	f->pending[slot] = job;
	f->completed[slot] = id;
	m->async_queued++;
	m->async_live++;
	m->async_peak = max(m->async_peak, m->async_live);
	m->bad_step = 0;
	queue_work(l->worker, &job->work);
	return 0;
destroy:
	l->queue->free(job->pkt);
free:
	kfree(job);
	return rc;
}

static int mdp_async_wait(struct mdp_file *f, unsigned int i)
{
	struct mdp_async_job *job = f->pending[i];
	struct mdp_discovery *m = f->m;
	struct mutex *lock = &m->r->cam->lock;
	int rc;

	lockdep_assert_held(lock);
	if (job->claimed)
		return -EBUSY;
	job->claimed = true;
	/* The worker owns cam->lock while the engines run. Neither WAIT nor
	 * release may hold it while waiting for the work item to retire.
	 */
	mutex_unlock(lock);
	flush_work(&job->work);
	mutex_lock(lock);
	rc = job->result;
	f->pending[i] = NULL;
	if (rc)
		f->completed[i] = 0;
	m->async_live--;
	/* If the engine failed to quiesce, the discovery object now owns
	 * the packet and mappings. Do not recycle them on WAIT or close.
	 */
	if (job == m->stalled_job)
		return rc;
	if (job->pkt)
		m->r->link->queue->free(job->pkt);
	if (job->maps) {
		cam_heap_unmap(job->maps);
		kfree(job->maps->map_list);
		kfree(job->maps);
	}
	kfree(job);
	return rc;
}

/* Last file reference: there can no longer be a concurrent ioctl. */
static void mdp_async_drain(struct mdp_file *f)
{
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(f->pending); i++)
		if (f->pending[i])
			mdp_async_wait(f, i);
}
#endif
