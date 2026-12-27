// SPDX-License-Identifier: GPL-2.0-only
/*
 * m2392_sched_opt.c - Direct kernel-integrated WALT scheduling optimizations
 * for Meizu 20 INFINITY (SM8550 / kalama):
 *   1. Event-driven critical thread affinity + WALT low_latency / pipeline
 *      via trace_task_rename (zero userspace polling)
 *   2. Inherited single-CPU (CPU 7) child thread rescue via wake_up_new_task
 *   3. App cold-launch boost on usap64/zygote64 -> package rename
 *   4. Coordinated touch ed_boost with native WALT input-boost
 */

#define pr_fmt(fmt) "m2392_sched_opt: " fmt

#include <linux/atomic.h>
#include <linux/cpumask.h>
#include <linux/jiffies.h>
#include <linux/kernel.h>
#include <linux/moduleparam.h>
#include <linux/sched.h>
#include <linux/sched/task.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <linux/sysfs.h>
#include <linux/workqueue.h>
#include <trace/events/task.h>

#include "walt.h"

#define M2392_MASK_SILVER	0x07UL	/* CPU 0-2 */
#define M2392_MASK_GOLD		0x78UL	/* CPU 3-6 */
#define M2392_MASK_PRIME	0x80UL	/* CPU 7 */
#define M2392_MASK_GOLD_PRIME	0xf8UL	/* CPU 3-7 */
#define M2392_MASK_NO_PRIME	0x7fUL	/* CPU 0-6 */

#define M2392_MAX_PENDING_WORKS	64

static unsigned int m2392_opt_enable = 1;
module_param(m2392_opt_enable, uint, 0644);

static unsigned int m2392_opt_touch_gold_freq = 1171200;
module_param(m2392_opt_touch_gold_freq, uint, 0644);

static unsigned int m2392_opt_touch_ed_boost = 25;
module_param(m2392_opt_touch_ed_boost, uint, 0644);

static unsigned int m2392_opt_touch_ed_ms = 140;
module_param(m2392_opt_touch_ed_ms, uint, 0644);

static unsigned int m2392_opt_launch_ed_boost = 35;
module_param(m2392_opt_launch_ed_boost, uint, 0644);

static unsigned int m2392_opt_launch_ms = 650;
module_param(m2392_opt_launch_ms, uint, 0644);

static atomic64_t stat_rules_applied = ATOMIC64_INIT(0);
static atomic64_t stat_pipeline_added = ATOMIC64_INIT(0);
static atomic64_t stat_cpu7_rescued = ATOMIC64_INIT(0);
static atomic64_t stat_touch_boosts = ATOMIC64_INIT(0);
static atomic64_t stat_launch_boosts = ATOMIC64_INIT(0);

static int m2392_opt_stats_get(char *buf, const struct kernel_param *kp)
{
	return sysfs_emit(buf,
		"rules_applied=%lld pipeline_added=%lld cpu7_rescued=%lld touch_boosts=%lld launch_boosts=%lld\n",
		atomic64_read(&stat_rules_applied),
		atomic64_read(&stat_pipeline_added),
		atomic64_read(&stat_cpu7_rescued),
		atomic64_read(&stat_touch_boosts),
		atomic64_read(&stat_launch_boosts));
}

static const struct kernel_param_ops m2392_opt_stats_ops = {
	.get = m2392_opt_stats_get,
};
module_param_cb(m2392_opt_stats, &m2392_opt_stats_ops, NULL, 0444);

struct m2392_thread_rule {
	const char *leader_prefix; /* NULL matches any user process */
	const char *comm_prefix;
	unsigned long cpu_bits;
	bool pipeline;
	bool low_latency;
};

