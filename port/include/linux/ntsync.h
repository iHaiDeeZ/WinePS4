/* WinePS4: the Linux ntsync driver's interface (include/uapi/linux/ntsync.h), served on the PS4 by
 * port/ps4_ntsync.c in shared memory, not by a kernel driver. Wine's in-process synchronization
 * (dlls/ntdll/unix/sync.c, server/inproc_sync.c) calls it through NTSYNC_IOCTL; its objects are
 * numbers of port/ps4_ntsync.c's table (PS4NS_ID_BASE and up), not file descriptors. */
#ifndef __LINUX_NTSYNC_H
#define __LINUX_NTSYNC_H

#include <stdint.h>

typedef uint32_t __u32;
typedef uint64_t __u64;

struct ntsync_sem_args
{
    __u32 count;
    __u32 max;
};

struct ntsync_mutex_args
{
    __u32 owner;
    __u32 count;
};

struct ntsync_event_args
{
    __u32 manual;
    __u32 signaled;
};

#define NTSYNC_WAIT_REALTIME  0x1

struct ntsync_wait_args
{
    __u64 timeout;
    __u64 objs;
    __u32 count;
    __u32 index;
    __u32 flags;
    __u32 owner;
    __u32 alert;
    __u32 pad;
};

#define NTSYNC_MAX_WAIT_COUNT 64

/* (requests of port/ps4_ntsync.c, not the kernel's ioctl numbers) */
#define NTSYNC_IOC_CREATE_SEM    0x4e80
#define NTSYNC_IOC_SEM_RELEASE   0x4e81
#define NTSYNC_IOC_WAIT_ANY      0x4e82
#define NTSYNC_IOC_WAIT_ALL      0x4e83
#define NTSYNC_IOC_CREATE_MUTEX  0x4e84
#define NTSYNC_IOC_MUTEX_UNLOCK  0x4e85
#define NTSYNC_IOC_MUTEX_KILL    0x4e86
#define NTSYNC_IOC_CREATE_EVENT  0x4e87
#define NTSYNC_IOC_EVENT_SET     0x4e88
#define NTSYNC_IOC_EVENT_RESET   0x4e89
#define NTSYNC_IOC_EVENT_PULSE   0x4e8a
#define NTSYNC_IOC_SEM_READ      0x4e8b
#define NTSYNC_IOC_MUTEX_READ    0x4e8c
#define NTSYNC_IOC_EVENT_READ    0x4e8d

#define PS4NS_ID_BASE  0x40000000

/* port/ps4_ntsync.c */
int ps4ns_ioctl( int fd, unsigned long request, void *arg );
int ps4ns_device_fd( void );            /* wineserver: the table's shared memory (-1: off) */
int ps4ns_attach( int fd );             /* a process: maps the table wineserver sent */
void ps4ns_destroy( int id );           /* wineserver: an object's last reference went */
void ps4ns_thread_gone( unsigned int tid );
int ps4ns_stats( char *buf, int size ); /* wineserver's request profile */

#define NTSYNC_IOCTL( fd, request, arg ) ps4ns_ioctl( fd, request, arg )

#endif
