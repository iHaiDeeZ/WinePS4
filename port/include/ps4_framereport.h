/* The frame rate report's parts (ps4_framereport.c) and where each comes from. */
#ifndef PS4_FRAMEREPORT_H
#define PS4_FRAMEREPORT_H

#include <stdint.h>

/* --- where threads spend their CPU time (ps4_codeprof.c) */
struct ps4_code_sample
{
    uint64_t rip;
    uint32_t tid;
    uint16_t bits32;  /* 32-bit code (WoW64's) */
    uint16_t call;    /* in the kernel: the system call's number (0xffff: not known); 0: not in the kernel */
};
unsigned int ps4_code_in_kernel( const unsigned char *rip );
int ps4_code_samples_start( unsigned int usec );
unsigned int ps4_code_samples_next( uint64_t *cursor, struct ps4_code_sample *out, unsigned int max );

/* --- the program's modules and its crossings into the Unix side (Wine's ntdll/unix/virtual.c and loader.c) */
/* the index'th module (0: no more): its base, size, exception table (rva, bytes), whether it is one of Wine's, its file's name */
int ps4_report_module( int index, unsigned long long *base, unsigned int *size, unsigned int pdata[2], int *builtin,
                       char *name, unsigned int name_size );
/* the function an address of it is in, by its exception table: 1 its bounds, 0 between functions that have an entry
 * (a leaf function has none): that gap's bounds, -1 not known */
int ps4_report_function( unsigned long long base, const unsigned int pdata[2], unsigned int rva, unsigned int range[2] );
/* the crossings of a thread since the last call, by kind (key: a syscall's id, or the Unix side's function; name NULL for
 * those): how many in all. ticks: of the CPU's clock, from the crossing to its return, its waits included */
unsigned int ps4_report_crossings( int tid, void (*each)( void *arg, unsigned long long key, const char *name,
                                                          unsigned int count, unsigned long long ticks ), void *arg );
/* the threads that live (the others' counters go to new ones) */
void ps4_report_crossings_live( const int *tids, int count );

/* --- the report */
void ps4_frame_report_start( const char *program );  /* (after the program's starvation guard) */
int ps4_frame_report_on( void );                     /* (this program has it: what ntdll's Unix side counts for it) */
void ps4_frame_presented( void );                    /* (wineps4.drv: a frame of the program is on its way) */

#endif /* PS4_FRAMEREPORT_H */
