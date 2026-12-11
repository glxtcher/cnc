/* serve.h - "cnc serve": the controller's side of the agent protocol */
#ifndef CNC_SERVE_H
#define CNC_SERVE_H

/* listens and serves agents until killed; with background set, forks once the
 * port is open, and the log goes to the systemd journal or /var/log/cnc.log */
int serve_main(const char *store, const char *cluster, const char *listen_spec, const char *version, int background);

#endif