static const struct m2392_thread_rule m2392_rules[] = {
	/* System compositor & UI critical threads */
	{ "surfaceflinger", "surfaceflinger", M2392_MASK_GOLD_PRIME, true,  true  },
	{ "surfaceflinger", "RenderEngine",   M2392_MASK_GOLD_PRIME, false, true  },
	{ "system_server",  "android.ui",     M2392_MASK_GOLD_PRIME, false, true  },
	{ "system_server",  "android.anim",   M2392_MASK_GOLD_PRIME, false, true  },
	{ "system_server",  "android.display",M2392_MASK_GOLD_PRIME, false, true  },
	{ "com.miui.home",  "com.miui.home",  M2392_MASK_GOLD_PRIME, false, true  },
	{ "com.miui.home",  "RenderThread",   M2392_MASK_GOLD_PRIME, false, true  },
	{ "ndroid.systemui","ndroid.systemui",M2392_MASK_GOLD_PRIME, false, true  },
	{ "ndroid.systemui","RenderThread",   M2392_MASK_GOLD_PRIME, false, true  },

	/* Game engine hot pipeline threads (Unity / UE4 / UE5) */
	{ NULL, "UnityMain",       M2392_MASK_PRIME,      true,  true  },
	{ NULL, "UnityGfxDevice",  M2392_MASK_GOLD,       true,  true  },
	{ NULL, "UnityChoreograp", M2392_MASK_GOLD,       false, true  },
	{ NULL, "GameThread",      M2392_MASK_GOLD_PRIME, true,  true  },
	{ NULL, "RHIThread",       M2392_MASK_GOLD,       true,  true  },
	{ NULL, "RenderThread",    M2392_MASK_GOLD_PRIME, false, true  },
	{ NULL, "TaskGraphHP",     M2392_MASK_GOLD,       false, true  },
	{ NULL, "TaskGraphNP",     M2392_MASK_GOLD,       false, true  },
	{ NULL, "TaskGraphThread", M2392_MASK_GOLD,       false, true  },

	/* Background / pool / audio / telemetry offloading (keep off Prime 7) */
	{ NULL, "TaskGraphBP",     M2392_MASK_SILVER,     false, false },
	{ NULL, "Backgro-Pool",    M2392_MASK_SILVER,     false, false },
	{ NULL, "IOPool",          M2392_MASK_SILVER,     false, false },
	{ NULL, "Pool -",          M2392_MASK_NO_PRIME,   false, false },
	{ NULL, "FObjectPool",     M2392_MASK_NO_PRIME,   false, false },
	{ NULL, "AK::",            M2392_MASK_NO_PRIME,   false, false },
	{ NULL, "AudioThread",     M2392_MASK_NO_PRIME,   false, false },
	{ NULL, "AudioTrack",      M2392_MASK_NO_PRIME,   false, false },
	{ NULL, "FMOD",            M2392_MASK_NO_PRIME,   false, false },
	{ NULL, "LogMasterThread", M2392_MASK_SILVER,     false, false },
	{ NULL, "CpLoggerThread",  M2392_MASK_SILVER,     false, false },
	{ NULL, "TDM-report",      M2392_MASK_SILVER,     false, false },
};

struct m2392_task_work {
	struct work_struct work;
	struct task_struct *task;
	unsigned long cpu_bits;
	bool pipeline;
	bool low_latency;
	bool is_rescue;
};

static struct workqueue_struct *m2392_opt_wq;
static atomic_t m2392_pending_works = ATOMIC_INIT(0);
#define M2392_PRIME_PID_SLOTS	4
static atomic_t m2392_prime_pids[M2392_PRIME_PID_SLOTS];
static atomic_t m2392_prime_pid_idx = ATOMIC_INIT(0);

static void m2392_record_prime_pid(pid_t pid)
{
	int idx = atomic_inc_return(&m2392_prime_pid_idx) & (M2392_PRIME_PID_SLOTS - 1);

	atomic_set(&m2392_prime_pids[idx], pid);
}

static bool m2392_is_prime_pid(pid_t pid)
{
	int i;

	for (i = 0; i < M2392_PRIME_PID_SLOTS; i++) {
		if (atomic_read(&m2392_prime_pids[i]) == pid)
			return true;
	}
	return false;
}

static DEFINE_SPINLOCK(m2392_boost_lock);
static bool m2392_touch_ed_active;
static bool m2392_launch_active;
static unsigned int m2392_saved_base_ed_boost = 10;
static unsigned int m2392_applied_ed_boost = 10;

