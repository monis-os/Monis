#ifndef _LINUXKPI_TRACEPOINT_H
#define _LINUXKPI_TRACEPOINT_H
#define TP_PROTO(args...) args
#define TP_ARGS(args...) args
#define TP_STRUCT__entry(args...) args
#define TP_fast_assign(args...)
#define TP_printk(fmt, args...)
#define TRACE_EVENT(name, proto, args, struct, assign, print)
#define DECLARE_EVENT_CLASS(name, proto, args, struct, assign, print)
#define DEFINE_EVENT(template, name, proto, args)
#endif
