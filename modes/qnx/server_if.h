#ifndef QCEL_MODES_SERVER_IF_H
#define QCEL_MODES_SERVER_IF_H

#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include "../ctl.h"
#include "../modefile.h"

/* The daemon's side of the server's controller interface (ABI 1.2): the controller's ops, mapped onto devctls on
   /dev/qcel/N, plus the thermal subscription and the per-type profiles. The server accepts these only from the
   controller (its secpol type, or its uid when there is no policy). */

int srv_open(const char *path);                    /* 0 or an errno value */
/* The server may be restarted. Each call below that finds it gone makes one attempt to reconnect (never sleeping: the daemon's lock is held),
   renews the thermal subscription, calls the hook, and runs the call again once. The hook re-applies what a restarted server has lost (its
   configuration and profiles); it runs with the caller's locks already held. srv_check() is a cheap call the timer makes every tick. */
void srv_set_reconnect_hook(void (*hook)(void));
void srv_check(void);
int srv_admit(void *ctx, const qcel_ctl_cfg *c, char *why, size_t cap);
int srv_apply(void *ctx, const qcel_ctl_cfg *c);   /* returns when the server has applied it at a job boundary */
int srv_shed(void *ctx, unsigned *n);
void srv_at_risk(void *ctx, const char *why);
/* The pulse is delivered whenever the device's THERMAL interrupt fires; read the state with srv_thermal. */
int srv_subscribe_thermal(struct sigevent *ev);   /* registers the event with the server's fd, then subscribes */
int srv_thermal(int *hot, uint32_t *temp_mc);      /* 0, or an errno value; *hot only meaningful when available */
/* Drops every pushed profile and pushes those of `mode`. Returns the number pushed, or -errno. */
int srv_push_profiles(const qcel_modefile *mf, const char *mode);
/* One line of what the server holds, without a newline. */
int srv_config_line(char *buf, size_t cap);

#endif
