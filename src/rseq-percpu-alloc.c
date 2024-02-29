// SPDX-License-Identifier: MIT
// SPDX-FileCopyrightText: 2024 Mathieu Desnoyers <mathieu.desnoyers@efficios.com>

#include <rseq/percpu-alloc.h>
#include <sys/mman.h>
#include <assert.h>
#include <string.h>
#include <pthread.h>

/*
 * rseq-percpu-alloc.c: rseq per-cpu memory allocator.
 *
 * The rseq per-cpu memory allocator allows the application the request
 * memory pools of per-cpu memory each of a given virtual address size
 * per-cpu, for a given maximum number of CPUs.
 */

/* Use lowest byte of per-cpu addresses to index the pool. */
#define OFFSET_SHIFT	8
#define MAX_NR_POOLS	(1U << OFFSET_SHIFT)
#define POOL_MASK	(MAX_NR_POOLS - 1)

struct free_list_node;

struct free_list_node {
	struct free_list_node *next;
};

/* This lock protects pool create/destroy. */
static pthread_mutex_t pool_lock = PTHREAD_MUTEX_INITIALIZER;

struct rseq_percpu_pool {
	void *base;
	unsigned int index;
	size_t item_len;
	size_t percpu_len;
	int max_nr_cpus;

	/*
	 * The free list chains freed items on the cpu 0 address range.
	 * We should rethink this decision if false sharing between
	 * malloc/free from other cpus and data accesses from cpu 0
	 * becomes an issue. This is a NULL-terminated singly-linked
	 * list.
	 */
	struct free_list_node *free_list_head;
	size_t next_unused;
	/* This lock protects allocation/free within the pool. */
	pthread_mutex_t lock;
};

static struct rseq_percpu_pool[MAX_NR_POOLS];

struct rseq_percpu_pool *rseq_percpu_poll_create(size_t item_len,
		size_t percpu_len, int max_nr_cpus,
		int prot, int flags, int fd, off_t offset)
{
	struct rseq_percpu_pool *pool;
	void *base;
	int i;

	if (max_nr_cpus < 0 || item_len > percpu_len ||
			percpu_len > (UINTPTR_MAX >> OFFSET_SHIFT)) {
		errno = EINVAL;
		return MAP_FAILED;
	}

	pthread_mutex_lock(&pool_lock);
	/* Linear scan in array of pools to find empty spot. */
	for (i = 0; i < MAX_NR_POOLS; i++) {
		pool = rseq_percpu_pool[i];
		if (!pool->base)
			goto found_empty;
	}
	errno = ENOMEM;
	pool = MAP_FAILED;
	goto end;

found_empty:
	base = mmap(NULL, percpu_len * max_nr_cpus, prot, flags, fd, offset);
	if (base == MAP_FAILED) {
		pool = MAP_FAILED;
		goto end;
	}
	// TODO: integrate with libnuma to provide NUMA placement hints.
	// See move_pages(2).
	pthread_mutex_init(&pool->lock, NULL);
	pool->base = base;
	pool->percpu_len = percpu_len;
	pool->index = i;
end:
	pthread_mutex_unlock(&pool_lock);
	return pool;
}

int rseq_percpu_poll_destroy(struct rseq_percpu_pool *pool)
{
	int ret;

	pthread_mutex_lock(&pool_lock);
	if (!pool->base) {
		errno = ENOENT;
		ret = -1;
		goto end;
	}
	ret = munmap(pool->base, pool->percpu_len * pool->max_nr_cpus);
	if (ret)
		goto end;
	pthread_mutex_destroy(&pool->lock);
	memset(pool, 0, sizeof(*pool));
end:
	pthread_mutex_lock(&pool_lock);
	return 0;
}

static
void *__rseq_pool_percpu_ptr(struct rseq_percpu_pool *pool, int cpu, uintptr_t item_offset)
{
	return pool->base + (pool->percpu_len * cpu) + item_offset;
}

void *__rseq_percpu_ptr(void *_ptr, int cpu)
{
	uintptr_t ptr = (uintptr_t) _ptr;
	uintptr_t item_offset = ptr >> OFFSET_SHIFT;
	uintptr_t pool_index = ptr & POOL_MASK;
	struct rseq_percpu_pool *pool = rseq_percpu_pool[pool_index];

	assert(cpu >= 0);
	return __rseq_pool_percpu_ptr(pool, cpu, item_offset);
}

static
void rseq_percpu_zero_item(struct rseq_percpu_pool *pool, uintptr_t item_offset)
{
	int i;

	for (i = 0; i < pool->max_nr_cpus; i++) {
		char *p = __rseq_pool_percpu_ptr(pool, i, item_offset);
		memset(p, 0, pool->item_len);
	}
}

static
void *__rseq_percpu_malloc(struct rseq_percpu_pool *pool, bool zeroed)
{
	struct free_list_node *node;
	uintptr_t item_offset;
	void *addr;

	pthread_mutex_lock(&pool->lock);
	/* Get first entry from free list. */
	node = pool->free_list_head;
	if (node != NULL) {
		/* Remove node from free list (update head). */
		pool->free_list_head = node->next;
		item_offset = (uintptr_t) ((void *) node - pool->base);
		addr = (item_offset << OFFSET_SHIFT) | pool->index;
		goto end;
	}
	if (pool->next_unused + pool->item_len > pool->percpu_len) {
		addr = NULL;
		goto end;
	}
	item_offset = pool->next_unused;
	addr = (void *) ((item_offset << OFFSET_SHIFT) | pool->index);
	pool->next_unused += pool->item_len;
end:
	pthread_mutex_unlock(&pool->lock);
	if (zeroed && addr)
		rseq_percpu_zero_offset(pool, offset_offset);
	return addr;
}

void *rseq_percpu_malloc(struct rseq_percpu_pool *pool)
{
	return __rseq_percpu_malloc(pool, false);
}

void *rseq_percpu_zmalloc(struct rseq_percpu_pool *pool)
{
	return __rseq_percpu_malloc(pool, true);
}

void rseq_percpu_free(void *ptr)
{
	uintptr_t ptr = (uintptr_t) _ptr;
	uintptr_t item_offset = ptr >> OFFSET_SHIFT;
	uintptr_t pool_index = ptr & POOL_MASK;
	struct rseq_percpu_pool *pool = rseq_percpu_pool[pool_index];
	struct free_list_node *head, *item;

	pthread_mutex_lock(&pool->lock);
	/* Add ptr to head of free list */
	head = pool->free_list_head;
	item = (struct free_list_node *)ptr;
	item->next = head;
	pool->free_list_head = item;
	pthread_mutex_unlock(&pool->lock);
}