static struct delayed_work m2392_touch_ed_rem_work;
static struct work_struct m2392_launch_start_work;
static struct delayed_work m2392_launch_rem_work;

static bool prefix_match(const char *str, const char *prefix)
{
	return !strncmp(str, prefix, strlen(prefix));
}

static const struct m2392_thread_rule *match_rule(const char *leader,
						  const char *comm)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(m2392_rules); i++) {
		const struct m2392_thread_rule *r = &m2392_rules[i];

		if (r->leader_prefix && !prefix_match(leader, r->leader_prefix))
			continue;
		if (prefix_match(comm, r->comm_prefix))
			return r;
	}
	return NULL;
}

static void m2392_recompute_ed_boost_locked(void)
{
	unsigned int target;

	if (m2392_launch_active) {
		target = READ_ONCE(m2392_opt_launch_ed_boost);
	} else if (m2392_touch_ed_active) {
		target = READ_ONCE(m2392_opt_touch_ed_boost);
	} else {
		/*
		 * m2392: if something else (Scene, manual sysctl) changed
		 * ed_boost while a boost was active, adopt its value instead
		 * of clobbering it with the stale pre-boost baseline.
		 */
		if (READ_ONCE(sysctl_ed_boost_pct) != m2392_applied_ed_boost)
			m2392_saved_base_ed_boost =
				READ_ONCE(sysctl_ed_boost_pct);
		target = m2392_saved_base_ed_boost;
	}

	WRITE_ONCE(sysctl_ed_boost_pct, target);
	m2392_applied_ed_boost = target;
}

unsigned int m2392_sched_opt_touch_gold_freq(void)
{
	if (!READ_ONCE(m2392_opt_enable))
		return 0;
	return READ_ONCE(m2392_opt_touch_gold_freq);
}

static void m2392_touch_ed_rem_fn(struct work_struct *work)
{
	unsigned long flags;

	spin_lock_irqsave(&m2392_boost_lock, flags);
	m2392_touch_ed_active = false;
	m2392_recompute_ed_boost_locked();
	spin_unlock_irqrestore(&m2392_boost_lock, flags);
}

void m2392_sched_opt_on_touch(void)
{
	unsigned long flags;
	unsigned int ms;

	if (!READ_ONCE(m2392_opt_enable) || unlikely(walt_disabled) || !m2392_opt_wq)
		return;

	ms = READ_ONCE(m2392_opt_touch_ed_ms);
	if (!ms)
		return;

	spin_lock_irqsave(&m2392_boost_lock, flags);
	if (!m2392_touch_ed_active && !m2392_launch_active)
		m2392_saved_base_ed_boost = READ_ONCE(sysctl_ed_boost_pct);
	m2392_touch_ed_active = true;
	m2392_recompute_ed_boost_locked();
	spin_unlock_irqrestore(&m2392_boost_lock, flags);

	mod_delayed_work(m2392_opt_wq, &m2392_touch_ed_rem_work,
			 msecs_to_jiffies(ms));
	atomic64_inc(&stat_touch_boosts);
}

static void m2392_launch_start_fn(struct work_struct *work)
{
	unsigned long flags;
	unsigned int ms;

	if (!READ_ONCE(m2392_opt_enable) || unlikely(walt_disabled))
		return;

	ms = READ_ONCE(m2392_opt_launch_ms);
	if (!ms)
		return;

	cancel_delayed_work_sync(&m2392_launch_rem_work);
	walt_m2392_apply_launch_margins(true);

	spin_lock_irqsave(&m2392_boost_lock, flags);
	if (!m2392_touch_ed_active && !m2392_launch_active)
		m2392_saved_base_ed_boost = READ_ONCE(sysctl_ed_boost_pct);
	m2392_launch_active = true;
	m2392_recompute_ed_boost_locked();
	spin_unlock_irqrestore(&m2392_boost_lock, flags);

	mod_delayed_work(m2392_opt_wq, &m2392_launch_rem_work,
			 msecs_to_jiffies(ms));
	atomic64_inc(&stat_launch_boosts);
}

