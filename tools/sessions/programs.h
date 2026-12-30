/* Programs of the desktop as sessions: application, running instance, its process, windows.
 *
 * The desktop's shell reports what it sees and what the user does. What a program needs of
 * memory is measured here, for all its processes together and shared pages in shares. Which
 * process belongs to which page of a browser is not known and not guessed.
 *
 * Only programs whose desktop entry says X-AIOS-Restorable=true can be put away: their window
 * is asked to close, and if the program then ends by itself, it can be started again from its
 * entry. A program that asks its user something first, or stays, has not been put away. Nothing
 * is ever killed here.
 *
 * Reports come from one thread, the contract is called by another. */
#ifndef AIOS_SESSIONS_PROGRAMS_H
#define AIOS_SESSIONS_PROGRAMS_H
#include "aios/session.h"
#include "aios/host.h"
#define PROGRAMS_APPLICATIONS 64u
#define PROGRAMS_INSTANCES 128u
#define PROGRAMS_WINDOWS 256u
typedef struct programs programs;
/* tell: one line to the desktop's shell. 1: it was done. NULL: there is none. */
typedef int (*programs_tell)(void *user,const char *line);
programs *programs_make(aios_sessions *,programs_tell,void *user);
void programs_destroy(programs *);
typedef struct {
    uint32_t window;int64_t pid;       /* pid as the window says; 0: it does not */
    const char *class_name,*entry,*title;   /* entry: its desktop entry, or "" */
    int restorable;
} programs_window;
/* New, or changed. AIOS_NOMEM: no place; the program goes on without being known. */
int programs_seen(programs *,const programs_window *);
int programs_gone(programs *,uint32_t window);
/* One that had been put away and runs again without having been asked for here, because the
 * user has started it: 1, and it is to be woken. */
int programs_returned(programs *,aios_session *);
/* Asks its window to close, or forgets it if it has been put away. */
int programs_close(programs *,aios_session);
/* 0: none has it. */
int programs_focus(programs *,uint32_t window);
int programs_input(programs *,uint32_t window);
/* Measures one instance after another, one with each call, and notices those that are over. */
void programs_step(programs *);
/* The window through which the user can close it; 0: none. */
uint32_t programs_window_of(programs *,aios_session);
int programs_quiesce(programs *,aios_session,void *),programs_resume(programs *,aios_session,void *),
    programs_measure(programs *,aios_session,void *,uint64_t *,uint64_t *),programs_release(programs *,aios_session,void *),
    programs_restore(programs *,aios_session,void *,const void *,uint64_t);
/* All processes that descend from one, itself included, at most 256. *busy: a command runs in the
 * foreground of a terminal that belongs to them. */
int programs_tree(int64_t pid,uint64_t *bytes,uint32_t *processes,int *busy);
#endif
