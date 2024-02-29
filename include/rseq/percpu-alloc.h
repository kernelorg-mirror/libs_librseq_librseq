/* SPDX-License-Identifier: MIT */
/* SPDX-FileCopyrightText: 2024 Mathieu Desnoyers <mathieu.desnoyers@efficios.com> */

#ifndef _RSEQ_PERCPU_ALLOC_H
#define _RSEQ_PERCPU_ALLOC_H

#include <stddef.h>

/*
 * rseq/percpu-alloc.h
 */

struct rseq_percpu_pool;

struct rseq_percpu_pool *rseq_percpu_poll_create(size_t item_len,
		size_t percpu_len, int max_nr_cpus,
		int prot, int flags, int fd, off_t offset);
int rseq_percpu_poll_destroy(struct rseq_percpu_pool *pool);

void *rseq_percpu_malloc(struct rseq_percpu_pool *pool);
void *rseq_percpu_zmalloc(struct rseq_percpu_pool *pool);
void rseq_percpu_free(void *ptr);

void *__rseq_percpu_ptr(void *ptr, int cpu);

#define rseq_percpu_ptr(ptr, cpu)	((__typeof__(ptr)) __rseq_percpu_ptr(ptr, cpu))

#endif /* _RSEQ_PERCPU_ALLOC_H */
