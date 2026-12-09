/* SPDX-License-Identifier: GPL-2.0 */
#undef TRACE_SYSTEM
#define TRACE_SYSTEM ashmem

#define TRACE_INCLUDE_PATH ../../drivers/staging/android/trace
#define TRACE_INCLUDE_FILE ashmem

#if !defined(_TRACE_ASHMEM_H) || defined(TRACE_HEADER_MULTI_READ)
#define _TRACE_ASHMEM_H

#include <linux/tracepoint.h>

TRACE_EVENT(ashmem_set_name,
	TP_PROTO(char *name, int tgid),
	TP_ARGS(name, tgid),
	TP_STRUCT__entry(
		__array(char, name, 64)
		__field(int, tgid)
	),
	TP_fast_assign(
		strscpy(__entry->name, name, 64);
		__entry->tgid = tgid;
	),
	TP_printk("name=%s,tgid=%d", __entry->name, __entry->tgid)
);

#endif /* _TRACE_ASHMEM_H */

#include <trace/define_trace.h>
