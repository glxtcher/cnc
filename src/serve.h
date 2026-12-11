/* serve.h - "cnc serve": the controller's side of the agent protocol */
#ifndef CNC_SERVE_H
#define CNC_SERVE_H

/* listens and serves agents until killed */
int serve_main(const char *store, const char *cluster, const char *listen_spec, const char *version);

#endif
