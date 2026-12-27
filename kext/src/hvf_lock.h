#ifndef HVF_LOCK_H
#define HVF_LOCK_H
/* Whether the real core may run on this machine: a virtual machine always, a
   real one only if someone opened it by naming its model in HVF_LOCK_FILE. */
#define HVF_LOCK_FILE "/etc/hvf-metal-ok"
int hvf_lock_open(void);
#endif