static void m2392_launch_rem_fn(struct work_struct *work)
{
	unsigned long flags;

	walt_m2392_apply_launch_margins(false);

	spin_lock_irqsave(&m2392_boost_lock, flags);
	m2392_launch_active = false;
	m2392_recompute_ed_boost_locked();
	spin_unlock_irqrestore(&m2392_boost_lock, flags);
}

static void m2392_task_work_fn(struct work_struct *work)
{
	struct m2392_task_work *tw = container_of(work, struct m2392_task_work, work);
	struct task_struct *p = tw->task;
	struct walt_task_struct *wts;
	struct cpumask target_mask, final_mask, gold_prime_mask;
	unsigned long gp_bits = M2392_MASK_GOLD_PRIME;

	if (unlikely(walt_disabled) || !READ_ONCE(m2392_opt_enable) ||
	    (p->flags & PF_EXITING))
		goto out;

	cpumask_clear(&target_mask);
	bitmap_copy(cpumask_bits(&target_mask), &tw->cpu_bits,
		    min_t(unsigned int, nr_cpu_ids, BITS_PER_LONG));
	cpumask_clear(&gold_prime_mask);
	bitmap_copy(cpumask_bits(&gold_prime_mask), &gp_bits,
		    min_t(unsigned int, nr_cpu_ids, BITS_PER_LONG));

	if (tw->is_rescue) {
		/*
		 * Only rescue if still pinned solely to Prime CPU 7 and not
		 * explicitly assigned Prime affinity on rename (e.g. UnityMain).
		 */
		if (cpumask_weight(p->cpus_ptr) == 1 &&
		    cpumask_test_cpu(7, p->cpus_ptr) &&
		    !m2392_is_prime_pid(p->pid)) {
			cpumask_and(&final_mask, &target_mask, cpu_online_mask);
			if (!cpumask_empty(&final_mask) &&
			    set_cpus_allowed_ptr(p, &final_mask) == 0)
				atomic64_inc(&stat_cpu7_rescued);
		}
		goto out;
	}

	/*
	 * Respect background/system-background cpuset (0-2): do not force a
	 * task already restricted strictly to Silver cores onto Gold/Prime.
	 */
	if (cpumask_intersects(&target_mask, &gold_prime_mask) &&
	    !cpumask_intersects(p->cpus_ptr, &gold_prime_mask))
		goto out;

	cpumask_and(&final_mask, &target_mask, cpu_online_mask);
	if (!cpumask_empty(&final_mask)) {
		if (set_cpus_allowed_ptr(p, &final_mask) == 0)
			atomic64_inc(&stat_rules_applied);
	}

	wts = (struct walt_task_struct *)android_task_vendor_data(p);
	if (tw->low_latency)
		wts->low_latency |= WALT_LOW_LATENCY_PROCFS_BIT;

	if (tw->pipeline) {
		struct rq_flags rf;
		struct rq *rq = task_rq_lock(p, &rf);

		if (READ_ONCE(p->__state) != TASK_DEAD &&
		    !(p->flags & PF_EXITING)) {
			if (add_pipeline(wts) == 0) {
				wts->low_latency |= WALT_LOW_LATENCY_PIPELINE_BIT;
				atomic64_inc(&stat_pipeline_added);
			}
		}
		task_rq_unlock(rq, p, &rf);
	}

out:
	put_task_struct(p);
	kfree(tw);
	atomic_dec(&m2392_pending_works);
}

static void m2392_queue_task_work(struct task_struct *p, unsigned long cpu_bits,
				  bool pipeline, bool low_latency, bool is_rescue)
{
	struct m2392_task_work *tw;

	if (!m2392_opt_wq)
		return;
	if (atomic_inc_return(&m2392_pending_works) > M2392_MAX_PENDING_WORKS) {
		atomic_dec(&m2392_pending_works);
		return;
	}

	tw = kmalloc(sizeof(*tw), GFP_ATOMIC);
	if (!tw) {
		atomic_dec(&m2392_pending_works);
		return;
	}

	get_task_struct(p);
	INIT_WORK(&tw->work, m2392_task_work_fn);
	tw->task = p;
	tw->cpu_bits = cpu_bits;
	tw->pipeline = pipeline;
	tw->low_latency = low_latency;
	tw->is_rescue = is_rescue;

	if (!queue_work(m2392_opt_wq, &tw->work)) {
		put_task_struct(p);
		kfree(tw);
		atomic_dec(&m2392_pending_works);
	}
}

