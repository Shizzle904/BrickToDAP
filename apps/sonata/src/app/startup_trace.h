#ifndef SONATA_STARTUP_TRACE_H
#define SONATA_STARTUP_TRACE_H

void startup_trace_begin(void);
void startup_trace_step(const char *step); /* step must be a string literal */
void startup_trace_done(void);

#endif