static bool is_zygote_old_comm(const char *old_comm)
{
	return !strcmp(old_comm, "usap64") ||
	       !strcmp(old_comm, "usap32") ||
	       !strcmp(old_comm, "zygote64") ||
	       !strcmp(old_comm, "zygote") ||
	       !strcmp(old_comm, "main");
}

static void m2392_on_task_rename(void *unused, struct task_struct *p,
				 const char *new_comm)
{
	const struct m2392_thread_rule *rule;
	const char *leader;

	if (!READ_ONCE(m2392_opt_enable) || unlikely(walt_disabled))
		return;
	if (unlikely(p->flags & PF_KTHREAD) || !new_comm || !new_comm[0])
		return;

	/*
	 * App cold-launch detection: in __set_task_comm(), trace_task_rename()
	 * runs before p->comm is overwritten, so p->comm still holds the old
	 * usap64/zygote64/main name while new_comm is the specialized app name.
	 */
	if (p->pid == p->tgid &&
	    is_zygote_old_comm(p->comm) &&
	    strchr(new_comm, '.') != NULL &&
	    !prefix_match(new_comm, "webview_zygote")) {
		if (m2392_opt_wq)
			queue_work(m2392_opt_wq, &m2392_launch_start_work);
	}

	leader = (p == p->group_leader) ? new_comm : p->group_leader->comm;
	rule = match_rule(leader, new_comm);
	if (!rule)
		return;

	if (rule->cpu_bits == M2392_MASK_PRIME)
		m2392_record_prime_pid(p->pid);

	if (rule->low_latency) {
		struct walt_task_struct *wts =
			(struct walt_task_struct *)android_task_vendor_data(p);

		wts->low_latency |= WALT_LOW_LATENCY_PROCFS_BIT;
	}

	m2392_queue_task_work(p, rule->cpu_bits, rule->pipeline,
			      rule->low_latency, false);
}

void m2392_sched_opt_on_new_task(struct task_struct *p)
{
	if (!READ_ONCE(m2392_opt_enable) || unlikely(walt_disabled))
		return;
	if (unlikely(p->flags & PF_KTHREAD))
		return;

	/* Fast path: only intervene if child inherited single-CPU Prime 7 pin */
	if (likely(cpumask_weight(p->cpus_ptr) != 1 ||
		   !cpumask_test_cpu(7, p->cpus_ptr)))
		return;

	m2392_queue_task_work(p, M2392_MASK_NO_PRIME, false, false, true);
}

int m2392_sched_opt_init(void)
{
	int ret;

	m2392_opt_wq = alloc_workqueue("m2392_sched_opt",
				       WQ_HIGHPRI | WQ_UNBOUND, 0);
	if (!m2392_opt_wq) {
		pr_err("failed to allocate workqueue\n");
		return -ENOMEM;
	}

	INIT_DELAYED_WORK(&m2392_touch_ed_rem_work, m2392_touch_ed_rem_fn);
	INIT_WORK(&m2392_launch_start_work, m2392_launch_start_fn);
	INIT_DELAYED_WORK(&m2392_launch_rem_work, m2392_launch_rem_fn);

	ret = register_trace_task_rename(m2392_on_task_rename, NULL);
	if (ret) {
		pr_err("register_trace_task_rename failed: %d\n", ret);
		destroy_workqueue(m2392_opt_wq);
		m2392_opt_wq = NULL;
		return ret;
	}

	pr_info("initialized (rules=%zu, touch_gold=%u, touch_ed=%u/%ums, launch_ed=%u/%ums)\n",
		ARRAY_SIZE(m2392_rules), m2392_opt_touch_gold_freq,
		m2392_opt_touch_ed_boost, m2392_opt_touch_ed_ms,
		m2392_opt_launch_ed_boost, m2392_opt_launch_ms);
	return 0;
}
